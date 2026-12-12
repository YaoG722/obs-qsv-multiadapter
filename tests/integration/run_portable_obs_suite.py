# SPDX-License-Identifier: GPL-2.0-or-later
"""
Reproducible Portable OBS 33.0.3 integration & clean-room handle attribution runner.

Isolation guarantees (enforced at runtime):
  - All obs_root and out_dir paths MUST resolve strictly inside `<repo>/_sandbox/`
    (never the workspace root, never `%APPDATA%`, never `C:\\Program Files\\obs-studio`).
  - `obs_root` MUST contain `portable_mode.txt` and `bin/64bit/obs64.exe`.
  - `out_dir` deletion is refused unless the directory is empty or carries our dedicated
    `.qsv_ma_test_out_dir` marker file.
  - WebSocket uses a dynamically allocated free localhost port + ephemeral random password
    (`auth_required=true`), verifies the connected instance matches the launched `P1Auto`
    Portable profile, and disables `obs-websocket` server on teardown.

Modes:
  --mode e2e            : Portable OBS 33.0.3 Hybrid MP4 Recording, 4-track Replay Buffer,
                          shared-encoder concurrency, and 15s dynamic-source 60fps smoke.
  --mode b1-soak50      : Clean-room 50+ cycle comparison between pristine official OBS 33.0.3
                          (_sandbox/obs-clean/, ZERO plugin) and selected multi-adapter HEVC GPU
                          (_sandbox/obs-portable/), recording per-cycle CSV, per-object-type
                          handle diffs, and equal +5s/+15s idle reclamation snapshots.
  --mode qsv11-normal   : Pristine official OBS 33.0.3 + official obs_qsv11_hevc normal-interval
                          check (2.5s active + 2.0s rest between cycles + +15s final rest).
  --mode clean-manual-gui : Launches pristine official OBS 33.0.3 (_sandbox/obs-clean/) with
                          obs-websocket DISABLED (server_enabled=false), zero plugins/scripts,
                          and monitors manual native GUI Replay Buffer start/stop cycles via OBS log.
"""

import argparse
import base64
import csv
import ctypes
import ctypes.wintypes as wt
import hashlib
import json
import os
import secrets
import shutil
import socket
import struct
import subprocess
import time
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SANDBOX_ROOT = (ROOT / "_sandbox").resolve()
DEFAULT_OBS_PORTABLE = SANDBOX_ROOT / "obs-portable"
DEFAULT_OBS_CLEAN = SANDBOX_ROOT / "obs-clean"
DEFAULT_HANDLE_TOOL = SANDBOX_ROOT / "build-release" / "qsv_ma_handle_diff.exe"
DEFAULT_FFMPEG = SANDBOX_ROOT / "tools" / "ffmpeg" / "ffmpeg.exe"
DEFAULT_FFPROBE = SANDBOX_ROOT / "tools" / "ffmpeg" / "ffprobe.exe"
DEFAULT_OUT = SANDBOX_ROOT / "test-out" / "integration"
TEST_DIR_MARKER = ".qsv_ma_test_out_dir"


class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD),
        ("PageFaultCount", wt.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]


class THREADENTRY32(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("cntUsage", wt.DWORD),
        ("th32ThreadID", wt.DWORD),
        ("th32OwnerProcessID", wt.DWORD),
        ("tpBasePri", wt.LONG),
        ("tpDeltaPri", wt.LONG),
        ("dwFlags", wt.DWORD),
    ]


kernel32 = ctypes.windll.kernel32
kernel32.OpenProcess.restype = wt.HANDLE
kernel32.CreateToolhelp32Snapshot.restype = wt.HANDLE
kernel32.CloseHandle.argtypes = [wt.HANDLE]
kernel32.GetProcessHandleCount.argtypes = [wt.HANDLE, ctypes.POINTER(wt.DWORD)]
kernel32.Thread32First.argtypes = kernel32.Thread32Next.argtypes = [wt.HANDLE, ctypes.POINTER(THREADENTRY32)]
psapi = ctypes.windll.psapi
psapi.GetProcessMemoryInfo.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS_EX), wt.DWORD]


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def assert_under_sandbox(path: Path, label: str) -> Path:
    resolved = path.resolve()
    if resolved == SANDBOX_ROOT or not resolved.is_relative_to(SANDBOX_ROOT):
        raise ValueError(
            f"Safety isolation refusal: {label}='{resolved}' must be strictly inside '{SANDBOX_ROOT}'"
        )
    return resolved


def assert_portable_obs_root(obs_root: Path) -> Path:
    resolved = assert_under_sandbox(obs_root, "obs_root")
    if not (resolved / "portable_mode.txt").is_file():
        raise ValueError(f"Safety isolation refusal: '{resolved}' is missing portable_mode.txt")
    if not (resolved / "bin" / "64bit" / "obs64.exe").is_file():
        raise ValueError(f"Safety isolation refusal: '{resolved}' is missing bin/64bit/obs64.exe")
    return resolved


def prepare_safe_output_dir(out_dir: Path) -> Path:
    resolved = assert_under_sandbox(out_dir, "out_dir")
    if resolved.exists():
        marker = resolved / TEST_DIR_MARKER
        has_entries = any(resolved.iterdir())
        if has_entries and not marker.is_file():
            raise ValueError(
                f"Safety isolation refusal: refusing to delete existing non-empty directory "
                f"'{resolved}' without marker '{TEST_DIR_MARKER}'"
            )
        shutil.rmtree(resolved)
    resolved.mkdir(parents=True, exist_ok=True)
    (resolved / TEST_DIR_MARKER).write_text("obs-qsv-multiadapter sandbox test output\n", encoding="utf-8")
    return resolved


def pick_free_localhost_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def loaded_plugin_identity(pid: int, *, expect_loaded: bool = True) -> dict | None:
    result = subprocess.run([
        "powershell", "-NoProfile", "-Command",
        "$ErrorActionPreference='Stop'; "
        f"$modules=(Get-Process -Id {int(pid)}).Modules; "
        "if (-not $modules.Count) {throw 'Process module list unavailable'}; "
        "$modules | Where-Object ModuleName -eq 'obs-qsv-multiadapter.dll' | Select-Object -ExpandProperty FileName",
    ], check=True, capture_output=True, text=True)
    paths = result.stdout.strip().splitlines()
    if not expect_loaded:
        require(not paths, f"Clean control loaded the plugin: {paths}")
        return None
    require(len(paths) == 1, f"Expected one loaded plugin, got {paths}")
    path = assert_under_sandbox(Path(paths[0]), "loaded plugin")
    return {"path": str(path), "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def sample_process_metrics(pid: int) -> dict:
    h = kernel32.OpenProcess(0x0400 | 0x0010, False, pid)
    if not h:
        raise RuntimeError(f"OpenProcess(pid={pid}) failed")
    handles = wt.DWORD(0)
    try:
        if not kernel32.GetProcessHandleCount(h, ctypes.byref(handles)):
            raise RuntimeError(f"GetProcessHandleCount(pid={pid}) failed")
        pmc = PROCESS_MEMORY_COUNTERS_EX()
        pmc.cb = ctypes.sizeof(pmc)
        if not psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb):
            raise RuntimeError(f"GetProcessMemoryInfo(pid={pid}) failed")
        private_mb = pmc.PrivateUsage / (1024.0 * 1024.0)
    finally:
        kernel32.CloseHandle(h)

    snap = kernel32.CreateToolhelp32Snapshot(0x00000004, 0)
    if snap == wt.HANDLE(-1).value or not snap:
        raise RuntimeError(f"CreateToolhelp32Snapshot(pid={pid}) failed")
    threads = 0
    try:
        te = THREADENTRY32()
        te.dwSize = ctypes.sizeof(te)
        if not kernel32.Thread32First(snap, ctypes.byref(te)):
            raise RuntimeError(f"Thread32First(pid={pid}) failed")
        while True:
            if te.th32OwnerProcessID == pid:
                threads += 1
            if not kernel32.Thread32Next(snap, ctypes.byref(te)):
                if kernel32.GetLastError() != 18:  # ERROR_NO_MORE_FILES
                    raise RuntimeError(f"Thread32Next(pid={pid}) failed")
                break
    finally:
        kernel32.CloseHandle(snap)
    if handles.value == 0 or threads == 0:
        raise RuntimeError(f"Invalid process metrics sampled for pid={pid}: handles={handles.value}, threads={threads}")
    return {"handles": int(handles.value), "threads": int(threads), "private_mb": round(private_mb, 1)}


def sample_handle_types(handle_tool: Path, pid: int) -> dict:
    r = subprocess.run([str(handle_tool), str(pid)], capture_output=True, text=True, timeout=10)
    if r.returncode != 0:
        raise RuntimeError(f"handle_diff_tool failed (rc={r.returncode}): {r.stderr.strip()}")
    parsed = json.loads(r.stdout.strip())
    if parsed.get("total", -1) <= 0:
        raise RuntimeError(f"handle_diff_tool returned invalid total: {parsed}")
    return parsed


def diff_types(before: dict, after: dict) -> dict:
    t0 = before.get("types", {})
    t1 = after.get("types", {})
    return {k: t1.get(k, 0) - t0.get(k, 0) for k in sorted(set(t0) | set(t1)) if t1.get(k, 0) != t0.get(k, 0)}


class ObsWsClient:
    def __init__(self, host: str, port: int, password: str):
        self.host = host
        self.port = port
        self.password = password
        self.sock = None
        self.req_id = 0
        self.buffer = bytearray()

    def connect(self, proc: subprocess.Popen, expected_profile: str, timeout_s: float = 30.0):
        deadline = time.monotonic() + timeout_s
        last_err = None
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"Launched Portable OBS exited prematurely with code {proc.returncode}")
            try:
                s = socket.create_connection((self.host, self.port), timeout=5.0)
                self.sock = s
                s.settimeout(15.0)
                key = base64.b64encode(os.urandom(16)).decode("ascii")
                req = (
                    f"GET / HTTP/1.1\r\nHost: {self.host}:{self.port}\r\n"
                    f"Upgrade: websocket\r\nConnection: Upgrade\r\n"
                    f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
                )
                s.sendall(req.encode("ascii"))
                resp = b""
                while b"\r\n\r\n" not in resp:
                    chunk = s.recv(4096)
                    if not chunk:
                        raise ConnectionError("EOF during WS handshake")
                    resp += chunk
                if b"101 " not in resp.splitlines()[0]:
                    raise ConnectionError(f"Unexpected WS handshake: {resp[:120]}")
                _, _, tail = resp.partition(b"\r\n\r\n")
                self.buffer.extend(tail)
                hello = self.recv_json()
                if hello.get("op") != 0:
                    raise ConnectionError(f"Expected WS Hello(op=0), got {hello}")
                identify_d = {"rpcVersion": 1, "eventSubscriptions": 0}
                auth_info = hello.get("d", {}).get("authentication")
                if auth_info:
                    secret = base64.b64encode(
                        hashlib.sha256((self.password + auth_info["salt"]).encode("utf-8")).digest()
                    ).decode("ascii")
                    auth_resp = base64.b64encode(
                        hashlib.sha256((secret + auth_info["challenge"]).encode("utf-8")).digest()
                    ).decode("ascii")
                    identify_d["authentication"] = auth_resp
                elif self.password:
                    raise ConnectionError("Refusing unauthenticated WebSocket endpoint when auth_required=true")
                self.send_json({"op": 1, "d": identify_d})
                ident = self.recv_json()
                if ident.get("op") != 2:
                    raise ConnectionError(f"WS Identify failed: {ident}")
                prof_info = self.call("GetProfileList")
                cur_prof = prof_info.get("currentProfileName", "")
                if cur_prof != expected_profile:
                    raise ConnectionError(
                        f"Connected OBS profile '{cur_prof}' != expected isolated profile '{expected_profile}'"
                    )
                return
            except Exception as e:
                self.close()
                last_err = e
                time.sleep(0.5)
        raise RuntimeError(f"WebSocket connect failed within {timeout_s}s: {last_err}")

    def close(self):
        self.buffer.clear()
        if self.sock:
            try:
                self.sock.close()
            except Exception:
                pass
            self.sock = None

    def _recv_exact(self, n: int) -> bytes:
        buf = self.buffer[:n]
        del self.buffer[:len(buf)]
        while len(buf) < n:
            chunk = self.sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("WebSocket closed")
            buf.extend(chunk)
        return bytes(buf)

    def send_json(self, obj: dict):
        payload = json.dumps(obj).encode("utf-8")
        mask = os.urandom(4)
        hdr = bytearray([0x81])
        length = len(payload)
        if length < 126:
            hdr.append(0x80 | length)
        elif length < 65536:
            hdr.append(0x80 | 126)
            hdr.extend(struct.pack("!H", length))
        else:
            hdr.append(0x80 | 127)
            hdr.extend(struct.pack("!Q", length))
        hdr.extend(mask)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.sock.sendall(bytes(hdr) + masked)

    def recv_json(self) -> dict:
        while True:
            b1, b2 = self._recv_exact(2)
            op = b1 & 0x0F
            masked = (b2 & 0x80) != 0
            length = b2 & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._recv_exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._recv_exact(8))[0]
            mask = self._recv_exact(4) if masked else b""
            data = self._recv_exact(length)
            if masked:
                data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
            if op == 0x9:
                self.sock.sendall(bytes([0x8A, 0x80]) + b"\x00\x00\x00\x00")
                continue
            if op == 0x8:
                raise ConnectionError("WebSocket close received")
            if op == 0x1:
                return json.loads(data.decode("utf-8"))

    def call(self, req_type: str, req_data: dict | None = None) -> dict:
        self.req_id += 1
        rid = str(self.req_id)
        msg = {"op": 6, "d": {"requestType": req_type, "requestId": rid}}
        if req_data:
            msg["d"]["requestData"] = req_data
        self.send_json(msg)
        while True:
            resp = self.recv_json()
            if resp.get("op") == 7 and resp["d"].get("requestId") == rid:
                st = resp["d"]["requestStatus"]
                if not st.get("result"):
                    raise RuntimeError(f"OBS WS {req_type} failed: {st}")
                return resp["d"].get("responseData", {})


def wait_rb_state(ws: ObsWsClient, expect_active: bool, timeout_s: float = 30.0):
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        active = bool(ws.call("GetReplayBufferStatus").get("outputActive"))
        if active == expect_active:
            return
        time.sleep(0.05)
    raise TimeoutError(f"Timed out waiting for ReplayBuffer outputActive={expect_active}")


def verify_mp4(ffmpeg: Path, ffprobe: Path, path: Path, expect_audio_tracks: int, label: str,
               video_codec: str = "hevc", expected_size: tuple[int, int] = (2560, 1440)) -> dict:
    require(path.exists() and path.stat().st_size > 1000, f"Missing/tiny file: {path}")
    info = json.loads(subprocess.check_output(
        [str(ffprobe), "-v", "error", "-show_format", "-show_streams", "-of", "json", str(path)],
        text=True
    ))
    v_streams = [s for s in info["streams"] if s["codec_type"] == "video"]
    a_streams = [s for s in info["streams"] if s["codec_type"] == "audio"]
    require(len(v_streams) == 1 and v_streams[0]["codec_name"] == video_codec,
            f"{label}: expected one {video_codec} video stream")
    require((v_streams[0]["width"], v_streams[0]["height"]) == expected_size,
            f"{label}: unexpected video dimensions")
    require(len(a_streams) == expect_audio_tracks,
            f"{label}: expected {expect_audio_tracks} audio streams, found {len(a_streams)}")
    require(all(stream["codec_name"] == "aac" for stream in a_streams), f"{label}: expected AAC audio")

    packets = json.loads(subprocess.check_output(
        [str(ffprobe), "-v", "error", "-show_packets", "-show_entries",
         "packet=stream_index,pts,dts,flags", "-of", "json", str(path)], text=True
    ))["packets"]
    for stream in v_streams + a_streams:
        idx = stream["index"]
        track = [pkt for pkt in packets if pkt["stream_index"] == idx]
        require(len(track) >= 10, f"{label}: too few packets on track {idx}")
        require(all(pkt.get(key) not in (None, "N/A") for pkt in track for key in ("pts", "dts")),
                f"{label}: missing timestamp on track {idx}")
        pts = [int(pkt["pts"]) for pkt in track]
        dts = [int(pkt["dts"]) for pkt in track]
        require(all(y > x for x, y in zip(dts, dts[1:])), f"{label}: non-monotonic DTS on {idx}")
        require(len(set(pts)) == len(pts), f"{label}: duplicate PTS on {idx}")
        if stream["codec_type"] == "video":
            require("K" in track[0]["flags"], f"{label}: missing initial keyframe")
            video_pkts = len(track)
    dec = subprocess.run(
        [str(ffmpeg), "-nostdin", "-v", "error", "-xerror", "-i", str(path),
         "-map", "0:v", "-map", "0:a", "-f", "null", "-"], capture_output=True, text=True
    )
    require(dec.returncode == 0 and not dec.stderr.strip(), f"{label}: decode error: {dec.stderr}")
    v_dur = float(v_streams[0]["duration"])
    audio_durations = [float(stream["duration"]) for stream in a_streams]
    require(v_dur > 0 and all(d > 0 and abs(v_dur - d) < 1.0 for d in audio_durations),
            f"{label}: track durations differ: {v_dur}, {audio_durations}")
    res = {"file": path.name, "video_pkts": video_pkts, "audio_tracks": len(a_streams),
           "v_dur_s": v_dur, "audio_durations": audio_durations}
    print(f"  [VERIFIED MP4] {label}: {res}")
    return res


def verify_texture_video_changes(ffmpeg: Path, path: Path, label: str):
    plane_hashes = {}
    for plane in ("y", "u", "v"):
        vf = f"select='not(mod(n,6))',extractplanes={plane}"
        run = subprocess.run(
            [str(ffmpeg), "-nostdin", "-v", "error", "-i", str(path), "-map", "0:v:0",
             "-vf", vf, "-fps_mode", "passthrough", "-f", "framemd5", "-"],
            capture_output=True, text=True
        )
        require(run.returncode == 0, f"{label}: {plane} plane extraction failed: {run.stderr}")
        hashes = [line.rsplit(",", 1)[-1].strip() for line in run.stdout.splitlines()
                  if line and not line.startswith("#")]
        require(len(hashes) >= 8, f"{label}: too few sampled {plane} frames: {len(hashes)}")
        require(len(set(hashes)) >= 8,
                f"{label}: sampled {plane} content did not change ({len(set(hashes))} unique frames)")
        plane_hashes[plane] = len(set(hashes))
    # The source's top-left patch cycles red -> green -> blue -> white, eight
    # frames per phase. Decode every frame in presentation order, including wraps.
    colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)]
    samples = subprocess.run(
        [str(ffmpeg), "-nostdin", "-v", "error", "-i", str(path), "-map", "0:v:0",
         "-vf", "crop=16:16:24:24,scale=1:1", "-pix_fmt", "rgb24", "-fps_mode",
         "passthrough", "-f", "rawvideo", "-"], capture_output=True, check=True
    ).stdout
    phases = []
    for rgb in zip(samples[::3], samples[1::3], samples[2::3]):
        errors = [max(abs(a-b) for a, b in zip(rgb, color)) for color in colors]
        require(min(errors) < 50, f"{label}: invalid marker color {rgb}")
        phase = errors.index(min(errors))
        if not phases or phases[-1] != phase:
            require(not phases or phase == (phases[-1] + 1) % 4,
                    f"{label}: out-of-order marker transition to {phase}")
            phases.append(phase)
    require(len(phases) >= 8, f"{label}: too few marker transitions")
    print(f"  [VERIFIED MARKER ORDER] {label}: {len(phases)} phases")
    print(f"  [VERIFIED CHANGING YUV] {label}: {plane_hashes} distinct sampled frames")


def create_texture_test_video(ffmpeg: Path, path: Path):
    path.parent.mkdir(parents=True, exist_ok=True)
    markers = ",".join(
        f"drawbox=x=0:y=0:w=128:h=128:color={color}:t=fill:enable='eq(mod(floor(n/8),4),{i})'"
        for i, color in enumerate(("red", "lime", "blue", "white"))
    )
    run = subprocess.run(
        [str(ffmpeg), "-nostdin", "-y", "-v", "error", "-f", "lavfi", "-i",
         "testsrc2=size=2560x1440:rate=60:duration=8", "-vf", markers, "-an", "-c:v", "libx264",
         "-preset", "ultrafast", "-crf", "18", "-pix_fmt", "yuv420p", str(path)],
        capture_output=True, text=True
    )
    require(run.returncode == 0 and path.exists(), f"Failed to create texture test video: {run.stderr}")


def disable_ws_config(obs_root: Path):
    ws_cfg = obs_root / "config" / "obs-studio" / "plugin_config" / "obs-websocket" / "config.json"
    if ws_cfg.parent.exists():
        ws_cfg.write_text(json.dumps({
            "alerts_enabled": False, "auth_required": True, "first_load": False,
            "server_enabled": False, "server_password": "", "server_port": 4455,
        }, indent=2), encoding="utf-8")


def prepare_portable_profile(obs_root: Path, out_dir: Path, encoder_id: str, enc_settings: dict,
                             ws_port: int, ws_password: str, profile_name: str = "P1Auto",
                             dynamic_video: Path | None = None,
                             output_size: tuple[int, int] = (2560, 1440)):
    obs_root = assert_portable_obs_root(obs_root)
    out_dir = prepare_safe_output_dir(out_dir)
    cfg = obs_root / "config" / "obs-studio"
    ws_dir = cfg / "plugin_config" / "obs-websocket"
    ws_dir.mkdir(parents=True, exist_ok=True)
    (ws_dir / "config.json").write_text(json.dumps({
        "alerts_enabled": False, "auth_required": True, "first_load": False,
        "server_enabled": True, "server_password": ws_password, "server_port": ws_port,
    }, indent=2), encoding="utf-8")

    prof = cfg / "basic" / "profiles" / profile_name
    prof.mkdir(parents=True, exist_ok=True)
    rec_path_str = str(out_dir).replace("\\", "/")
    (prof / "basic.ini").write_text(f"""[General]
Name={profile_name}

[Video]
BaseCX=2560
BaseCY=1440
OutputCX={output_size[0]}
OutputCY={output_size[1]}
FPSType=0
FPSCommon=60
ColorFormat=NV12
ColorSpace=709
ColorRange=Partial
ScaleType=bicubic

[Output]
Mode=Advanced

[AdvOut]
TrackIndex=1
RecType=Standard
RecFilePath={rec_path_str}
RecFormat2=hybrid_mp4
RecTracks=15
RecEncoder={encoder_id}
RecRB=true
RecRBTime=60
RecRBSize=512
RecRBPrefix=Replay
Track1Bitrate=160
Track2Bitrate=256
Track3Bitrate=160
Track4Bitrate=160
Encoder=obs_x264
ApplyServiceSettings=false

[Audio]
SampleRate=48000
ChannelSetup=Stereo
""", encoding="utf-8")
    (prof / "recordEncoder.json").write_text(json.dumps(enc_settings, indent=2), encoding="utf-8")

    scenes = cfg / "basic" / "scenes"
    scenes.mkdir(parents=True, exist_ok=True)
    if dynamic_video:
        sources = [
            {"id": "ffmpeg_source", "name": "TextureMotion",
             "settings": {"local_file": str(dynamic_video), "is_local_file": True,
                          "looping": True, "restart_on_activate": False,
                          "close_when_inactive": False, "hw_decode": False},
             "versioned_id": "ffmpeg_source"},
            {"id": "scene", "name": "P1Scene",
             "settings": {"items": [{"name": "TextureMotion", "pos": {"x": 0.0, "y": 0.0},
                                       "scale": {"x": 1.0, "y": 1.0}, "visible": True}]},
             "versioned_id": "scene"},
        ]
    else:
        sources = [
            {"id": "color_source_v3", "name": "TestColor",
             "settings": {"color": 4286530096, "width": 2560, "height": 1440},
             "versioned_id": "color_source_v3"},
            {"id": "scene", "name": "P1Scene",
             "settings": {"items": [{"name": "TestColor", "pos": {"x": 0.0, "y": 0.0},
                                       "scale": {"x": 1.0, "y": 1.0}, "visible": True}]},
             "versioned_id": "scene"},
        ]
    (scenes / f"{profile_name}.json").write_text(json.dumps({
        "current_scene": "P1Scene",
        "current_program_scene": "P1Scene",
        "name": profile_name,
        "scene_order": [{"name": "P1Scene"}],
        "sources": sources,
    }, indent=2), encoding="utf-8")


def close_obs_gracefully(proc: subprocess.Popen) -> int:
    subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         f"$p=Get-Process -Id {proc.pid} -EA SilentlyContinue; if($p){{$p.CloseMainWindow()|Out-Null}}"],
        capture_output=True
    )
    try:
        return proc.wait(timeout=15.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        return -999


def wait_new_mp4(out_dir: Path, existing: set[Path], timeout_s: float = 20.0) -> Path:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        added = set(out_dir.glob("*.mp4")) - existing
        if added:
            p = sorted(added, key=lambda x: x.stat().st_mtime)[-1]
            prev = -1
            while time.monotonic() < deadline:
                sz = p.stat().st_size
                if sz > 0 and sz == prev:
                    return p
                prev = sz
                time.sleep(0.15)
            raise TimeoutError(f"MP4 file did not stabilize within {timeout_s}s: {p}")
        time.sleep(0.2)
    raise TimeoutError("Timed out waiting for new .mp4 file")


def sample_after_idle(pid: int, handle_tool: Path) -> tuple[dict, dict, dict]:
    time.sleep(5.0)
    after5 = sample_process_metrics(pid)
    time.sleep(10.0)
    return after5, sample_process_metrics(pid), sample_handle_types(handle_tool, pid)


def run_soak_group(label: str, obs_root: Path, handle_tool: Path, out_dir: Path,
                   encoder_id: str, enc_settings: dict, cycles: int, warmup_c: int,
                   save_every: int, csv_path: Path, ffmpeg: Path, ffprobe: Path,
                   active_s: float = 0.3, rest_between_s: float = 0.15) -> dict:
    require(0 < warmup_c < cycles, "Expected at least one measured cycle after warmup")
    obs_root = assert_portable_obs_root(obs_root)
    out_dir = assert_under_sandbox(out_dir, "out_dir")
    ws_port = pick_free_localhost_port()
    ws_password = secrets.token_urlsafe(18)
    profile_name = "P1Auto"
    prepare_portable_profile(obs_root, out_dir, encoder_id, enc_settings, ws_port, ws_password, profile_name)
    obs_exe = obs_root / "bin" / "64bit" / "obs64.exe"
    proc = subprocess.Popen(
        [str(obs_exe), "--portable", "--disable-updater", "--disable-missing-files-check",
         "--multi", "--profile", profile_name, "--collection", profile_name],
        cwd=str(obs_exe.parent)
    )
    ws = ObsWsClient("127.0.0.1", ws_port, ws_password)
    rows = []
    snap_warm = snap_end = snap_rest15 = None
    saved_files = []
    obs_log = None
    try:
        ws.connect(proc, profile_name, 30.0)
        logs = obs_root / "config/obs-studio/logs"
        obs_log = max(logs.glob("*.txt"), key=lambda p: p.stat().st_mtime)
        identity = loaded_plugin_identity(proc.pid, expect_loaded=encoder_id == "obs_qsv_ma_hevc_texture")
        (out_dir / "loaded-plugin.json").write_text(json.dumps(identity, indent=2), encoding="utf-8")
        trace = out_dir / "requests.jsonl"
        retries = 0

        def record(event, **details):
            with trace.open("a", encoding="utf-8") as stream:
                print(json.dumps(dict(time=datetime.now().isoformat(timespec="milliseconds"),
                                      cycle=c, event=event, **details)), file=stream)

        for c in range(1, cycles + 1):
            for attempt in range(1, 6):
                record("StartReplayBuffer", attempt=attempt)
                try:
                    ws.call("StartReplayBuffer")
                    break
                except RuntimeError as exc:
                    record("start_failed", attempt=attempt, error=str(exc))
                    if attempt == 5:
                        raise
                    retries += 1
                    time.sleep(0.15)
            wait_rb_state(ws, True, 30.0)
            record("active")
            if save_every > 0 and (c == 1 or c % save_every == 0 or c == cycles):
                time.sleep(max(1.3, active_s))
                bf = set(out_dir.glob("*.mp4"))
                ws.call("SaveReplayBuffer")
                sf = wait_new_mp4(out_dir, bf, 20.0)
                saved_files.append((c, sf))
                record("file_stable", name=sf.name)
            else:
                time.sleep(active_s)
            ws.call("StopReplayBuffer")
            wait_rb_state(ws, False, 30.0)
            record("inactive")
            time.sleep(rest_between_s)
            m = sample_process_metrics(proc.pid)
            rows.append({"cycle": c, "handles": m["handles"], "threads": m["threads"], "private_mb": m["private_mb"]})
            if c == warmup_c:
                snap_warm = sample_handle_types(handle_tool, proc.pid)
                warm5, warm15, snap_warm15 = sample_after_idle(proc.pid, handle_tool)
            if c == cycles:
                snap_end = sample_handle_types(handle_tool, proc.pid)
        m5, m15, snap_rest15 = sample_after_idle(proc.pid, handle_tool)
        ws.close()
    finally:
        ws.close()
        try:
            rc = close_obs_gracefully(proc)
        finally:
            disable_ws_config(obs_root)
            if obs_log is not None:
                shutil.copyfile(obs_log, out_dir / "obs.log")

    require(rc == 0, f"{label}: OBS exit code {rc} != 0")
    csv_path = assert_under_sandbox(csv_path, "csv_path")
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    with csv_path.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["cycle", "handles", "threads", "private_mb"])
        w.writeheader()
        w.writerows(rows)

    span = cycles - warmup_c
    dh_end = snap_end["total"] - snap_warm["total"]
    dh_rest15 = snap_rest15["total"] - snap_warm15["total"]
    summary = {
        "label": label,
        "cycles": cycles,
        "warmup": warmup_c,
        "start_retries": retries,
        "h_warm": snap_warm["total"],
        "h_end": snap_end["total"],
        "h_rest5": m5["handles"],
        "h_rest15": m15["handles"],
        "delta_end": dh_end,
        "delta_rest15": dh_rest15,
        "per_cyc_end": round(dh_end / span, 2),
        "per_cyc_rest15": round(dh_rest15 / span, 2),
        "type_diff_end": diff_types(snap_warm, snap_end),
        "type_diff_rest15": diff_types(snap_warm15, snap_rest15),
        "warm_idle_5s": warm5, "warm_idle_15s": warm15,
        "end_idle_5s": m5, "end_idle_15s": m15,
        "threads_warm_to_end": f"{rows[warmup_c - 1]['threads']}->{rows[-1]['threads']}->rest15:{m15['threads']}",
        "mem_warm_to_end_mb": f"{rows[warmup_c - 1]['private_mb']}->{rows[-1]['private_mb']}->rest15:{m15['private_mb']}",
        "exit_code": rc,
    }
    (out_dir / "resources.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"[SOAK SUMMARY] {json.dumps(summary, ensure_ascii=False)}")
    for cyc, sf in saved_files:
        verify_mp4(ffmpeg, ffprobe, sf, 4, f"{label}_c{cyc}",
                   video_codec="h264" if encoder_id == "obs_x264" else "hevc")
    return summary


def run_clean_manual_gui(obs_clean: Path, handle_tool: Path, out_dir: Path,
                         target_stops: int = 8, warmup_stop: int = 2) -> dict:
    obs_clean = assert_portable_obs_root(obs_clean)
    require(not (obs_clean / "plugins" / "obs-qsv-multiadapter").exists(), "obs-clean must NOT contain obs-qsv-multiadapter")
    out_dir = prepare_safe_output_dir(out_dir)
    profile_name = "P1Auto"
    prepare_portable_profile(
        obs_clean, out_dir, "obs_x264", {"rate_control": "CBR", "bitrate": 5000},
        4455, "", profile_name
    )
    # Explicitly DISABLE obs-websocket server for pure manual GUI verification
    disable_ws_config(obs_clean)

    logs_dir = obs_clean / "config" / "obs-studio" / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    before_logs = set(logs_dir.glob("*.txt"))

    obs_exe = obs_clean / "bin" / "64bit" / "obs64.exe"
    proc = subprocess.Popen(
        [str(obs_exe), "--portable", "--disable-updater", "--disable-missing-files-check",
         "--multi", "--profile", profile_name, "--collection", profile_name],
        cwd=str(obs_exe.parent)
    )
    log_file = None
    snap_warm = snap_end = snap_rest15 = None
    m_warm = m_end = m5 = m15 = None
    try:
        deadline = time.monotonic() + 30.0
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"Clean OBS exited early with code {proc.returncode}")
            added = set(logs_dir.glob("*.txt")) - before_logs
            if added:
                log_file = sorted(added, key=lambda x: x.stat().st_mtime)[-1]
                break
            time.sleep(0.2)
        if not log_file:
            raise TimeoutError("Timed out waiting for OBS log file")

        print(f"[MANUAL GUI] Pristine OBS 33.0.3 launched (PID={proc.pid}, WebSocket=OFF, log={log_file.name})")
        print(f"[MANUAL GUI] Please click '启动回放缓存' -> wait ~1s -> '停止回放缓存' {target_stops} times (stops 1..{warmup_stop} warmup, {warmup_stop + 1}..{target_stops} measured).", flush=True)

        seen_stops = 0
        wait_deadline = time.monotonic() + 300.0
        while seen_stops < target_stops and time.monotonic() < wait_deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"OBS closed before reaching {target_stops} manual stops (seen={seen_stops})")
            txt = log_file.read_text(encoding="utf-8", errors="ignore")
            cur_stops = txt.count("==== Replay Buffer Stop ===")
            if cur_stops > seen_stops:
                seen_stops = cur_stops
                time.sleep(0.3)
                m = sample_process_metrics(proc.pid)
                print(f"  [MANUAL STOP #{seen_stops}/{target_stops}] handles={m['handles']} threads={m['threads']} mem={m['private_mb']}MB", flush=True)
                if seen_stops == warmup_stop:
                    snap_warm = sample_handle_types(handle_tool, proc.pid)
                    m_warm = m
                if seen_stops == target_stops:
                    snap_end = sample_handle_types(handle_tool, proc.pid)
                    m_end = m
            time.sleep(0.25)

        if seen_stops < target_stops:
            raise TimeoutError(f"Timed out waiting for {target_stops} manual stops (seen={seen_stops})")

        print("[MANUAL GUI] Target stops reached! Resting 15s idle (please leave OBS open)...", flush=True)
        time.sleep(5.0)
        m5 = sample_process_metrics(proc.pid)
        time.sleep(10.0)
        m15 = sample_process_metrics(proc.pid)
        snap_rest15 = sample_handle_types(handle_tool, proc.pid)

        log_txt = log_file.read_text(encoding="utf-8", errors="ignore")
        ws_started = "WebSocketServer::Start" in log_txt
        require(not ws_started, "obs-websocket server unexpectedly started during clean-manual-gui!")
    finally:
        rc = close_obs_gracefully(proc)
        disable_ws_config(obs_clean)

    require(rc == 0, f"Clean manual OBS exit code {rc} != 0")
    span = target_stops - warmup_stop
    dh_end = snap_end["total"] - snap_warm["total"]
    dh_rest15 = snap_rest15["total"] - snap_warm["total"]
    summary = {
        "label": "CleanOfficialOBS_ManualGUI_NoWS_x264",
        "ws_server_enabled": False,
        "stops": target_stops,
        "warmup_stop": warmup_stop,
        "h_warm": snap_warm["total"],
        "h_end": snap_end["total"],
        "h_rest5": m5["handles"],
        "h_rest15": m15["handles"],
        "delta_end": dh_end,
        "delta_rest15": dh_rest15,
        "per_cyc_end": round(dh_end / span, 2),
        "per_cyc_rest15": round(dh_rest15 / span, 2),
        "type_diff_end": diff_types(snap_warm, snap_end),
        "type_diff_rest15": diff_types(snap_warm, snap_rest15),
        "threads": f"{m_warm['threads']}->{m_end['threads']}->rest15:{m15['threads']}",
        "mem_mb": f"{m_warm['private_mb']}->{m_end['private_mb']}->rest15:{m15['private_mb']}",
        "exit_code": rc,
    }
    print(f"[MANUAL GUI SUMMARY] {json.dumps(summary, ensure_ascii=False)}")
    return summary


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["b1-soak50", "e2e", "qsv11-normal", "clean-manual-gui"], required=True)
    ap.add_argument("--cycles", type=int, default=52)
    ap.add_argument("--obs-portable", type=Path, default=DEFAULT_OBS_PORTABLE)
    ap.add_argument("--obs-clean", type=Path, default=DEFAULT_OBS_CLEAN)
    ap.add_argument("--handle-tool", type=Path, default=DEFAULT_HANDLE_TOOL)
    ap.add_argument("--ffmpeg", type=Path, default=DEFAULT_FFMPEG)
    ap.add_argument("--ffprobe", type=Path, default=DEFAULT_FFPROBE)
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--encoder-id", choices=["obs_qsv_ma_hevc_texture"],
                    default="obs_qsv_ma_hevc_texture")
    ap.add_argument("--adapter-key", help="Explicit persistent GPU key. Omit to use the OBS render GPU.")
    ap.add_argument("--output-width", type=int, default=2560)
    ap.add_argument("--output-height", type=int, default=1440)
    args = ap.parse_args()
    require(args.output_width >= 16 and args.output_height >= 16, "Output size must be at least 16")

    args.obs_portable = assert_portable_obs_root(args.obs_portable)
    args.obs_clean = assert_portable_obs_root(args.obs_clean)
    args.handle_tool = args.handle_tool.resolve()
    args.ffmpeg = args.ffmpeg.resolve()
    args.ffprobe = args.ffprobe.resolve()
    args.out_dir = assert_under_sandbox(args.out_dir, "out_dir")

    if args.mode == "clean-manual-gui":
        target = args.cycles if args.cycles != 52 else 8
        run_clean_manual_gui(args.obs_clean, args.handle_tool, args.out_dir / "clean_manual_gui", target, 2)
        return

    if args.mode == "qsv11-normal":
        require(not (args.obs_clean / "plugins" / "obs-qsv-multiadapter").exists(), "obs-clean must NOT contain obs-qsv-multiadapter")
        cyc = max(8, args.cycles if args.cycles != 52 else 8)
        run_soak_group(
            "CleanOfficialOBS_qsv11_hevc_NormalInterval", args.obs_clean, args.handle_tool,
            args.out_dir / "qsv11_normal", "obs_qsv11_hevc",
            {"rate_control": "ICQ", "icq_quality": 28, "keyint_sec": 2, "bframes": 2},
            cyc, 2, 0, args.out_dir / "qsv11_normal.csv", args.ffmpeg, args.ffprobe,
            active_s=2.5, rest_between_s=2.0
        )
        return

    if args.mode == "b1-soak50":
        require(not (args.obs_clean / "plugins" / "obs-qsv-multiadapter").exists(), "obs-clean must NOT contain obs-qsv-multiadapter")
        s_clean = run_soak_group(
            "CleanOfficialOBS_x264_52cyc", args.obs_clean, args.handle_tool,
            args.out_dir / "clean_52", "obs_x264", {"rate_control": "CBR", "bitrate": 5000},
            args.cycles, 5, 10, args.out_dir / "clean_52.csv", args.ffmpeg, args.ffprobe
        )
        s_plugin = run_soak_group(
            "OurPlugin_Texture_52cyc", args.obs_portable, args.handle_tool,
            args.out_dir / "plugin_52", args.encoder_id,
            {"rate_control": "ICQ", "icq_quality": 28, "keyint_sec": 2, "bframes": 2, "low_power": "auto", **({"adapter_id": args.adapter_key} if args.adapter_key else {})},
            args.cycles, 5, 10, args.out_dir / "plugin_52.csv", args.ffmpeg, args.ffprobe
        )
        inc_rest15 = round(s_plugin["per_cyc_rest15"] - s_clean["per_cyc_rest15"], 2)
        print(f"\n[B1 COMPARISON (+15s equal rest)] Clean official OBS: {s_clean['per_cyc_rest15']:+.2f}/cyc | "
              f"Our selected plugin GPU: {s_plugin['per_cyc_rest15']:+.2f}/cyc | "
              f"Plugin incremental delta: {inc_rest15:+.2f}/cyc")
        require(inc_rest15 <= 0.10, f"Plugin added unexpected handles after +15s rest: {inc_rest15:+.2f}/cyc")
        print("[PASS] Clean-room 52-cycle handle attribution PASSED!")
        return

    # Mode e2e: Recording, Replay Buffer, Shared-Encoder, 15s dynamic-source 60fps smoke
    out = args.out_dir / "e2e_texture"
    dynamic_video = args.out_dir / "texture-input" / "testsrc2-1440p60.mp4"
    create_texture_test_video(args.ffmpeg, dynamic_video)
    ws_port = pick_free_localhost_port()
    ws_password = secrets.token_urlsafe(18)
    profile_name = "P1Auto"
    prepare_portable_profile(
        args.obs_portable, out, args.encoder_id,
        {"rate_control": "ICQ", "icq_quality": 28, "keyint_sec": 2, "bframes": 2, "low_power": "auto", **({"adapter_id": args.adapter_key} if args.adapter_key else {})},
        ws_port, ws_password, profile_name, dynamic_video,
        (args.output_width, args.output_height)
    )
    obs_exe = args.obs_portable / "bin" / "64bit" / "obs64.exe"
    proc = subprocess.Popen(
        [str(obs_exe), "--portable", "--disable-updater", "--disable-missing-files-check",
         "--multi", "--profile", profile_name, "--collection", profile_name],
        cwd=str(obs_exe.parent)
    )
    ws = ObsWsClient("127.0.0.1", ws_port, ws_password)
    obs_log = None
    requests = []

    def start_new_encoder(request):
        requests.append({"request": request, "local_time": datetime.now().isoformat(timespec="milliseconds")})
        ws.call(request)

    try:
        ws.connect(proc, profile_name, 30.0)
        identity = loaded_plugin_identity(proc.pid)
        (args.out_dir / "loaded-plugin.json").write_text(json.dumps(identity, indent=2), encoding="utf-8")
        obs_log = max((args.obs_portable / "config/obs-studio/logs").glob("*.txt"), key=lambda p: p.stat().st_mtime)
        bf = set(out.glob("*.mp4"))
        start_new_encoder("StartRecord")
        time.sleep(4.5)
        r = ws.call("StopRecord")
        rec_p = Path(r.get("outputPath") or wait_new_mp4(out, bf, 20.0))
        time.sleep(0.5)

        bf = set(out.glob("*.mp4"))
        start_new_encoder("StartReplayBuffer")
        wait_rb_state(ws, True, 30.0)
        time.sleep(4.0)
        ws.call("SaveReplayBuffer")
        rb1 = wait_new_mp4(out, bf, 20.0)

        bf = set(out.glob("*.mp4"))
        ws.call("StartRecord")
        time.sleep(3.5)
        r2 = ws.call("StopRecord")
        rec2 = Path(r2.get("outputPath") or wait_new_mp4(out, bf, 20.0))
        require(ws.call("GetReplayBufferStatus").get("outputActive"), "Replay stopped with recording")
        time.sleep(2.5)
        bf2 = set(out.glob("*.mp4"))
        ws.call("SaveReplayBuffer")
        rb2 = wait_new_mp4(out, bf2, 20.0)
        ws.call("StopReplayBuffer")
        wait_rb_state(ws, False, 30.0)

        st0 = ws.call("GetStats")
        bf = set(out.glob("*.mp4"))
        start_new_encoder("StartRecord")
        time.sleep(15.0)
        r3 = ws.call("StopRecord")
        time.sleep(0.5)
        st1 = ws.call("GetStats")
        rec3 = Path(r3.get("outputPath") or wait_new_mp4(out, bf, 20.0))
        # libobs resets the output counters when the first video consumer connects.
        # This recording starts with all previous outputs stopped.
        enc_skip = st1["outputSkippedFrames"]
        ren_skip = st1["renderSkippedFrames"] - st0["renderSkippedFrames"]
        print(f"  [SUSTAINED 15s] outputSkippedFrames={enc_skip}, outputTotalFrames={st1['outputTotalFrames']}, "
              f"renderSkippedFramesDelta={ren_skip}, activeFps={st1['activeFps']:.2f}")
        require(st1["outputTotalFrames"] > 0, "Missing output frame statistics for sustained recording")
        require(enc_skip == 0, f"Expected 0 encoding skipped frames, got {enc_skip}")
        ws.close()
    finally:
        ws.close()
        try:
            rc = close_obs_gracefully(proc)
        finally:
            disable_ws_config(args.obs_portable)
            (args.out_dir / "start-requests.json").write_text(json.dumps(requests, indent=2), encoding="utf-8")
            if obs_log is not None:
                shutil.copyfile(obs_log, args.out_dir / "obs.log")
    require(rc == 0, f"OBS exit code {rc} != 0")
    # Decode saved media after OBS exits to keep FFmpeg out of the measured workload.
    media = [(rec_p, "E2E_HybridMP4_Recording"),
             (rb1, "E2E_ReplayBuffer_Standalone"),
             (rec2, "E2E_Shared_Recording"),
             (rb2, "E2E_Shared_ReplayAfterRecStop"),
             (rec3, "E2E_Sustained15s_60fps")]
    for path, label in media:
        verify_mp4(args.ffmpeg, args.ffprobe, path, 4, label,
                   expected_size=(args.output_width & ~3, args.output_height & ~1))
        if dynamic_video:
            verify_texture_video_changes(args.ffmpeg, path, label)
    print("[PASS] Portable OBS 33.0.3 E2E PASSED!")


if __name__ == "__main__":
    main()
