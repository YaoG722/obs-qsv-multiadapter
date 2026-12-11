"""Two event-driven save/restart cycles in a dedicated Portable OBS research copy."""
import argparse
import configparser
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/integration"))
import run_portable_obs_suite as portable


def wait_count(log, event, count, timeout=25):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if log.read_text("utf-8", errors="replace").count("replay-probe " + event) >= count:
            return
        time.sleep(0.1)
    raise TimeoutError(f"Missing {event} occurrence {count} in {log}")


def verify_restart_events(log):
    events = []
    for line in log.read_text("utf-8", errors="replace").splitlines():
        _, marker, detail = line.partition("replay-probe ")
        if marker:
            events.append("saved" if detail.startswith("saved bytes=") else detail)
    cycle = ["saved", "stop request", "stopped", "start request", "started", "verified"]
    expected = ["loaded", "started"] + cycle * 2 + ["stopped"]
    portable.require(events == expected, f"Unexpected restart sequence: {events}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("portable_root", type=Path)
    parser.add_argument("adapter_id", help="Persistent PCI identity of the target encoder")
    args = parser.parse_args()
    root = portable.assert_portable_obs_root(args.portable_root)
    base = portable.SANDBOX_ROOT / "stage-portable"
    clip = base / "marker-yuv.mkv"
    if not clip.is_file():
        raise FileNotFoundError("Generate marker-yuv.mkv with run_paced.py first")
    out = portable.SANDBOX_ROOT / "baseline-review" / f"events-{time.time_ns()}"
    profile = "StagingReplayEvents"
    port = portable.pick_free_localhost_port()
    password = secrets.token_urlsafe(20)
    settings = dict(adapter_id=args.adapter_id, rate_control="ICQ", icq_quality=28, bframes=2, keyint_sec=2)
    env = dict(os.environ, STAGE_SCHEDULE="fixed", STAGE_ORDER="0" * 9, STAGE_FORCE_NOT_READY="0",
               STAGE_STATS=str(out / "stage-stats.txt"), STAGE_TRACE=str(out / "trace.txt"), STAGE_TRACE_EVERY="1")
    exe = root / "bin/64bit/obs64.exe"
    ws = portable.ObsWsClient("127.0.0.1", port, password)
    proc = None
    try:
        portable.prepare_portable_profile(root, out, "obs_qsv_ma_stage_trial", settings, port, password, profile, clip)
        config = root / "config/obs-studio/basic"
        ini = config / "profiles" / profile / "basic.ini"
        profile_ini = configparser.ConfigParser(interpolation=None)
        profile_ini.optionxform = str
        profile_ini.read(ini, encoding="utf-8")
        profile_ini["AdvOut"].update({"RecRBTime": "18000", "RecRBSize": "9999"})
        with ini.open("w", encoding="utf-8") as stream:
            profile_ini.write(stream, space_around_delimiters=False)
        collection = config / "scenes" / (profile + ".json")
        scene = json.loads(collection.read_text("utf-8"))
        script = Path(__file__).resolve().with_name("replay-events.lua")
        scene.setdefault("modules", {})["scripts-tool"] = [{"path": script.as_posix(), "settings": {}}]
        collection.write_text(json.dumps(scene), encoding="utf-8")
        proc = subprocess.Popen([exe, "--portable", "--multi", "--disable-updater", "--disable-shutdown-check",
                                 "--profile", profile, "--collection", profile], cwd=exe.parent, env=env)
        ws.connect(proc, profile, 30)
        log = max((root / "config/obs-studio/logs").glob("*.txt"), key=lambda p: p.stat().st_mtime)
        wait_count(log, "loaded", 1)
        ws.call("StartReplayBuffer")
        wait_count(log, "started", 1)
        for cycle in (1, 2):
            time.sleep(4)
            ws.call("SaveReplayBuffer")
            wait_count(log, "verified", cycle)
            wait_count(log, "started", cycle + 1)
        ws.call("StopReplayBuffer")
        wait_count(log, "stopped", 3)
    finally:
        ws.close()
        try:
            rc = portable.close_obs_gracefully(proc) if proc else None
        finally:
            portable.disable_ws_config(root)
    portable.require(rc == 0, f"Portable exit {rc}")
    verify_restart_events(log)
    files = sorted(out.glob("*.mp4"))
    portable.require(len(files) == 2, "Expected two distinct saved replays")
    for path in files:
        portable.verify_mp4(portable.DEFAULT_FFMPEG, portable.DEFAULT_FFPROBE, path, 4, path.name)
    print(out, log)


if __name__ == "__main__":
    main()
