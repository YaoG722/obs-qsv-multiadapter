"""Verify every decoded 4:2:0 plane against the four known input phases."""
import subprocess
import sys

width, height = 2560, 1440
size = width * height
cmd = [sys.argv[1], "-v", "error", "-xerror", "-i", sys.argv[2],
       "-f", "rawvideo", "-pix_fmt", "yuv420p", "pipe:1"]
with subprocess.Popen(cmd, stdout=subprocess.PIPE) as process:
    try:
        max_error = 0
        for frame in range(48):
            data = process.stdout.read(size * 3 // 2)
            if len(data) != size * 3 // 2:
                raise ValueError(f"short frame {frame}")
            phase = frame % 4
            for plane, expected in [(data[:size], 40 + phase * 45),
                                    (data[size:size + size // 4], 72 + phase * 23),
                                    (data[size + size // 4:], 184 - phase * 21)]:
                error = max(expected - min(plane), max(plane) - expected)
                if error > 4:
                    raise ValueError(f"frame {frame} expected {expected}, max error {error}")
                max_error = max(max_error, error)
        if process.stdout.read(1) or process.wait():
            raise ValueError("unexpected trailing frame or decoder error")
    finally:
        process.kill()
print(f"48 decoded frames in order, every Y/U/V sample checked, max error {max_error}")
