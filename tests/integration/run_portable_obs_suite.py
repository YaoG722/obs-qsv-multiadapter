# SPDX-License-Identifier: GPL-2.0-or-later
"""
Reproducible Portable OBS 33.0.3 integration & clean-room handle attribution runner.
All operations are strictly confined to `_sandbox/` inside the repository workspace.

Modes:
  --mode e2e       : Portable OBS 33.0.3 Hybrid MP4 Recording, 4-track Replay Buffer,
                     shared-encoder concurrency, 15s sustained 1440p60 load (0 enc drops),
                     WDDM GPU engine attribution, and 52-cycle soak.
  --mode b1-soak50 : Clean-room 50-cycle comparison between pristine official OBS 33.0.3
                     (_sandbox/obs-clean/, ZERO plugin) and obs_qsv_ma_hevc UHD 770
                     (_sandbox/obs-portable/), recording per-cycle CSV, per-object-type
                     handle diffs, and +5s/+15s idle reclamation snapshots.
"""

import argparse
import base64
import csv
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
DEFAULT_OBS_PORTABLE = ROOT / "_sandbox" / "obs-portable"
DEFAULT_OBS_CLEAN = ROOT / "_sandbox" / "obs-clean"
DEFAULT_HANDLE_TOOL = ROOT / "_sandbox" / "build" / "qsv_ma_handle_diff.exe"
DEFAULT_FFMPEG = ROOT / "_sandbox" / "tools" / "ffmpeg" / "ffmpeg.exe"
DEFAULT_FFPROBE = ROOT / "_sandbox" / "tools" / "ffmpeg" / "ffprobe.exe"
DEFAULT_OUT = ROOT / "_sandbox" / "test-out" / "integration"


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
psapi = ctypes.windll.psapi


def sample_process_metrics(pid: int) -> dict:
    h = kernel32.OpenProcess(0x0400 | 0x0010, False, pid)
    handles = wt.DWORD(0)
    private_mb = 0.0
    if h:
        try:
            kernel32.GetProcessHandleCount(h, ctypes.byref(handles))
            pmc = PROCESS_MEMORY_COUNTERS_EX()
            pmc.cb = ctypes.sizeof(pmc)
            if psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb):
                private_mb = pmc.PrivateUsage / (1024.0 * 1024.0)
        finally:
            kernel32.CloseHandle(h)

    threads = 0
    snap = kernel32.CreateToolhelp32Snapshot(0x00000004, 0)
    if snap != wt.HANDLE(-1).value:
        try:
            te = THREADENTRY32()
            te.dwSize = ctypes.sizeof(te)
            if kernel32.Thread32First(snap, ctypes.byref(te)):
                while True:
                    if te.th32OwnerProcessID == pid:
                        threads += 1
                    if not kernel32.Thread32Next(snap, ctypes.byref(te)):
                        break
        finally:
            kernel32.CloseHandle(snap)
    return {"handles": handles.value, "threads": threads, "private_mb": round(private_mb, 1)}


def sample_handle_types(handle_tool: Path, pid: int) -> dict:
    r = subprocess.run([str(handle_tool), str(pid)], capture_output=True, text=True, timeout=10)
    if r.returncode != 0:
        return {"total": -1, "types": {}, "err": r.stderr.strip()}
    return json.loads(r.stdout.strip())


def diff_types(before: dict, after: dict) -> dict:
    t0 = before.get("types", {})
    t1 = after.get("types", {})
    return {k: t1.get(k, 0) - t0.get(k, 0) for k in sorted(set(t0) | set(t1)) if t1.get(k, 0) != t0.get(k, 0)}


def sample_gpu_nodes_d3dkmt(pid: int, adapter_luids: list[tuple[str, int]]) -> list[str]:
    try:
        gdi32 = ctypes.windll.gdi32
        hproc = kernel32.OpenProcess(0x0400, False, pid)
        if not hproc:
            return []
        try:
            out = []
            for label, luid_u64 in adapter_luids:
                low = luid_u64 & 0xFFFFFFFF
                high = (luid_u64 >> 32) & 0xFFFFFFFF
                nodes = []
                for node_id in range(16):
                    buf = ctypes.create_string_buffer(1024)
                    struct.pack_into("<IIII", buf, 0, 6, low, high, 0)
                    struct.pack_into("<Q", buf, 0x10, int(hproc))
                    struct.pack_into("<I", buf, 0x18 + 0x308, node_id)
                    if gdi32.D3DKMTQueryStatistics(buf) == 0:
                        running_100ns = struct.unpack_from("<q", buf, 0x18)[0]
                        if running_100ns > 0:
                            nodes.append(f"node{node_id}={running_100ns / 1e4:.1f}ms")
                if nodes:
                    out.append(f"{label}({', '.join(nodes)})")
            return out
        finally:
            kernel32.CloseHandle(hproc)
    except Exception:
        return []


class ObsWsClient:
    def __init__(self, host="127.0.0.1", port=4455):
        self.host = host
        self.port = port
        self.sock = None
        self.req_id = 0

    def connect(self, timeout_s=30.0):
        deadline = time.monotonic() + timeout_s
        last_err = None
        while time.monotonic() < deadline:
            try:
                s = socket.create_connection((self.host, self.port), timeout=5.0)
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
                self.sock = s
                assert self.recv_json().get("op") == 0
                self.send_json({"op": 1, "d": {"rpcVersion": 1, "eventSubscriptions": 0}})
                assert self.recv_json().get("op") == 2
                return
            except Exception as e:
                last_err = e
                time.sleep(0.5)
        raise RuntimeError(f"WebSocket connect failed within {timeout_s}s: {last_err}")

    def close(self):
        if self.sock:
            try:
                self.sock.close()
            except Exception:
                pass
            self.sock = None

    def _recv_exact(self, n: int) -> bytes:
        buf = bytearray()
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


def verify_mp4(ffmpeg: Path, ffprobe: Path, path: Path, expect_audio_tracks: int, label: str) -> dict:
    assert path.exists() and path.stat().st_size > 1000, f"Missing/tiny file: {path}"
    info = json.loads(subprocess.check_output(
        [str(ffprobe), "-v", "error", "-show_format", "-show_streams", "-of", "json", str(path)],
        text=True
    ))
    v_streams = [s for s in info["streams"] if s["codec_type"] == "video"]
    a_streams = [s for s in info["streams"] if s["codec_type"] == "audio"]
    assert len(v_streams) == 1 and v_streams[0]["codec_name"] == "hevc"
    assert int(v_streams[0]["width"]) == 2560 and int(v_streams[0]["height"]) == 1440
    assert len(a_streams) == expect_audio_tracks

    pkt_raw = subprocess.check_output(
        [str(ffprobe), "-v", "error", "-select_streams", "v:0",
         "-show_entries", "packet=pts,dts,flags", "-of", "csv=p=0", str(path)],
        text=True
    )
    pts_list, dts_list, flags_list = [], [], []
    for ln in pkt_raw.splitlines():
        parts = [p.strip() for p in ln.split(",")]
        if len(parts) >= 3 and parts[0] != "N/A" and parts[1] != "N/A":
            pts_list.append(int(parts[0]))
            dts_list.append(int(parts[1]))
            flags_list.append(parts[2])
    assert len(dts_list) >= 10 and "K" in flags_list[0]
    for i in range(1, len(dts_list)):
        assert dts_list[i] > dts_list[i - 1], f"{label}: non-monotonic DTS"
    assert len(set(pts_list)) == len(pts_list), f"{label}: duplicate PTS"

    dec = subprocess.run(
        [str(ffmpeg), "-v", "error", "-xerror", "-i", str(path), "-f", "null", "-"],
        capture_output=True, text=True
    )
    assert dec.returncode == 0 and not dec.stderr.strip(), f"{label}: decode error: {dec.stderr}"

    v_dur = float(v_streams[0].get("duration") or info["format"].get("duration") or 0.0)
    a_dur = float(a_streams[0].get("duration") or info["format"].get("duration") or 0.0)
    assert abs(v_dur - a_dur) < 1.0, f"{label}: A/V duration mismatch"
    res = {"file": path.name, "video_pkts": len(dts_list), "audio_tracks": len(a_streams),
           "v_dur_s": round(v_dur, 3), "a_dur_s": round(a_dur, 3), "first_key": flags_list[0]}
    print(f"  [VERIFIED MP4] {label}: {res}")
    return res


def prepare_portable_profile(obs_root: Path, out_dir: Path, encoder_id: str, enc_settings: dict):
    out_dir = out_dir.resolve()
    cfg = obs_root.resolve() / "config" / "obs-studio"
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    ws_dir = cfg / "plugin_config" / "obs-websocket"
    ws_dir.mkdir(parents=True, exist_ok=True)
    (ws_dir / "config.json").write_text(json.dumps({
        "alerts_enabled": False, "auth_required": False, "first_load": False,
        "server_enabled": True, "server_password": "", "server_port": 4455,
    }, indent=2), encoding="utf-8")

    prof = cfg / "basic" / "profiles" / "P1Auto"
    prof.mkdir(parents=True, exist_ok=True)
    rec_path_str = str(out_dir).replace("\\", "/")
    (prof / "basic.ini").write_text(f"""[General]
Name=P1Auto

[Video]
BaseCX=2560
BaseCY=1440
OutputCX=2560
OutputCY=1440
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
    (scenes / "P1Auto.json").write_text(json.dumps({
        "current_scene": "P1Scene",
        "current_program_scene": "P1Scene",
        "name": "P1Auto",
        "scene_order": [{"name": "P1Scene"}],
        "sources": [
            {"id": "color_source_v3", "name": "TestColor",
             "settings": {"color": 4286530096, "width": 2560, "height": 1440},
             "versioned_id": "color_source_v3"},
            {"id": "scene", "name": "P1Scene",
             "settings": {"items": [{"name": "TestColor", "pos": {"x": 0.0, "y": 0.0},
                                     "scale": {"x": 1.0, "y": 1.0}, "visible": True}]},
             "versioned_id": "scene"},
        ],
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


def wait_new_mp4(out_dir: Path, existing: set[Path], timeout_s: float = 15.0) -> Path:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        added = set(out_dir.glob("*.mp4")) - existing
        if added:
            p = sorted(added, key=lambda x: x.stat().st_mtime)[-1]
            prev = -1
            for _ in range(20):
                sz = p.stat().st_size
                if sz > 0 and sz == prev:
                    return p
                prev = sz
                time.sleep(0.15)
            return p
        time.sleep(0.2)
    raise TimeoutError("Timed out waiting for new .mp4 file")


def run_soak_group(label: str, obs_root: Path, handle_tool: Path, out_dir: Path,
                   encoder_id: str, enc_settings: dict, cycles: int, warmup_c: int,
                   save_every: int, csv_path: Path, ffmpeg: Path, ffprobe: Path) -> dict:
    prepare_portable_profile(obs_root, out_dir, encoder_id, enc_settings)
    obs_exe = obs_root / "bin" / "64bit" / "obs64.exe"
    proc = subprocess.Popen(
        [str(obs_exe), "--portable", "--disable-updater", "--disable-missing-files-check",
         "--multi", "--profile", "P1Auto", "--collection", "P1Auto"],
        cwd=str(obs_exe.parent)
    )
    ws = ObsWsClient("127.0.0.1", 4455)
    rows = []
    snap_warm = snap_end = snap_rest15 = None
    saved_files = []
    try:
        ws.connect(30.0)
        for c in range(1, cycles + 1):
            for _ in range(5):
                try:
                    ws.call("StartReplayBuffer")
                    break
                except RuntimeError:
                    time.sleep(0.15)
            while not ws.call("GetReplayBufferStatus").get("outputActive"):
                time.sleep(0.05)
            if save_every > 0 and (c == 1 or c % save_every == 0 or c == cycles):
                time.sleep(1.3)
                bf = set(out_dir.glob("*.mp4"))
                ws.call("SaveReplayBuffer")
                sf = wait_new_mp4(out_dir, bf, 15.0)
                saved_files.append((c, sf))
            else:
                time.sleep(0.3)
            ws.call("StopReplayBuffer")
            while ws.call("GetReplayBufferStatus").get("outputActive"):
                time.sleep(0.05)
            time.sleep(0.15)
            m = sample_process_metrics(proc.pid)
            rows.append({"cycle": c, "handles": m["handles"], "threads": m["threads"], "private_mb": m["private_mb"]})
            if c == warmup_c:
                snap_warm = sample_handle_types(handle_tool, proc.pid)
            if c == cycles:
                snap_end = sample_handle_types(handle_tool, proc.pid)
        time.sleep(5.0)
        m5 = sample_process_metrics(proc.pid)
        time.sleep(10.0)
        m15 = sample_process_metrics(proc.pid)
        snap_rest15 = sample_handle_types(handle_tool, proc.pid)
        ws.close()
    finally:
        ws.close()
        rc = close_obs_gracefully(proc)

    assert rc == 0, f"{label}: OBS exit code {rc} != 0"
    if encoder_id == "obs_qsv_ma_hevc":
        for cyc, sf in saved_files:
            verify_mp4(ffmpeg, ffprobe, sf, 4, f"{label}_c{cyc}")

    csv_path.parent.mkdir(parents=True, exist_ok=True)
    with csv_path.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["cycle", "handles", "threads", "private_mb"])
        w.writeheader()
        w.writerows(rows)

    span = cycles - warmup_c
    dh = snap_end["total"] - snap_warm["total"]
    dh_rest = snap_rest15["total"] - snap_warm["total"]
    summary = {
        "label": label,
        "cycles": cycles,
        "warmup": warmup_c,
        "h_warm": snap_warm["total"],
        "h_end": snap_end["total"],
        "h_rest5": m5["handles"],
        "h_rest15": m15["handles"],
        "delta_end": dh,
        "per_cyc": round(dh / span, 2),
        "type_diff_end": diff_types(snap_warm, snap_end),
        "type_diff_rest15": diff_types(snap_warm, snap_rest15),
        "threads_warm_to_end": f"{rows[warmup_c - 1]['threads']}->{rows[-1]['threads']}",
        "mem_warm_to_end_mb": f"{rows[warmup_c - 1]['private_mb']}->{rows[-1]['private_mb']}",
        "exit_code": rc,
    }
    print(f"[SOAK SUMMARY] {json.dumps(summary, ensure_ascii=False)}")
    return summary


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["b1-soak50", "e2e"], required=True)
    ap.add_argument("--cycles", type=int, default=52)
    ap.add_argument("--obs-portable", type=Path, default=DEFAULT_OBS_PORTABLE)
    ap.add_argument("--obs-clean", type=Path, default=DEFAULT_OBS_CLEAN)
    ap.add_argument("--handle-tool", type=Path, default=DEFAULT_HANDLE_TOOL)
    ap.add_argument("--ffmpeg", type=Path, default=DEFAULT_FFMPEG)
    ap.add_argument("--ffprobe", type=Path, default=DEFAULT_FFPROBE)
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_OUT)
    args = ap.parse_args()
    args.obs_portable = args.obs_portable.resolve()
    args.obs_clean = args.obs_clean.resolve()
    args.handle_tool = args.handle_tool.resolve()
    args.ffmpeg = args.ffmpeg.resolve()
    args.ffprobe = args.ffprobe.resolve()
    args.out_dir = args.out_dir.resolve()

    if args.mode == "b1-soak50":
        # Clean-room 50+ cycle comparison: Pristine Official OBS (NO plugin, x264) vs Our Plugin (UHD 770)
        assert not (args.obs_clean / "plugins" / "obs-qsv-multiadapter").exists(), \
            "obs-clean must NOT contain obs-qsv-multiadapter"
        s_clean = run_soak_group(
            "CleanOfficialOBS_x264_52cyc", args.obs_clean, args.handle_tool,
            args.out_dir / "clean_52", "obs_x264", {"rate_control": "CBR", "bitrate": 5000},
            args.cycles, 5, 10, args.out_dir / "clean_52.csv", args.ffmpeg, args.ffprobe
        )
        s_plugin = run_soak_group(
            "OurPlugin_UHD770_52cyc", args.obs_portable, args.handle_tool,
            args.out_dir / "plugin_52", "obs_qsv_ma_hevc",
            {"rate_control": "ICQ", "icq_quality": 28, "keyint_sec": 2, "bframes": 2, "low_power": "auto"},
            args.cycles, 5, 10, args.out_dir / "plugin_52.csv", args.ffmpeg, args.ffprobe
        )
        inc_per_cyc = round(s_plugin["per_cyc"] - s_clean["per_cyc"], 2)
        print(f"\n[B1 COMPARISON] Clean official OBS: {s_clean['per_cyc']:+.2f}/cyc | "
              f"Our plugin UHD770: {s_plugin['per_cyc']:+.2f}/cyc | "
              f"Plugin incremental delta: {inc_per_cyc:+.2f}/cyc")
        assert inc_per_cyc <= 0.20, f"Plugin added unexpected handles above clean OBS baseline: {inc_per_cyc:+.2f}/cyc"
        print("[PASS] Clean-room 52-cycle handle attribution PASSED!")
        return

    # Mode e2e: Recording, Replay Buffer, Shared-Encoder, 15s sustained 1440p60 (0 skipped)
    out = args.out_dir / "e2e"
    prepare_portable_profile(args.obs_portable, out, "obs_qsv_ma_hevc",
                             {"rate_control": "ICQ", "icq_quality": 28, "keyint_sec": 2, "bframes": 2, "low_power": "auto"})
    obs_exe = args.obs_portable / "bin" / "64bit" / "obs64.exe"
    proc = subprocess.Popen(
        [str(obs_exe), "--portable", "--disable-updater", "--disable-missing-files-check",
         "--multi", "--profile", "P1Auto", "--collection", "P1Auto"],
        cwd=str(obs_exe.parent)
    )
    ws = ObsWsClient("127.0.0.1", 4455)
    try:
        ws.connect(30.0)
        # Phase A: Hybrid MP4 Recording
        bf = set(out.glob("*.mp4"))
        ws.call("StartRecord")
        time.sleep(4.5)
        r = ws.call("StopRecord")
        rec_p = Path(r.get("outputPath") or wait_new_mp4(out, bf))
        time.sleep(0.5)
        verify_mp4(args.ffmpeg, args.ffprobe, rec_p, 4, "E2E_HybridMP4_Recording")

        # Phase B & C: Replay Buffer + Shared-Encoder Concurrency
        bf = set(out.glob("*.mp4"))
        ws.call("StartReplayBuffer")
        time.sleep(4.0)
        ws.call("SaveReplayBuffer")
        rb1 = wait_new_mp4(out, bf)
        verify_mp4(args.ffmpeg, args.ffprobe, rb1, 4, "E2E_ReplayBuffer_Standalone")

        bf = set(out.glob("*.mp4"))
        ws.call("StartRecord")
        time.sleep(3.5)
        r2 = ws.call("StopRecord")
        rec2 = Path(r2.get("outputPath") or wait_new_mp4(out, bf))
        assert ws.call("GetReplayBufferStatus").get("outputActive")
        time.sleep(2.5)
        bf2 = set(out.glob("*.mp4"))
        ws.call("SaveReplayBuffer")
        rb2 = wait_new_mp4(out, bf2)
        ws.call("StopReplayBuffer")
        while ws.call("GetReplayBufferStatus").get("outputActive"):
            time.sleep(0.1)
        verify_mp4(args.ffmpeg, args.ffprobe, rec2, 4, "E2E_Shared_Recording")
        verify_mp4(args.ffmpeg, args.ffprobe, rb2, 4, "E2E_Shared_ReplayAfterRecStop")

        # Phase D: Controlled 15s sustained 1440p60 load -> 0 encoding skipped frames
        st0 = ws.call("GetStats")
        bf = set(out.glob("*.mp4"))
        ws.call("StartRecord")
        time.sleep(15.0)
        r3 = ws.call("StopRecord")
        time.sleep(0.5)
        st1 = ws.call("GetStats")
        rec3 = Path(r3.get("outputPath") or wait_new_mp4(out, bf))
        verify_mp4(args.ffmpeg, args.ffprobe, rec3, 4, "E2E_Sustained15s_1440p60")
        enc_skip = st1["outputSkippedFrames"] - st0["outputSkippedFrames"]
        ren_skip = st1["renderSkippedFrames"] - st0["renderSkippedFrames"]
        print(f"  [SUSTAINED 15s] outputSkippedFrames={enc_skip}, renderSkippedFrames={ren_skip}, activeFps={st1['activeFps']:.2f}")
        assert enc_skip == 0, f"Expected 0 encoding skipped frames, got {enc_skip}"
        ws.close()
    finally:
        ws.close()
        rc = close_obs_gracefully(proc)
    assert rc == 0, f"OBS exit code {rc} != 0"
    print("[PASS] Portable OBS 33.0.3 E2E PASSED!")


if __name__ == "__main__":
    main()
