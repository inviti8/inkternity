"""Inkternity pose helper (docs/design/ARMATURE_PHOTO_POSE.md).

Finds one human figure in an image and writes its joints as a targets file for
the armature retarget (Armature::IK::solve_from_positions). Inkternity downloads
this as a frozen executable on first use and runs it as a subprocess; it is not
linked into the app.

    pose_helper --image photo.jpg --out targets.json [--crop x,y,w,h]
    pose_helper --version

Exit code: 0 = figure found and file written, 2 = no figure (file still written,
"found": false), 1 = error (message on stderr).

Output:
    {"version": 1, "helper": "1.0.0", "found": true,
     "joints": [{"bone": "leftHand", "pos": [x, y, z], "confidence": 0.98}, ...]}
Positions are in rig space: +Y up, the figure's forward = +X, its left = -Z.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

HELPER_VERSION = "1.0.0"
MODEL_FILE = "pose_landmarker_full.task"

# MediaPipe pose landmark indices.
NOSE, L_EAR, R_EAR = 0, 7, 8
L_SH, R_SH, L_EL, R_EL, L_WR, R_WR = 11, 12, 13, 14, 15, 16
L_PINKY, R_PINKY, L_INDEX, R_INDEX = 17, 18, 19, 20
L_HIP, R_HIP, L_KNEE, R_KNEE, L_ANK, R_ANK = 23, 24, 25, 26, 27, 28
L_HEEL, R_HEEL, L_TOE, R_TOE = 29, 30, 31, 32

# Target name -> landmark at that rig joint.
SINGLE = {
    "leftUpperArm": L_SH, "rightUpperArm": R_SH,
    "leftLowerArm": L_EL, "rightLowerArm": R_EL,
    "leftHand": L_WR, "rightHand": R_WR,
    "leftUpperLeg": L_HIP, "rightUpperLeg": R_HIP,
    "leftLowerLeg": L_KNEE, "rightLowerLeg": R_KNEE,
    "leftFoot": L_ANK, "rightFoot": R_ANK,
    "leftEar": L_EAR, "rightEar": R_EAR, "nose": NOSE,
    "leftHeel": L_HEEL, "rightHeel": R_HEEL,
    "leftFootTip": L_TOE, "rightFootTip": R_TOE,
}
# Target name -> landmarks to average (the knuckle line stands in for the hand tip).
AVERAGED = {"leftHandTip": (L_PINKY, L_INDEX), "rightHandTip": (R_PINKY, R_INDEX)}


def to_rig(lm) -> list[float]:
    """MediaPipe world space (x image-right, y down, z away from camera) -> rig
    space. A pure rotation, so left stays left: (x, y, z) -> (-z, -y, -x)."""
    return [-lm.z, -lm.y, -lm.x]


def build_targets(world) -> list[dict]:
    joints = []
    for name, idx in SINGLE.items():
        lm = world[idx]
        joints.append({"bone": name, "pos": to_rig(lm), "confidence": float(lm.visibility)})
    for name, (a, b) in AVERAGED.items():
        pa, pb = to_rig(world[a]), to_rig(world[b])
        joints.append({"bone": name, "pos": [(pa[i] + pb[i]) / 2 for i in range(3)],
                       "confidence": float(min(world[a].visibility, world[b].visibility))})
    return joints


def stub_unused_modules() -> None:
    """MediaPipe imports plotting/audio packages at import time that finding a
    pose never touches. The frozen build leaves them out (they are most of the
    size), so give Python empty stand-ins when they are absent."""
    import importlib.util
    import types

    class _Stub(types.ModuleType):
        def __getattr__(self, name):
            if name.startswith("__"):
                raise AttributeError(name)
            return _Stub(f"{self.__name__}.{name}")

        def __call__(self, *a, **k):
            return self

    for name in ("matplotlib", "matplotlib.pyplot", "mpl_toolkits", "mpl_toolkits.mplot3d",
                 "sounddevice", "sentencepiece", "jax", "jaxlib"):
        root = name.split(".")[0]
        if root in sys.modules and not isinstance(sys.modules[root], _Stub):
            continue
        try:
            if name not in sys.modules and importlib.util.find_spec(root) is not None:
                continue
        except (ImportError, ValueError):
            pass
        mod = _Stub(name)
        mod.__path__ = []  # looks like a package, so submodule imports resolve
        sys.modules[name] = mod


def resource_dir() -> Path:
    # PyInstaller unpacks data next to the executable (one-folder) under _MEIPASS.
    return Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parent))


def load_rgb(path: Path, crop: tuple[int, int, int, int] | None):
    import cv2
    import numpy as np
    # np.fromfile + imdecode: cv2.imread cannot open non-ASCII paths on Windows.
    data = np.fromfile(str(path), dtype=np.uint8)
    img = cv2.imdecode(data, cv2.IMREAD_UNCHANGED)
    if img is None:
        raise ValueError(f"cannot read image: {path}")
    if img.dtype != np.uint8:
        img = (img / 257).astype(np.uint8) if img.dtype == np.uint16 else img.astype(np.uint8)
    if img.ndim == 2:
        img = cv2.cvtColor(img, cv2.COLOR_GRAY2BGR)
    elif img.shape[2] == 4:  # flatten transparency onto white
        alpha = img[:, :, 3:4].astype(np.float32) / 255.0
        img = (img[:, :, :3].astype(np.float32) * alpha + 255.0 * (1.0 - alpha)).astype(np.uint8)
    if crop:
        x, y, w, h = crop
        H, W = img.shape[:2]
        x, y = max(0, min(x, W - 1)), max(0, min(y, H - 1))
        img = img[y:min(H, y + h), x:min(W, x + w)]
        if img.size == 0:
            raise ValueError("crop is empty")
    return np.ascontiguousarray(cv2.cvtColor(img, cv2.COLOR_BGR2RGB))


def main() -> int:
    ap = argparse.ArgumentParser(prog="pose_helper")
    ap.add_argument("--version", action="store_true")
    ap.add_argument("--image", type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--crop", help="x,y,w,h in pixels: look only inside this rectangle")
    ap.add_argument("--model", type=Path, help="override the bundled model file")
    args = ap.parse_args()

    if args.version:
        print(HELPER_VERSION)
        return 0
    if not args.image or not args.out:
        ap.error("--image and --out are required")
    crop = None
    if args.crop:
        parts = [int(float(v)) for v in args.crop.split(",")]
        if len(parts) != 4 or parts[2] <= 0 or parts[3] <= 0:
            ap.error("--crop must be x,y,w,h")
        crop = (parts[0], parts[1], parts[2], parts[3])

    try:
        rgb = load_rgb(args.image, crop)
        stub_unused_modules()
        import mediapipe as mp
        from mediapipe.tasks import python as mp_python
        from mediapipe.tasks.python import vision

        model = args.model or (resource_dir() / MODEL_FILE)
        # Buffer, not path: the task loader also fails on non-ASCII Windows paths.
        landmarker = vision.PoseLandmarker.create_from_options(vision.PoseLandmarkerOptions(
            base_options=mp_python.BaseOptions(model_asset_buffer=model.read_bytes()),
            running_mode=vision.RunningMode.IMAGE, num_poses=1))
        result = landmarker.detect(mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb))
        found = bool(result.pose_world_landmarks)
        doc = {"version": 1, "helper": HELPER_VERSION, "found": found,
               "joints": build_targets(result.pose_world_landmarks[0]) if found else []}
        args.out.write_text(json.dumps(doc), encoding="utf-8")
        return 0 if found else 2
    except Exception as e:  # noqa: BLE001 - one line for the app to show/log
        print(f"pose_helper: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
