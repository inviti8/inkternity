"""Freeze pose_helper into a one-folder executable and zip it.

    uv run --group build python build.py

Output: dist/pose_helper/ (the folder) and dist/inkternity-pose-helper-<ver>-<platform>-<arch>.tar.gz
"""
import platform
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
MODEL = "pose_landmarker_full.task"
MODEL_URL = ("https://storage.googleapis.com/mediapipe-models/pose_landmarker/"
             "pose_landmarker_full/float16/latest/" + MODEL)


def main() -> int:
    sys.path.insert(0, str(HERE))
    from pose_helper import HELPER_VERSION

    model = HERE / MODEL
    if not model.exists():
        print("downloading", MODEL_URL)
        urllib.request.urlretrieve(MODEL_URL, model)  # noqa: S310 (fixed https URL)

    sep = ";" if sys.platform == "win32" else ":"
    subprocess.run([
        sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "--onedir", "--console",
        "--name", "pose_helper",
        "--add-data", f"{model}{sep}.",
        "--collect-data", "mediapipe", "--collect-binaries", "mediapipe",
        # Not needed to find a pose; they are most of the bulk.
        "--exclude-module", "matplotlib", "--exclude-module", "jax", "--exclude-module", "jaxlib",
        "--exclude-module", "tkinter", "--exclude-module", "PIL", "--exclude-module", "scipy",
        "--exclude-module", "sounddevice", "--exclude-module", "sentencepiece",
        "--distpath", str(HERE / "dist"), "--workpath", str(HERE / "build"), "--specpath", str(HERE / "build"),
        str(HERE / "pose_helper.py"),
    ], check=True)

    # Trim what the pose task never loads: the legacy "solutions" graphs/models
    # and OpenCV's video codecs.
    internal = HERE / "dist" / "pose_helper" / "_internal"
    shutil.rmtree(internal / "mediapipe" / "modules", ignore_errors=True)
    for f in (internal / "cv2").glob("opencv_videoio_ffmpeg*"):
        f.unlink()

    plat = {"win32": "windows", "darwin": "macos"}.get(sys.platform, "linux")
    arch = {"amd64": "x64", "x86_64": "x64", "arm64": "arm64", "aarch64": "arm64"}.get(
        platform.machine().lower(), platform.machine().lower())
    name = f"inkternity-pose-helper-{HELPER_VERSION}-{plat}-{arch}"
    archive = shutil.make_archive(str(HERE / "dist" / name), "gztar", HERE / "dist", "pose_helper")
    print("wrote", archive, f"({Path(archive).stat().st_size / 1e6:.0f} MB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
