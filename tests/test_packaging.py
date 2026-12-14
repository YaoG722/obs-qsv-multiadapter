# SPDX-License-Identifier: GPL-2.0-or-later
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import package


REVISION = "a" * 40


class PackageTests(unittest.TestCase):
    def setUp(self):
        (package.ROOT / "_sandbox").mkdir(exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(dir=package.ROOT / "_sandbox")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_source_manifest_requires_all_pinned_inputs(self):
        manifest = self.root / "SOURCES.txt"
        contents = package.source_manifest(REVISION)
        manifest.write_text(contents, encoding="ascii")
        self.assertEqual(package.read_revision(manifest), REVISION)
        manifest.write_bytes(contents.rstrip().encode("ascii"))
        self.assertEqual(package.read_revision(manifest), REVISION)
        for changed in (
            contents.replace(package.NAME, "other", 1),
            contents.replace(package.VPL, "0" * 40),
            contents.replace(package.OBS, "0" * 40),
            contents.replace(package.OBS_DLL, "0" * 64),
            contents + "unexpected\n",
            contents.splitlines()[0],
            contents.replace(REVISION, "a" * 12),
            contents.replace(REVISION, "short"),
        ):
            manifest.write_text(changed, encoding="ascii")
            with self.subTest(changed=changed[-24:]), self.assertRaises(ValueError):
                package.read_revision(manifest)

    def test_package_failure_leaves_retryable_destination(self):
        output = self.root / "_sandbox" / "packages" / REVISION[:12]

        def make_assets(source, assets, *_):
            source.mkdir()
            (assets / "candidate.txt").write_text("complete")
            if not complete:
                raise RuntimeError("simulated build failure")

        with (
            patch.object(package, "ROOT", self.root),
            patch.object(package.subprocess, "check_output", side_effect=[REVISION, b""] * 3),
            patch.object(package, "make_assets", side_effect=make_assets),
        ):
            complete = False
            with self.assertRaisesRegex(RuntimeError, "simulated"):
                package.package(None)
            self.assertEqual(list(output.parent.iterdir()), [])

            complete = True
            with redirect_stdout(StringIO()):
                package.package(None)
            with self.assertRaises(FileExistsError):
                package.package(None)

        self.assertEqual((output / "candidate.txt").read_text(), "complete")
        self.assertEqual(list(output.parent.iterdir()), [output])

    def test_dirty_checkout_refuses_to_package(self):
        with (
            patch.object(package.subprocess, "check_output", side_effect=[REVISION, b"?? untracked-file"]),
            self.assertRaisesRegex(RuntimeError, "Commit the intended changes first"),
        ):
            package.package(None)

    def test_wrong_obs_binary_is_rejected_before_build(self):
        with self.assertRaisesRegex(ValueError, "Expected obs.dll"):
            package.build(self.root, package.ROOT / "LICENSE", REVISION)


if __name__ == "__main__":
    unittest.main()
