# SPDX-License-Identifier: GPL-2.0-or-later
"""Run an unmodified Smart Replay Mover with two real save/move/restart cycles."""
import argparse
import configparser
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import time

import run_portable_obs_suite as portable


def wait_log(log, marker, count, timeout=40):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if log.read_text("utf-8", errors="replace").count(marker) >= count:
            return
        time.sleep(0.1)
    raise TimeoutError(f"Missing occurrence {count} of {marker}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--script", type=Path, required=True)
    parser.add_argument("--adapter-key", required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    args = parser.parse_args()
    root = portable.assert_portable_obs_root(portable.DEFAULT_OBS_PORTABLE)
    script = portable.assert_under_sandbox(args.script, "mover script")
    out = portable.assert_under_sandbox(args.out_dir, "test output")
    clip = out / "input" / "testsrc2.mp4"
    portable.create_texture_test_video(portable.DEFAULT_FFMPEG, clip)
    port = portable.pick_free_localhost_port()
    password = secrets.token_urlsafe(20)
    profile = "ProductionMover"
    media = out / "media"
    portable.prepare_portable_profile(root, media, "obs_qsv_ma_hevc_texture", {
        "adapter_id": args.adapter_key, "rate_control": "ICQ", "icq_quality": 28,
        "keyint_sec": 2, "bframes": 2, "low_power": "auto",
    }, port, password, profile, clip)
    basic = root / "config/obs-studio/basic"
    ini = basic / "profiles" / profile / "basic.ini"
    settings = configparser.ConfigParser(interpolation=None)
    settings.optionxform = str
    settings.read(ini, encoding="utf-8")
    settings["AdvOut"].update(RecRBTime="18000", RecRBSize="9999")
    with ini.open("w", encoding="utf-8") as stream:
        settings.write(stream, space_around_delimiters=False)
    scene_path = basic / "scenes" / (profile + ".json")
    scene = json.loads(scene_path.read_text("utf-8"))
    scene.setdefault("modules", {})["scripts-tool"] = [
        {"path": script.as_posix(), "settings": {
            "restart_buffer_after_save": True, "debug_mode": True,
            "auto_start_buffer": False, "show_notifications": False,
            "play_sound": False, "enable_thumbnails": False,
            "scan_all_processes": False, "app_name_folders": False,
            "title_for_unknown": False, "add_game_prefix": False,
            "folder_template": "MovedProbe", "fallback_folder": "MovedProbe",
            "duplicate_cooldown": 0, "delete_spam_files": False,
        }},
        {"path": Path(__file__).with_name("replay-observer.lua").resolve().as_posix(), "settings": {}},
    ]
    scene_path.write_text(json.dumps(scene), encoding="utf-8")
    temp = out / "temp"
    temp.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp))
    exe = root / "bin/64bit/obs64.exe"
    proc = subprocess.Popen([
        str(exe), "--portable", "--multi", "--disable-updater", "--disable-missing-files-check",
        "--profile", profile, "--collection", profile,
    ], cwd=exe.parent, env=env)
    ws = portable.ObsWsClient("127.0.0.1", port, password)
    try:
        ws.connect(proc, profile, 30)
        identity = portable.loaded_plugin_identity(proc.pid)
        log = max((root / "config/obs-studio/logs").glob("*.txt"), key=lambda p: p.stat().st_mtime)
        time.sleep(5)
        samples = {"before_rest5": portable.sample_process_metrics(proc.pid)}
        time.sleep(10)
        samples["before_rest15"] = portable.sample_process_metrics(proc.pid)
        ws.call("StartReplayBuffer")
        wait_log(log, "replay-observer started", 1)
        for cycle in (1, 2):
            time.sleep(10)
            ws.call("SaveReplayBuffer")
            wait_log(log, "replay-observer stopped", cycle)
            wait_log(log, "replay-observer started", cycle + 1)
            time.sleep(3)  # Allow the script's own verification timer to finish.
            portable.require(ws.call("GetReplayBufferStatus")["outputActive"], "Mover restart inactive")
        ws.call("StopReplayBuffer")
        wait_log(log, "replay-observer stopped", 3)
        time.sleep(5)
        samples["after_rest5"] = portable.sample_process_metrics(proc.pid)
        time.sleep(10)
        samples["after_rest15"] = portable.sample_process_metrics(proc.pid)
        (out / "resources.json").write_text(json.dumps(samples, indent=2), encoding="utf-8")
        deadline = time.monotonic() + 30
        while len(list((media / "MovedProbe").glob("*.mp4"))) < 2 and time.monotonic() < deadline:
            time.sleep(0.2)
    finally:
        ws.close()
        try:
            rc = portable.close_obs_gracefully(proc)
        finally:
            portable.disable_ws_config(root)
    shutil.copyfile(log, out / "obs.log")
    portable.require(rc == 0, f"OBS exit {rc}")
    log_text = log.read_text("utf-8", errors="replace")
    portable.require(log_text.count("Buffer verified active") == 2, "Mover did not verify both restarts")
    restart_errors = [line for line in log_text.splitlines()
                      if "[Smart Replay" in line and any(word in line.lower() for word in ("retry", "safety timeout"))]
    portable.require(not restart_errors, f"Mover retry/timeout {restart_errors}")
    events = [line.split("replay-observer ", 1)[1] for line in log.read_text("utf-8", errors="replace").splitlines()
              if "replay-observer " in line]
    portable.require(events == ["started", "saved", "stopped", "started", "saved", "stopped", "started", "stopped"],
                     f"Unexpected mover events {events}")
    files = sorted((media / "MovedProbe").glob("*.mp4"))
    portable.require(len(files) == 2 and not list(media.glob("*.mp4")), "Expected two moved files")
    results = {"plugin": identity, "script_sha256": hashlib.sha256(script.read_bytes()).hexdigest(), "events": events,
               "files": [{"name": p.name, "bytes": p.stat().st_size} for p in files], "marker_errors": []}
    for path in files:
        portable.verify_mp4(portable.DEFAULT_FFMPEG, portable.DEFAULT_FFPROBE, path, 4, path.name)
        try:
            portable.verify_texture_video_changes(portable.DEFAULT_FFMPEG, path, path.name)
        except RuntimeError as error:
            results["marker_errors"].append(str(error))
    (out / "result.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    portable.require(not results["marker_errors"], str(results["marker_errors"]))
    print("PASS full mover save/move/restart", out)


if __name__ == "__main__":
    main()
