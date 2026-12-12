# ARMATURE_PHOTO_POSE.md — pose the armature from a photo, on-device

**Status:** SHIPPED in the editor (2026-12-12) as **Pose from Image**, via a downloaded helper
executable rather than the in-process inference this document originally proposed. **Read
"M0 first run" under §10 first — it is the as-built record;** §4–§8 describe the superseded
in-process plan and are kept for history. Licence gate (§9) closed: Google's model card states
"LICENSED UNDER Apache License, Version 2.0" for the pose model (read 2026-12-12); notices ship
in the helper archive (`THIRD_PARTY_NOTICES.txt` + `licenses/`) and in the app at
`assets/data/third_party_licenses/MediaPipe`. Helper release: `pose-helper-v1.0.1`.
**Owner:** Inkternity client.
**Related:** [ARMATURE_IK.md](ARMATURE_IK.md) (**hard dependency: M4, `solve_from_positions`**),
[ARMATURE-SCHEMA.md](ARMATURE-SCHEMA.md), [ARMATURE_LEARNED_IK.md](ARMATURE_LEARNED_IK.md).

---

## 1. Problem

Artists usually start from reference: a photo of a pose they want. Today they must rebuild
that pose on the mannequin by hand. We want **"Pose from image"**: pick a photo, and the
armature takes that pose as a starting point the artist then adjusts.

Requirements set by zynx (2026-12-11): **no third-party API**; run **locally** if at all
possible; a self-hosted service only as a second choice.

## 2. Research summary (2026-12-11)

Most published work is unusable in a commercial app: it is built on the SMPL / SMPL-X body
model and the AMASS dataset, which are licensed for non-commercial research only. After that
filter:

| Candidate | Local? | Licence (as found) | Outcome |
|---|---|---|---|
| **MediaPipe Pose Landmarker (BlazePose GHUM)** | Yes — CPU, models roughly 3–26 MB | Apache 2.0 per model cards; coverage of the `.task` bundle unconfirmed | **Chosen** |
| SAM 3D Body (Meta) | No — 2.1 GB checkpoint + 696 MB rig, GPU | "SAM License", reported commercial-OK by mirrors only | Held as the service upgrade (§8) |
| Sketch2Pose / Sketch2PoseNet | n/a | Depends on SMPL-X; no licence found | Rejected (best thematic fit, blocked by licence) |
| HMR-family (HMR2, WHAM, SMPLer-X, …) | GPU | SMPL / SMPL-X | Rejected |

MediaPipe is the only option that meets "local" outright: 33 body landmarks in 3D world
coordinates (metres, origin at the hip midpoint), small, CPU-fast.

## 3. Key enabler

`solve_from_positions` (ARMATURE_IK §5.5) takes named joint positions with confidences and fits
the rig by aligning bone directions, ignoring the source's proportions. This feature is
therefore only: **image → 33 landmarks → `PoseTargets`**. Nothing new is stored: the result is
ordinary joint rotations, so there is **no file-format change**, and pose presets, bake and
undo all work as they do today.

## 4. Decisions (PROPOSED — to lock)

1. **Model: MediaPipe Pose Landmarker, "Full" variant**, bundled in `assets/data/models/`.
   Fully offline, no download step, no billing.
2. **Validate offline before writing any C++ inference (M0).** A Python script produces
   landmark JSON from test photos; the app loads that JSON through the ARMATURE_IK M4 dev flag.
   This proves retarget quality and the axis mapping at near-zero cost.
3. **Runtime: ONNX Runtime in-process, time-boxed.** If integrating it into the Conan/CMake
   build across Windows/macOS/Linux balloons, pivot to a small sidecar executable auto-installed
   from GitHub Releases — the pattern already used elsewhere in Inkternity.
4. **v1 skips the person-detector stage.** The artist crops the figure with a square (the
   editor is already square-framed). The landmark network is fed that crop directly. The
   detector + ROI stage is added later only if framing proves too fussy.
5. **Body only in v1.** Fingers stay as they are. Hands are M4.
6. **Apply as a normal pose edit**: one pose-undo step, low-confidence joints left unchanged.
7. **Desktop only**, like the rest of the armature editor (desktop GL 3.3).

## 5. Design

### 5.1 Flow
1. Pose tab → **Pose from image…** → file dialog (PNG/JPEG/WebP via the existing Skia decode).
2. A square crop step: the image is shown with a draggable square; default is a centred square
   covering the short side.
3. Crop → resize to 256×256 RGB float → landmark network → 33 world landmarks + visibility.
4. Convert to `PoseTargets` (§5.2, §5.3) → push pose undo → `solve_from_positions` → redraw.
5. The source crop stays visible as a small thumbnail in the Pose tab for side-by-side checking,
   until the editor closes.

All of it runs on a worker thread; the UI shows a short "Reading pose…" state. Expected
inference time is well under a second on CPU.

### 5.2 Coordinate mapping
MediaPipe world landmarks: metres, hip-midpoint origin, axes following the image (x right,
y down, z depth toward/away from the camera). Our rig: +Y up, figure faces **+X**, lateral axis
Z. The mapping is a fixed axis permutation with sign flips that makes "facing the camera" equal
"facing +X". **The exact signs (depth direction, and which Z is left) are verified in M0**, not
assumed here. Absolute scale is discarded — retargeting uses directions only.

### 5.3 Landmark → rig mapping

| Rig target | MediaPipe landmarks |
|---|---|
| `hips` | midpoint of 23, 24 (plus the 23→24 axis for pelvis yaw/roll) |
| `left/rightUpperLeg`, `LowerLeg`, `Foot` | 23/24 hip, 25/26 knee, 27/28 ankle |
| Foot direction | 29/30 heel → 31/32 foot index |
| Spine chain | hips-mid → shoulders-mid (11, 12), distributed over `spine`/`chest`/`upperChest` |
| `left/rightUpperArm`, `LowerArm`, `Hand` | 11/12 shoulder, 13/14 elbow, 15/16 wrist |
| Hand direction (coarse) | wrist → mean of 17/18 pinky, 19/20 index; 21/22 thumb for roll |
| `neck` / `head` | shoulders-mid → ears-mid (7, 8); nose (0) for facing |

Per-landmark `visibility` becomes `Entry::confidence`. Below the threshold the bone is left
unchanged, so a half-body photo poses the visible half and keeps the rest.

### 5.4 Inference module
`src/Armature/PoseEstimator.{hpp,cpp}`: `bool estimate(const uint8_t* rgb, int w, int h,
PoseTargets& out, std::string& err)`. The runtime is hidden behind this one function so the
in-process and sidecar variants (Decision 3) are interchangeable. The model is loaded lazily
on first use and kept for the session.

The model ships as `.tflite` inside MediaPipe's `.task` bundle and must be converted to ONNX
once, offline, with the conversion script checked into `scripts/` (run via `uv`). OpenCV's model
zoo also carries an ONNX copy of the MediaPipe pose model; its provenance and licence need the
same check before use.

## 6. Scope boundaries / non-goals
- No multi-person handling; the crop selects the person.
- No camera matching (the armature camera is not set from the photo).
- No video / motion.
- No drawing-to-pose. BlazePose is trained on photos; it may work on realistic drawings and
  will be unreliable on stylised or sketchy figures. The UI says "photo".
- No network use of any kind.

## 7. Risks & limitations
- **Depth is a guess.** Single-image 3D is ambiguous; limbs pointing toward or away from the
  camera come out least reliable. This is a starting pose, not a finished one — the IK Move
  tool is the correction path.
- **Twist is under-determined.** Positions alone do not fix forearm/upper-arm roll; the coarse
  hand landmarks help at the wrist only.
- **No detector stage** means a badly framed crop degrades quietly. Mitigation: reject results
  whose mean visibility is low, with a "couldn't find a figure — tighten the crop" message.
- **Runtime integration cost** is the largest unknown (hence Decision 3's time-box).
- **Build size.** ONNX Runtime adds roughly 10–15 MB per platform plus the model.

## 8. Upgrade path (not in this phase)
If on-device quality is not good enough, **SAM 3D Body** on our own GPU service is the
quality tier: same `/tools/*` shape as mesh/reangle, same warm-time billing, and its output
(joint positions on Meta's MHR rig) feeds the same `solve_from_positions`. It needs its own
doc and a first-hand read of the SAM License.

## 9. Licence gate (blocking for M1)
- Read the Pose Landmarker **model card** and confirm Apache 2.0 covers the model weights we
  bundle, not only sample code. Add the attribution to the third-party notices.
- Confirm ONNX Runtime's licence (MIT, to be re-checked at integration) in the notices.
- Do not bundle any SMPL-derived asset.

## 10. Milestones
- **M0 — offline spike.** `scripts/` Python (via `uv`) runs MediaPipe on ~20 varied photos and
  writes landmark JSON. Load through the ARMATURE_IK M4 dev flag, fix the axis mapping, tune
  the landmark table. **Go/no-go on quality here.** *(~1–2 days, after ARMATURE_IK M4)*
- **M1 — in-app inference.** Licence gate, ONNX conversion, `PoseEstimator`, runtime in the
  build on all three desktop platforms (or the sidecar pivot). *(~3–5 days; the uncertain one)*
- **M2 — UI.** Button, file dialog, square crop, worker thread, thumbnail, failure message.
  *(~1.5–2 days)*
- **M3 — polish + docs.** Confidence threshold tuning, `MANUAL.md`, notices. *(~1 day)*
- **M4 (later) — hands.** MediaPipe Hand Landmarker (21 points per hand) → finger curls.

**Rough total M0–M3: ~7–10 days.**

### M0 first run (2026-12-12) — partial, not yet a go/no-go
`scripts/pose_landmarks_spike.py` (run with `uv run`) → targets file + 2D overlay per image →
`inkternity --armature-retarget` → report + pose preset (`--install` copies it into the pose
library).
- **Photos (2 tried, need ~20):** both detected with mean visibility ≥ 0.96; all 11 groups
  posed; the rig matched the landmark directions within 1°. The 2D overlays sit on the right
  joints. Axis map `(x, y, z) → (−z, −y, −x)` gives subject-left = −Z as required (checked on
  the numbers). **The 3D result has not been looked at on the mannequin yet** — depth
  quality, head pitch and hand/foot direction are unjudged.
- **Drawings (5 tried): fail.** No detection at default confidence, cropped or
  contrast-boosted, `full` or `heavy` model. At confidence 0.1 three "detections" came back,
  all garbage (skeleton on a boot, a torso-sized blob, a background shape). MediaPipe Pose is
  a photo model; **sketch input needs a different model or stays out of scope.**
- **Wider set (24 Wikimedia Commons photos, 2026-12-12):** 14 detected, 10 not. Of the 10
  misses, 8 were not fair tests (tattoo close-up, a deer, a manuscript, a survival suit, a
  group portrait, three with a tiny distant figure); 2 were real misses (an inverted
  handstand in a crowd, two overlapping figures in an old print). The 14 hits include side
  view, seated with crossed legs, kneeling, high kicks, a one-arm handstand, fencing lunges
  and tree pose; 2D overlays are on the right joints in all but one (two entwined dancers,
  skeleton mixed between them). zynx judged the first two 3D results in the editor: "look good".
- **Findings to carry into M1+:** (1) the figure must be reasonably large in frame — offer a
  crop; (2) with several people it picks one, unpredictably — the crop solves that too;
  (3) the joint limits are too tight for real poses: in 5 of 14 the clamp pulled a limb
  4–19° off the detected direction (high kick thigh, fencing arms, raised arms) — loosen
  them or retarget with `applyLimits=false`; (4) occluded limbs come back low-confidence and
  are correctly left unposed (7–9 groups instead of 11).
- **M0 verdict (zynx, 2026-12-12): success for photos** — "generally a usable solution" after
  viewing the 16 fitted poses in the editor. Follow-ups done the same day: joint limits
  loosened (no fit is now pulled more than 0.1° off its landmarks; was up to 19°), and
  grounding changed from "lower ankle on the floor" to "lowest body point on the floor, pelvis
  centred" — a handstand used to sink the whole figure out of view.
- **Delivery decision (zynx, 2026-12-12): ship the detector as a frozen Python executable
  that Inkternity downloads on first use and runs as a subprocess**, not in-process C++
  inference. Template: `src/C2PA/StellarCli` (PATH → cache under config → pinned GitHub
  Releases download with progress). This supersedes the in-process plan in the sections
  above; they need rewriting before M1.
- **Helper + app side built (2026-12-12), Windows-tested only:**
  - `tools/pose_helper/` — `pose_helper.py` (`--image --out [--crop x,y,w,h]`, exit 0 found /
    2 no figure / 1 error), `build.py` (PyInstaller one-folder → `.tar.gz`; drops the legacy
    MediaPipe graphs and OpenCV's video codecs; stubs matplotlib). Windows: 90 MB download,
    227 MB unpacked, < 1 s per photo, output identical to the spike.
  - `src/Armature/PoseHelper.{hpp,cpp}` — `$INKTERNITY_POSE_HELPER` → cache at
    `<config>/pose_helper/<version>/` (trusted only once `installed.ok` is written) → download
    `pose-helper-v<version>` from this repo's Releases, unpack on a worker thread with the
    system `tar`. Launches with `CreateProcessW` on Windows (no console window, no shell,
    UTF-8 paths) — not `_popen` as StellarCli does. `$INKTERNITY_POSE_HELPER_URL` overrides
    the address for testing.
  - Editor: **Pose from Image...** on the Pose tab, status line under it, one undo step,
    honours the joint-limits toggle. Native file dialog only.
  - Dev flags: `--pose-helper-detect <helper> <image> <report>`,
    `--pose-helper-install <config-dir> <report>`.
  - `.github/workflows/build-pose-helper.yml` — builds all three platforms on a
    `pose-helper-v*` tag and publishes a prerelease. **Never run.**
  - **Not done:** the release itself (the button fails with "download was not found" until
    it exists); macOS and Linux helper builds untested; no crop UI; no checksum on the
    download; nothing removes old helper versions.
- `full` model is the working default; first run pulls ~300 MB of Python packages (offline
  tooling only).

## 11. Touch points
- **New:** `src/Armature/PoseEstimator.{hpp,cpp}`, `scripts/pose_landmarks_spike.py`,
  `scripts/convert_pose_model.py`, the bundled model under `assets/data/models/`.
- **Changed:** `src/Armature/ArmatureModalScreen.{hpp,cpp}` (button, crop step, thumbnail),
  `conanfile.py` + `CMakeLists.txt` (runtime), CI packaging (ship the runtime library and
  model), `MANUAL.md`, third-party notices.

## 12. Verification
1. A clear full-body standing photo → the armature matches limb directions at a glance.
2. Arms-raised, seated and crouching photos → recognisably the same pose; note depth errors.
3. A waist-up photo → upper body posed, legs unchanged.
4. A landscape with no person → the failure message, pose untouched.
5. Ctrl+Z after applying → the previous pose returns in one step.
6. Network disabled → the feature works identically.
7. Bake, save, reload → the pose round-trips.
