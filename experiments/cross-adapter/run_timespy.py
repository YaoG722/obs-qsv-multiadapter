"""Launch one isolated Time Spy OBS capture and collect until finish.signal appears."""
import argparse
import ctypes
from ctypes import wintypes
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import time

sys.path.insert(0, str(Path("tests/integration").resolve()))
import run_portable_obs_suite as obs_helpers


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def loaded_modules(pid):
    command = (
        f"(Get-Process -Id {pid}).Modules | Select-Object ModuleName,FileName "
        "| ConvertTo-Json -Compress"
    )
    data = subprocess.check_output(
        ["powershell", "-NoProfile", "-Command", command],
        encoding="utf-8", errors="replace",
    )
    modules = json.loads(data)
    return modules if isinstance(modules, list) else [modules]


def obs_windows(pid):
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(hwnd, _):
        owner = wintypes.DWORD()
        ctypes.windll.user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            title = ctypes.create_unicode_buffer(512)
            ctypes.windll.user32.GetWindowTextW(hwnd, title, len(title))
            if title.value.startswith("OBS "):
                found.append((hwnd, bool(ctypes.windll.user32.IsWindowVisible(hwnd))))
        return True

    ctypes.windll.user32.EnumWindows(visit, 0)
    return found


def wait_for_replay_log(log, initial_stops, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = log.read_text("utf-8-sig", errors="replace")
        if text.count("==== Replay Buffer Stop") > initial_stops:
            return
        time.sleep(0.1)
    raise TimeoutError("OBS log did not confirm replay buffer stop")


def run(args):
    require(ctypes.windll.shell32.IsUserAnAdmin(), "Run this collector from an elevated terminal")
    root = obs_helpers.assert_portable_obs_root(args.obs_root.resolve())
    output = obs_helpers.assert_under_sandbox(args.output, "output")
    require(not args.candidate or args.group == "B", "--candidate applies to group B only")
    output.mkdir(parents=True, exist_ok=False)
    cfg = root / "config/obs-studio"
    profile = cfg / "basic/profiles" / args.profile
    settings = json.loads((profile / "recordEncoder.json").read_text(encoding="utf-8"))
    basic = (profile / "basic.ini").read_text(encoding="utf-8-sig")
    expected_encoder = "obs_qsv11_hevc" if args.group == "A" else (
        "obs_qsv_ma_hevc_texture" if args.candidate else "obs_qsv_ma_stage_trial")
    require(re.search(rf"(?m)^RecEncoder={re.escape(expected_encoder)}$", basic) is not None,
            f"Profile must select {expected_encoder}")
    require("RecRB=true" in basic and "RecRBTime=18000" in basic and "RecRBSize=9999" in basic,
            "Replay buffer settings differ from the agreed Time Spy setup")
    require(all(value in basic for value in ("ColorFormat=NV12", "ColorSpace=709", "ColorRange=Partial",
                                               "FPSCommon=60", "RecTracks=15", "RecFormat2=hybrid_mp4")),
            "Profile video or audio settings differ from the agreed setup")
    output_path = str(output).replace("\\", "/")
    basic, changed_paths = re.subn(
        r"(?m)^(FilePath|RecFilePath|FFFilePath)=.*$",
        lambda match: f"{match.group(1)}={output_path}", basic,
    )
    require(changed_paths > 0, "Could not redirect the cloned OBS profile to this run's output directory")
    (profile / "basic.ini").write_text(basic, encoding="utf-8")
    if args.group == "B":
        require(settings.get("adapter_id") == "pci:8086:a780:d0001458@0000:00:02.0",
                "Group B must target the UHD 770")
        require(settings.get("rate_control") == "ICQ" and settings.get("icq_quality") == 28 and
                settings.get("bframes") == 2 and settings.get("keyint_sec") == 2,
                "Group B encoder settings differ from the agreed setup")
        require((root / "plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll").is_file(),
                "The test plugin is missing from this Portable OBS")
    require(not list(output.glob("*.mp4")), "Output folder must be empty before the run")

    ws_dir = cfg / "plugin_config/obs-websocket"
    ws_dir.mkdir(parents=True, exist_ok=True)
    port = obs_helpers.pick_free_localhost_port()
    password = secrets.token_urlsafe(24)
    (ws_dir / "config.json").write_text(json.dumps({
        "alerts_enabled": False, "auth_required": True, "first_load": False,
        "server_enabled": True, "server_password": password, "server_port": port,
    }, indent=2), encoding="utf-8")

    env = os.environ.copy()
    if args.group == "B" and not args.candidate:
        env.update({
            "STAGE_SCHEDULE": "fixed",
            "STAGE_ORDER": "00",
            "STAGE_TRACE_EVERY": "60",
            "STAGE_TRACE": str(output / "stage-trace.txt"),
            "STAGE_STATS": str(output / "stage-stats.txt"),
        })

    exe = root / "bin/64bit/obs64.exe"
    proc = subprocess.Popen([
        str(exe), "--portable", "--multi", "--disable-updater", "--disable-shutdown-check",
        "--disable-missing-files-check", "--minimize-to-tray", "--profile", args.profile,
        "--collection", "TimeSpy",
    ], cwd=exe.parent, env=env)
    ws = obs_helpers.ObsWsClient("127.0.0.1", port, password)
    finished = False
    try:
        ws.connect(proc, args.profile, 30)
        require(ws.call("GetSceneCollectionList")["currentSceneCollectionName"] == "TimeSpy",
                "Time Spy scene collection did not load")
        capture = ws.call("GetSourceActive", {"sourceName": "游戏采集"})
        require(capture.get("videoShowing"), "Game Capture is not showing")
        require(not any(ws.call(name)["outputActive"] for name in (
            "GetReplayBufferStatus", "GetRecordStatus", "GetStreamStatus", "GetVirtualCamStatus")),
            "An OBS output was already active before preflight")
        windows = obs_windows(proc.pid)
        require(len(windows) == 1 and not windows[0][1], f"OBS should be hidden to tray: {windows}")

        modules = loaded_modules(proc.pid)
        required_names = {"obs64.exe", "obs.dll", "obs-qsv11.dll"}
        if args.group == "B":
            required_names.add("obs-qsv-multiadapter.dll")
        selected = {}
        for module in modules:
            name = module["ModuleName"].lower()
            if name not in required_names:
                continue
            path = Path(module["FileName"]).resolve()
            require(path.is_relative_to(root), f"Unexpected module path: {path}")
            selected[name] = {
                "path": str(path),
                "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            }
        require(set(selected) == required_names, f"Unexpected loaded module set: {selected}")
        if args.group == "B":
            require(selected["obs-qsv-multiadapter.dll"]["sha256"] == args.plugin_sha256.lower(),
                    "Loaded bridge DLL hash differs from the frozen test build")

        log = max((cfg / "logs").glob("*.txt"), key=lambda path: path.stat().st_mtime)
        text = log.read_text("utf-8-sig", errors="replace")
        require("Running as administrator: true" in text, "OBS did not start elevated")
        require("Hardware-Accelerated GPU Scheduling enabled" in text, "HAGS was not enabled")
        require("Intel(R) Arc(TM) B580 Graphics" in text, "OBS render adapter is not the B580")
        if args.group == "B":
            require(expected_encoder in text, f"Missing encoder registration: {expected_encoder}")

        initial_stops = text.count("==== Replay Buffer Stop")
        ws.call("StartReplayBuffer")
        obs_helpers.wait_rb_state(ws, True, 15)
        time.sleep(2)
        text = log.read_text("utf-8-sig", errors="replace")
        if args.group == "A":
            require(re.search(r"surf:\s+Texture", text) is not None, "Official QSV did not select texture input")
        else:
            if args.candidate:
                require(any("Ready on 'Intel(R) UHD Graphics 770" in line and
                            "input=cross-adapter staging" in line for line in text.splitlines()),
                        "Candidate did not bind UHD 770 with cross-adapter staging")
            else:
                require("Intel(R) UHD Graphics 770" in text and "input=NV12 texture" in text,
                        "The bridge did not report UHD 770 texture-input encoding")
            require("Negotiated HEVC params" in text and "RC=ICQ" in text,
                    "Could not confirm the negotiated bridge encoder parameters")

        ready = {
            "group": args.group, "pid": proc.pid, "utc": datetime.now(timezone.utc).isoformat(),
            "obs_root": str(root), "profile": args.profile, "log": str(log),
            "loaded_modules": selected, "encoder_id": expected_encoder,
            "encoder_settings": settings, "game_capture_showing": capture.get("videoShowing"),
        }
        (output / "ready.json").write_text(json.dumps(ready, indent=2), encoding="utf-8")
        print(f"READY group={args.group} pid={proc.pid} log={log} output={output}", flush=True)
        print("Start Time Spy manually. After it completes, signal this collector to save and stop.", flush=True)
        stats_path = output / "obs-stats.jsonl"
        started = time.monotonic()
        with stats_path.open("x", encoding="utf-8") as stream:
            while not (output / "finish.signal").exists() and not (output / "abort.signal").exists():
                stream.write(json.dumps({
                    "utc": datetime.now(timezone.utc).isoformat(), "stats": ws.call("GetStats"),
                }) + "\n")
                stream.flush()
                if args.duration_seconds and time.monotonic() - started >= args.duration_seconds:
                    break
                time.sleep(1)

        before = set(output.glob("*.mp4"))
        ws.call("SaveReplayBuffer")
        replay = obs_helpers.wait_new_mp4(output, before, 30)
        ws.call("StopReplayBuffer")
        obs_helpers.wait_rb_state(ws, False, 15)
        wait_for_replay_log(log, initial_stops)
        obs_helpers.verify_mp4(obs_helpers.DEFAULT_FFMPEG, obs_helpers.DEFAULT_FFPROBE, replay, 4, args.group)
        finished = True
    finally:
        ws.close()
        if proc.poll() is None:
            windows = obs_windows(proc.pid)
            if len(windows) == 1:
                ctypes.windll.user32.PostMessageW(windows[0][0], 0x10, 0, 0)
            try:
                rc = proc.wait(timeout=45)
            except subprocess.TimeoutExpired:
                (output / "obs-exit-timeout.txt").write_text(
                    f"OBS PID {proc.pid} remained active after WM_CLOSE. It was left running.\n",
                    encoding="utf-8",
                )
                raise RuntimeError(f"OBS PID {proc.pid} did not exit within 45 seconds")
            require(rc == 0, f"OBS exit code {rc}")
        obs_helpers.disable_ws_config(root)
    if finished:
        (output / "done.json").write_text(json.dumps({
            "group": args.group, "utc": datetime.now(timezone.utc).isoformat(),
            "exit_code": proc.returncode,
        }, indent=2), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("group", choices=("A", "B"))
    parser.add_argument("--obs-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--plugin-sha256", default="")
    parser.add_argument("--candidate", action="store_true",
                        help="Group B uses the production HEVC texture entry without trial instrumentation")
    parser.add_argument("--duration-seconds", type=int, default=0,
                        help="Optional bounded preflight. Omit for manual Time Spy capture.")
    run(parser.parse_args())


if __name__ == "__main__":
    main()
