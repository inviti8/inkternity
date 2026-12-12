# /// script
# requires-python = ">=3.10,<3.13"
# dependencies = ["mediapipe>=0.10.14", "numpy<2.3", "opencv-python-headless"]
# ///
"""ARMATURE_PHOTO_POSE M0 spike (docs/design/ARMATURE_PHOTO_POSE.md).

Runs MediaPipe Pose Landmarker on images and writes, per image:
  <name>.targets.json   joint positions in Inkternity rig space, ready for
                        `inkternity --armature-retarget`
  <name>.overlay.png    the image with the detected 2D skeleton drawn on it
and, when --exe is given, runs the retarget and writes
  <name>.report.txt     how well each limb direction was matched
  <name>.pose.json      a pose preset (copy into the app's armature_poses folder,
                        or pass --install to do that)

Offline tooling only — nothing here ships in the app.

    uv run scripts/pose_landmarks_spike.py --out build/pose_spike \
        --exe build/Release/inkternity.exe photo1.jpg photo2.png
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

MODEL_URL = ("https://storage.googleapis.com/mediapipe-models/pose_landmarker/"
             "pose_landmarker_{v}/float16/latest/pose_landmarker_{v}.task")

# MediaPipe pose landmark indices.
NOSE, L_EAR, R_EAR = 0, 7, 8
L_SH, R_SH, L_EL, R_EL, L_WR, R_WR = 11, 12, 13, 14, 15, 16
L_PINKY, R_PINKY, L_INDEX, R_INDEX = 17, 18, 19, 20
L_HIP, R_HIP, L_KNEE, R_KNEE, L_ANK, R_ANK = 23, 24, 25, 26, 27, 28
L_HEEL, R_HEEL, L_TOE, R_TOE = 29, 30, 31, 32

# Rig target name -> landmark index (the point AT that rig joint).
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
# Rig target name -> landmarks to average (knuckle line stands in for the hand tip).
AVERAGED = {
    "leftHandTip": (L_PINKY, L_INDEX),
    "rightHandTip": (R_PINKY, R_INDEX),
}

SKELETON = [(L_SH, R_SH), (L_SH, L_EL), (L_EL, L_WR), (R_SH, R_EL), (R_EL, R_WR),
            (L_SH, L_HIP), (R_SH, R_HIP), (L_HIP, R_HIP), (L_HIP, L_KNEE), (L_KNEE, L_ANK),
            (R_HIP, R_KNEE), (R_KNEE, R_ANK), (L_ANK, L_TOE), (R_ANK, R_TOE),
            (L_ANK, L_HEEL), (R_ANK, R_HEEL), (L_EAR, NOSE), (R_EAR, NOSE)]


def to_rig(lm) -> list[float]:
    """MediaPipe world space -> Inkternity rig space.

    MediaPipe: x toward image right, y DOWN, z away from the camera (smaller =
    closer), metres, origin at the hip midpoint. Rig: +Y up, the figure's forward
    = +X, the figure's left = -Z. For a subject facing the camera: forward is
    toward the camera (-z), and their left side is at image right (+x). The map
    (x, y, z) -> (-z, -y, -x) is a pure rotation, so nothing is mirrored.
    """
    return [-lm.z, -lm.y, -lm.x]


def fetch_model(variant: str, cache: Path) -> Path:
    path = cache / f"pose_landmarker_{variant}.task"
    if not path.exists():
        cache.mkdir(parents=True, exist_ok=True)
        url = MODEL_URL.format(v=variant)
        print(f"downloading model: {url}")
        urllib.request.urlretrieve(url, path)  # noqa: S310 (fixed https URL)
    return path


def build_targets(world) -> dict:
    joints = []
    for name, idx in SINGLE.items():
        lm = world[idx]
        joints.append({"bone": name, "pos": to_rig(lm), "confidence": float(lm.visibility)})
    for name, (a, b) in AVERAGED.items():
        pa, pb = to_rig(world[a]), to_rig(world[b])
        joints.append({"bone": name, "pos": [(pa[i] + pb[i]) / 2 for i in range(3)],
                       "confidence": float(min(world[a].visibility, world[b].visibility))})
    return {"joints": joints}


def draw_overlay(image_bgr, norm, out_path: Path) -> None:
    import cv2
    h, w = image_bgr.shape[:2]
    img = image_bgr.copy()
    thick = max(2, round(min(h, w) / 300))

    def pt(i):
        return int(norm[i].x * w), int(norm[i].y * h)

    for a, b in SKELETON:
        vis = min(norm[a].visibility, norm[b].visibility)
        # Subject's left = orange, right = cyan, dim when low-confidence.
        left = a in (L_SH, L_EL, L_WR, L_HIP, L_KNEE, L_ANK, L_EAR) and b != R_SH and b != R_HIP
        color = (0, 160, 255) if left else (255, 200, 0)
        if vis < 0.5:
            color = (120, 120, 120)
        cv2.line(img, pt(a), pt(b), color, thick, cv2.LINE_AA)
    for i in (NOSE, L_EAR, R_EAR, L_SH, R_SH, L_EL, R_EL, L_WR, R_WR, L_HIP, R_HIP,
              L_KNEE, R_KNEE, L_ANK, R_ANK):
        cv2.circle(img, pt(i), thick + 2, (255, 255, 255), -1, cv2.LINE_AA)
    cv2.imwrite(str(out_path), img)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("images", nargs="+", type=Path)
    ap.add_argument("--out", type=Path, default=Path("build/pose_spike"))
    ap.add_argument("--variant", choices=["lite", "full", "heavy"], default="full")
    ap.add_argument("--min-detect", type=float, default=0.5,
                    help="detector confidence floor; lower it for drawings (default 0.5)")
    ap.add_argument("--exe", type=Path, help="inkternity executable, to run --armature-retarget")
    ap.add_argument("--glb", type=Path, default=Path("assets/data/models/inkternity_default_armature.glb"))
    ap.add_argument("--install", action="store_true",
                    help="copy resulting pose presets into %%APPDATA%%/HEAVYMETA/Inkternity/armature_poses")
    args = ap.parse_args()

    import cv2
    import mediapipe as mp
    from mediapipe.tasks import python as mp_python
    from mediapipe.tasks.python import vision

    args.out.mkdir(parents=True, exist_ok=True)
    model = fetch_model(args.variant, args.out / "_models")
    landmarker = vision.PoseLandmarker.create_from_options(vision.PoseLandmarkerOptions(
        base_options=mp_python.BaseOptions(model_asset_path=str(model)),
        running_mode=vision.RunningMode.IMAGE, num_poses=1,
        min_pose_detection_confidence=args.min_detect,
        min_pose_presence_confidence=args.min_detect))

    summary = []
    for path in args.images:
        stem = path.stem
        bgr = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
        if bgr is None:
            print(f"{path}: cannot read")
            summary.append((stem, "unreadable"))
            continue
        if bgr.ndim == 3 and bgr.shape[2] == 4:      # flatten transparency onto white
            alpha = bgr[:, :, 3:4].astype("float32") / 255.0
            bgr = (bgr[:, :, :3].astype("float32") * alpha + 255.0 * (1.0 - alpha)).astype("uint8")
        elif bgr.ndim == 2:
            bgr = cv2.cvtColor(bgr, cv2.COLOR_GRAY2BGR)
        rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
        result = landmarker.detect(mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb))
        if not result.pose_world_landmarks:
            print(f"{path.name}: no figure found")
            summary.append((stem, "no figure"))
            continue
        world, norm = result.pose_world_landmarks[0], result.pose_landmarks[0]
        targets = build_targets(world)
        tpath = args.out / f"{stem}.targets.json"
        tpath.write_text(json.dumps(targets, indent=1))
        draw_overlay(bgr, norm, args.out / f"{stem}.overlay.png")
        vis = [j["confidence"] for j in targets["joints"]]
        note = f"mean visibility {sum(vis) / len(vis):.2f}"

        if args.exe:
            report = args.out / f"{stem}.report.txt"
            pose = args.out / f"{stem}.pose.json"
            rc = subprocess.run([str(args.exe), "--armature-retarget", str(args.glb.resolve()),
                                 str(tpath.resolve()), str(report.resolve()), str(pose.resolve())],
                                check=False).returncode
            if rc == 0 and report.exists():
                lines = report.read_text().splitlines()
                keep = [ln for ln in lines if ln.startswith(("groups posed", "worst"))]
                note += " | " + " | ".join(keep)
                if args.install and pose.exists():
                    dest = Path(os.environ.get("APPDATA", "")) / "HEAVYMETA" / "Inkternity" / "armature_poses"
                    if dest.is_dir():
                        named = json.loads(pose.read_text())
                        named["name"] = f"photo - {stem}"
                        (dest / f"photo - {stem}.json").write_text(json.dumps(named, indent=1))
                        ov = cv2.imread(str(args.out / f"{stem}.overlay.png"))
                        k = 128.0 / max(ov.shape[:2])
                        cv2.imwrite(str(dest / f"photo - {stem}.thumb.png"),
                                    cv2.resize(ov, None, fx=k, fy=k, interpolation=cv2.INTER_AREA))
                        note += " | installed"
            else:
                note += f" | retarget failed (rc={rc})"
        print(f"{path.name}: {note}")
        summary.append((stem, note))

    (args.out / "summary.txt").write_text("\n".join(f"{s}: {n}" for s, n in summary) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
