# ARMATURE_LEARNED_IK.md — "Auto-pose": a small in-house network that completes poses

**Status:** PROPOSED (2026-12-11). Not started. This is an R&D project with explicit kill
criteria (§9), not an integration. Decisions in §4 are proposals to lock.
**Owner:** Inkternity client.
**Related:** [ARMATURE_IK.md](ARMATURE_IK.md) (**hard dependency: M4, `solve_from_positions`**;
also the Move tool and pose undo), [ARMATURE_PHOTO_POSE.md](ARMATURE_PHOTO_POSE.md),
[ARMATURE-SCHEMA.md](ARMATURE-SCHEMA.md).

---

## 1. Problem

Classic IK (ARMATURE_IK) solves one limb: move the hand, the elbow follows. It does nothing for
the rest of the body. Pull a hand far forward and a real person leans, twists the torso, shifts
weight and counterbalances with the other arm; the mannequin just straightens one arm.

We want the artist to **place a few points and have the whole body take a plausible pose**,
then keep refining by placing more points.

## 2. Prior art and why we build our own

| Work | What it shows | Why we cannot ship it |
|---|---|---|
| Cascadeur AutoPosing | Product-proven: small fully-connected networks predict all 43 body points from 6 dragged ones, cascaded 6 → 15 → 20 → 28 → 43; a single big network was "too creative" | Proprietary |
| ProtoRes (Unity Labs) | One network completes a pose from *any* sparse subset of position/rotation constraints | Licence unconfirmed; trained on restricted data |
| SMPL-IK | Same idea on the SMPL body model | Reported non-commercial; SMPL + AMASS |
| VPoser, DPoser, Pose-NDF, NRDF | Learned pose priors | SMPL / AMASS, non-commercial |

The pattern is consistent: the *method* is simple and small, the *weights and data* are
encumbered. So we train our own, on data we are allowed to use.

## 3. Key enabler

**Predict joint positions, not rotations.** A network that outputs the 3D positions of the
core joints can be applied to our rig through `solve_from_positions` (ARMATURE_IK §5.5), which
already handles proportions, twist defaults and joint limits. That removes the hard parts of
learned IK for us: no dependence on our rig's bone-roll conventions, no rotation
representation issues, and the training data's skeleton does not need to match ours.

The network is small enough that inference is a handful of matrix multiplies in Eigen —
**no ML runtime dependency**, so this doc does not depend on the runtime choice in
ARMATURE_PHOTO_POSE.

## 4. Decisions (PROPOSED — to lock)

1. **One masked MLP**, not a cascade. Input is every core joint's position plus a mask saying
   which are specified; training randomly masks subsets so any combination of placed points
   works. (Cascade à la Cascadeur is the fallback if this is mushy — §8.)
2. **Positions in, positions out**, applied via `solve_from_positions`.
3. **Body core only** (~22 joints: pelvis, spine chain, neck, head, shoulders, elbows, wrists,
   hips, knees, ankles, toe bases). Fingers, face and toes are never predicted.
4. **Inference hand-rolled in Eigen**; weights are a flat binary in `assets/data/models/`.
5. **Training is offline tooling** in `scripts/` (PyTorch via `uv`), never shipped. The repo
   holds the scripts and the final weights, not the datasets.
6. **Only data whose terms we have read first-hand and that permit commercial use.**
7. **Opt-in.** An "Auto-pose" toggle in Move mode, off by default. With it off, behaviour is
   exactly ARMATURE_IK.

## 5. Design

### 5.1 Representation
All positions are expressed in a canonical frame so the network never has to learn global
placement:
- origin at the pelvis, yaw removed so the pelvis faces +X (pitch and roll kept — leaning is
  part of the pose),
- divided by a body-scale constant (e.g. pelvis → head rest length) so proportions cancel.

Input: `N × 3` positions (zeros where unspecified) + `N` mask bits + the **current pose's**
`N × 3` positions as context. Output: `N × 3` positions.

Feeding the current pose is what keeps the result anchored to what the artist already built,
instead of snapping to an average pose whenever one point moves.

### 5.2 Network
A plain residual MLP, roughly 4–6 layers of 256–512 units (about 0.5–1.5 M parameters,
1–6 MB as float32). Exact size is an M2 outcome. Forward pass cost is negligible — it can run
on every mouse-move.

### 5.3 Data pipeline (`scripts/autopose/`)
1. Source clips (BVH) → FK → world joint positions → map each source skeleton to the ~22
   canonical joints.
2. Canonicalise (§5.1); drop near-duplicate frames (motion clips are highly redundant).
3. Augment: left/right mirroring; small random yaw is unnecessary since yaw is removed.
4. Train/validation split **by clip**, never by frame, to avoid leakage.

### 5.4 Training
- Each sample: a full pose is the target; a random subset of joints (biased toward the
  end-effector set: hands, feet, pelvis, head) is revealed as the input; the "current pose"
  context is a perturbed or temporally-nearby pose from the same clip.
- Loss: position error on all joints + a heavier term on the revealed joints (they must be
  honoured) + a bone-length consistency term.
- Specified points are additionally hard-substituted into the output before retargeting.

### 5.5 Runtime (`src/Armature/ArmatureAutoPose.{hpp,cpp}`)
`bool load(path)`, `void complete(const Pose22& current, const Pose22& specified, const Mask&,
Pose22& out)`. On each drag event in Move mode with Auto-pose on:
1. Read the current canonical positions from `joint_world_pos`.
2. Mark the dragged joint and all **pinned** joints as specified.
3. Run the network, convert the output to `PoseTargets`, call `solve_from_positions`.

### 5.6 UX
- Move mode gains an **Auto-pose** checkbox.
- A joint the artist has dragged becomes **pinned** (drawn in a distinct colour) and is held
  as a constraint on later drags. Click a pinned joint to unpin; **Clear pins** resets.
- Unpinned joints follow the network; pinned ones never move on their own.
- Pose undo (ARMATURE_IK §5.8) records one step per drag, pins included.

## 6. Data sources (licence gate — blocking for M1)

| Source | Status as of the 2026-12-11 research |
|---|---|
| CMU Graphics Lab Motion Capture Database | Listed as "free for all uses"; commercial use confirmed only through secondary sources. **Read CMU's own terms page.** Note that some third-party *conversions* carry their own non-commercial licences — use the original data and our own conversion |
| 100STYLE | Believed CC BY 4.0; **unverified** |
| Poses authored in Inkternity itself | Ours; small but exactly on-distribution (artist poses, not locomotion) |
| AMASS, anything SMPL-fitted, LAFAN1 | **Excluded** (non-commercial) |
| Mixamo and other asset-store animation | **Excluded** unless the terms explicitly allow ML training |

## 7. Scope boundaries / non-goals
- No text-to-pose (that would be a service-side model; see the research notes in
  ARMATURE_PHOTO_POSE §2 and NVIDIA Kimodo as the candidate to evaluate later).
- No motion or animation.
- No fingers, face, or prop/ground contact reasoning.
- No on-device training or personalisation.

## 8. Risks
- **Regression to the mean.** A deterministic network averages over valid answers and can
  produce bland, slightly limp poses. Mitigations in order: the current-pose context (§5.1),
  heavier end-effector masking, the Cascadeur-style cascade, and only then a small generative
  head.
- **Data bias.** Public mocap is dominated by walking and everyday motion; artists want
  dynamic, expressive, seated and foreshortened poses. Deduplication helps; our own authored
  poses help more per sample.
- **Licence findings in §6 may shrink the dataset** below what trains well.
- **Related patent filings exist** in this area (e.g. EP4492283, pose-aware neural IK). Our
  design follows the published academic pattern, but this should get a proper look before
  release.
- **Effort is uncertain** in a way the other two docs are not.

## 9. Kill criteria
Stop after M2 if, on a fixed set of ~30 artist-style test interactions, the completed poses are
not clearly preferred over ARMATURE_IK + pose presets in a side-by-side gallery. The work up to
that point costs days, not weeks, and none of it touches the shipped app.

## 10. Milestones
- **M0 — data audit.** Read the §6 terms first-hand, download, count usable distinct poses,
  write the result into this doc. **Go/no-go.** *(~1 day)*
- **M1 — data pipeline.** BVH → canonical positions, dedupe, split. *(~3–4 days)*
- **M2 — train + offline evaluation.** Train, export weights, render a gallery by feeding
  predictions through the ARMATURE_IK M4 dev flag. **Kill-criteria checkpoint.** *(~4–6 days)*
- **M3 — in-app.** `ArmatureAutoPose`, Auto-pose toggle, pins. *(~3–4 days)*
- **M4 — tuning.** Masking strategy, add authored poses, retrain; docs. *(~3–5 days)*

**Rough total: ~2–4 weeks**, with the first decision point after ~1 day and the second after
~2 weeks.

## 11. Touch points
- **New:** `src/Armature/ArmatureAutoPose.{hpp,cpp}`, `scripts/autopose/` (prep, train, export,
  gallery), `assets/data/models/autopose.bin`.
- **Changed:** `src/Armature/ArmatureModalScreen.{hpp,cpp}` (toggle, pins),
  `CMakeLists.txt`, `MANUAL.md`, third-party notices (dataset attribution).
- **Unchanged:** save format, presets, bake — the output is ordinary joint rotations.

## 12. Verification
1. Auto-pose on, T-pose: drag one hand forward and down — the torso leans and turns, the other
   arm and the legs adjust believably; the dragged hand is exactly under the cursor.
2. Pin both feet, drag the pelvis down — a crouch, feet planted. *(Needs ARMATURE_IK M5 if the
   pelvis must translate; until then the crouch is expressed through leg and spine rotation.)*
3. Pin a hand on the hip, then drag the head — the pinned hand does not drift.
4. Auto-pose off — behaviour is identical to ARMATURE_IK alone.
5. Every drag is one undo step; Bake, save and reload round-trip the pose.
6. Mouse-move stays smooth (network + retarget well inside a frame).
