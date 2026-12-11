# SPDX-License-Identifier: GPL-2.0-or-later
"""Two-instance preparation crossover using production-preparation-control.patch."""
import argparse
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/integration"))
import run_portable_obs_suite as portable


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--order", choices=("10", "01"), required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    args = parser.parse_args()
    out = portable.assert_under_sandbox(args.out_dir, "crossover output")
    root = portable.assert_portable_obs_root(portable.DEFAULT_OBS_PORTABLE)
    clip = out / "input/testsrc2.mp4"
    portable.create_texture_test_video(portable.DEFAULT_FFMPEG, clip)
    port = portable.pick_free_localhost_port()
    password = secrets.token_urlsafe(20)
    profile = "PreparationControl"
    portable.prepare_portable_profile(root, out / "media", "obs_qsv_ma_hevc_texture", {
        "adapter_id": "pci:8086:a780:d0001458@0000:00:02.0", "rate_control": "ICQ",
        "icq_quality": 28, "bframes": 2, "keyint_sec": 2,
    }, port, password, profile, clip)
    exe = root / "bin/64bit/obs64.exe"
    proc = subprocess.Popen([
        str(exe), "--portable", "--multi", "--disable-updater", "--disable-missing-files-check",
        "--profile", profile, "--collection", profile,
    ], cwd=exe.parent, env=dict(os.environ, STAGE_ORDER=args.order))
    ws = portable.ObsWsClient("127.0.0.1", port, password)
    requests = []
    files = []
    try:
        ws.connect(proc, profile, 30)
        log = max((root / "config/obs-studio/logs").glob("*.txt"), key=lambda p: p.stat().st_mtime)
        identity = portable.loaded_plugin_identity(proc.pid)
        for enabled in args.order:
            time.sleep(5)
            started = time.perf_counter()
            ws.call("StartRecord")
            returned = time.perf_counter()
            time.sleep(5)
            file = Path(ws.call("StopRecord")["outputPath"])
            files.append(file)
            requests.append({"prepare": enabled == "1", "request_to_return_ms": 1000 * (returned - started)})
            deadline = time.monotonic() + 10
            while ws.call("GetRecordStatus")["outputActive"]:
                portable.require(time.monotonic() < deadline, "Recording stop timeout")
                time.sleep(0.1)
            time.sleep(0.5)
    finally:
        ws.close()
        rc = portable.close_obs_gracefully(proc)
        portable.disable_ws_config(root)
    shutil.copyfile(log, out / "obs.log")
    portable.require(rc == 0, f"OBS exit {rc}")
    errors = []
    for file in files:
        portable.verify_mp4(portable.DEFAULT_FFMPEG, portable.DEFAULT_FFPROBE, file, 4, file.name)
        try:
            portable.verify_texture_video_changes(portable.DEFAULT_FFMPEG, file, file.name)
        except RuntimeError as error:
            errors.append(str(error))
    (out / "result.json").write_text(json.dumps({
        "identity": identity, "requests": requests, "marker_errors": errors,
    }, indent=2), encoding="utf-8")
    portable.require(not errors, str(errors))


if __name__ == "__main__":
    main()
