# SPDX-License-Identifier: GPL-2.0-or-later
"""Run with python -B -O tests/integration/test_portable_verifier.py on Windows."""
import json
import unittest
from pathlib import Path
from unittest.mock import MagicMock, patch

import run_portable_obs_suite as suite


def frame(data):
    payload = json.dumps(data).encode()
    return bytes([0x81, len(payload)]) + payload


class PortableVerifierTests(unittest.TestCase):
    def test_upgrade_with_hello_in_same_read(self):
        hello = frame({"op": 0, "d": {"authentication": {"salt": "s", "challenge": "c"}}})
        sock = MagicMock()
        identified = frame({"op": 2})
        sock.recv.side_effect = [b"HTTP/1.1 101 Switching Protocols\r\n\r\n" + hello,
                                 identified[:2], identified[2:]]
        client = suite.ObsWsClient("127.0.0.1", 1, "ephemeral")
        with patch.object(suite.socket, "create_connection", return_value=sock), \
             patch.object(client, "call", return_value={"currentProfileName": "Test"}):
            client.connect(MagicMock(poll=lambda: None), "Test", timeout_s=0.5)
        self.assertEqual(sock.sendall.call_count, 2)
        client.close()

    def test_sandbox_and_acceptance_checks_under_optimization(self):
        with self.assertRaises(ValueError):
            suite.assert_under_sandbox(suite.ROOT, "invalid")
        with self.assertRaises(RuntimeError):
            suite.require(False, "invalid sample")

    def test_invalid_fourth_audio_track(self):
        streams = [{"index": 0, "codec_type": "video", "codec_name": "hevc",
                    "width": 2560, "height": 1440, "duration": "4"}]
        streams.extend({"index": i, "codec_type": "audio", "codec_name": "aac", "duration": "4"} for i in range(1, 5))
        packets = [{"stream_index": i, "pts": t, "dts": t, "flags": "K"}
                   for i in range(5) for t in range(10)]
        for problem in ("missing timestamp", "track durations differ"):
            with self.subTest(problem=problem):
                if problem == "missing timestamp":
                    packets[-1].pop("pts")
                else:
                    packets[-1]["pts"] = 9
                    streams[-1]["duration"] = "2"
                with patch.object(suite.subprocess, "check_output", side_effect=[
                    json.dumps({"streams": streams}), json.dumps({"packets": packets})
                ]), patch.object(suite.subprocess, "run", return_value=MagicMock(returncode=0, stderr="")), \
                     self.assertRaisesRegex(RuntimeError, problem):
                    suite.verify_mp4(Path("ffmpeg"), Path("ffprobe"), Path(__file__), 4, "fixture")


if __name__ == "__main__":
    unittest.main()
