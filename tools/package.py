# SPDX-License-Identifier: GPL-2.0-or-later
"""Build local Windows review assets from Git, or rebuild an extracted source ZIP."""
import hashlib
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import re
import subprocess
import sys
from zipfile import ZipFile, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parents[1]
NAME = "obs-qsv-multiadapter"
OBS = "f2aa9ce69caa7239ef26660b5889de4f53d9880e"
VPL = "ec718e8ede859f16d29c3cdeba3a3025031bc83d"
OBS_DLL = "4aa1efd403d8c61a54c2e72d04c9b94dad9d53f0d96cd5d6e61b2fc218b67f0f"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def source_manifest(revision):
    if not re.fullmatch(r"[0-9a-f]{40}", revision):
        raise ValueError("Expected a full Git commit ID")
    return (f"{NAME} {revision}\nlibvpl {VPL}\nobs-studio {OBS}\n"
            f"obs.dll SHA-256 {OBS_DLL}\n")


def read_revision(manifest):
    text = manifest.read_text(encoding="ascii")
    revision = text.partition("\n")[0].removeprefix(NAME + " ")
    if text.splitlines() != source_manifest(revision).splitlines():
        raise ValueError("SOURCES.txt does not match the project and dependencies")
    return revision


def build(root, obs, revision):
    if sha(obs) != OBS_DLL:
        raise ValueError("Expected obs.dll from OBS Studio 33.0.3 Windows x64 ZIP")
    if os.environ.get("VSCMD_ARG_TGT_ARCH") != "x64":
        raise RuntimeError("Run from an x64 Visual Studio developer shell")
    for key in ("CL", "_CL_", "LINK", "_LINK_", "ONEVPL_API_HEADER_DIRECTORY"):
        if os.environ.get(key):
            raise RuntimeError(f"Unset {key} before building")
    # MSVC 19.44's legacy lambda names still depend on the absolute source path.
    env = dict(os.environ, CL=f'/Zc:lambda /experimental:deterministic "/pathmap:{root}=."')
    print(f"MSVC tools {os.environ.get('VCToolsVersion', 'unknown')}, "
          f"Windows SDK {os.environ.get('WindowsSDKVersion', 'unknown')}", flush=True)

    def run(*args):
        subprocess.run(args, check=True, cwd=root, env=env)

    imports = root / "_sandbox/imports"
    imports.mkdir(parents=True)
    exports = subprocess.check_output(["dumpbin", "/nologo", "/exports", obs])
    names = re.findall(rb"^\s*\d+\s+[\dA-F]+\s+[\dA-F]+\s+(\w+)", exports, re.M)
    if b"obs_register_encoder_s" not in names:
        raise RuntimeError("Could not read obs.dll exports")
    (imports / "obs.def").write_bytes(b"LIBRARY obs\nEXPORTS\n" + b"\n".join(names) + b"\n")
    run("lib", "/nologo", "/machine:x64", "/def:_sandbox/imports/obs.def",
        "/out:_sandbox/imports/obs.lib")
    run("cmake", "--preset", "windows-release", "-DCMAKE_MODULE_LINKER_FLAGS=/Brepro",
        "-DINSTALL_LIB=OFF",  # Only link the dispatcher, skip libvpl's CRT installation rules.
        f"-DPython3_EXECUTABLE={sys.executable}", f"-DQSV_MA_REVISION={revision}")
    run("cmake", "--build", "--preset", "windows-release", "-j", "5")
    run("ctest", "--preset", "windows-release", "--no-tests=error")
    folder = root / "_sandbox/build-release"
    dll = folder / "package" / NAME / f"{NAME}.dll"
    run("dumpbin", "/dependents", "/exports", dll)
    print(f"{sha(dll)}  {dll.name}")
    return dll


def export(repo, commit, target, *paths):
    # Only committed files can enter the source bundle, even in ignored directories.
    target.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=target.parent) as tmp:
        archive = Path(tmp) / "tree.zip"
        subprocess.run(["git", "-C", repo, "-c", "core.autocrlf=false", "-c", "core.eol=lf",
                        "archive", "--format=zip", "-o", archive, commit, "--", *paths], check=True)
        with ZipFile(archive) as z:
            z.extractall(target)


def package(obs):
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    manifest = source_manifest(revision)
    if subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=normal"], cwd=ROOT):
        raise RuntimeError("Commit the intended changes first")
    out = ROOT / "_sandbox/packages" / revision[:12]
    if out.exists():
        raise FileExistsError(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as tmp:
        assets = Path(tmp) / "assets"
        assets.mkdir()
        make_assets(Path(tmp) / "source", assets, obs, revision, manifest)
        # On Windows rename fails if another build has already claimed this path.
        assets.rename(out)
    print(out)


def make_assets(src, out, obs, revision, manifest):
    export(ROOT, revision, src)
    export(ROOT / "_refs/libvpl", VPL, src / "_refs/libvpl", "LICENSE", "third-party-programs.txt",
           "version.txt", "CMakeLists.txt", "cmake", "api/CMakeLists.txt", "api/vpl", "env",
           "examples/CMakeLists.txt", "libvpl/CMakeLists.txt", "libvpl/src", "libvpl/cmake",
           "libvpl/pkgconfig")
    export(ROOT / "_refs/obs-studio", OBS, src / "_refs/obs-studio", "COPYING", "libobs")
    (src / "SOURCES.txt").write_text(manifest, encoding="ascii")
    version = re.search(r"project\(obs-qsv-multiadapter VERSION (\d+\.\d+\.\d+) ",
                        (src / "CMakeLists.txt").read_text(encoding="utf-8"))[1]
    source = out / f"{NAME}-{version}-source.zip"
    binary = out / f"{NAME}-{version}-windows-x64.zip"
    with ZipFile(source, "x", ZIP_DEFLATED) as z:
        for file in sorted(src.rglob("*")):
            if file.is_file():
                z.write(file, file.relative_to(src))
    dll = build(src, obs, revision)
    with ZipFile(binary, "x", ZIP_DEFLATED) as z:
        for path in (dll.name, "data/locale/en-US.ini", "data/locale/zh-CN.ini"):
            z.write(dll.parent / path, f"{NAME}/{path}")
        z.write(src / "LICENSE", f"{NAME}/LICENSE.txt")
        z.write(src / "NOTICE.txt", f"{NAME}/NOTICE.txt")
        z.write(src / "SOURCES.txt", f"{NAME}/SOURCES.txt")
        z.write(src / "_refs/libvpl/LICENSE", f"{NAME}/libvpl-LICENSE.txt")
        z.write(src / "_refs/libvpl/third-party-programs.txt", f"{NAME}/third-party-programs.txt")
    (out / "SHA256SUMS").write_text("".join(f"{sha(p)}  {p.name}\n" for p in (binary, source)),
                                    encoding="ascii")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: python tools/package.py PATH_TO_OBS_DLL")
    obs = Path(sys.argv[1]).resolve(strict=True)
    manifest = ROOT / "SOURCES.txt"
    if manifest.exists() and not (ROOT / ".git").exists():
        build(ROOT, obs, read_revision(manifest))
    else:
        package(obs)
