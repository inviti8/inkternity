# ARMATURE_IK.md — IK, joint limits, mirror and pose undo for the armature poser

**Status:** IN PROGRESS (2026-12-12). **M1 done** (solver + `--armature-ik-selftest`).
**M2 done** — Move tool tested in-app by zynx (2026-12-12): "work well". **M3 + M5 built**
(pose undo, mirror, joint limits, hips drag with planted feet — pulled forward at zynx's
request), tested in-app by zynx: "works". **M4 done** — `solve_from_positions` + the
`--armature-retarget` dev command; self-test round trips pass. See §11 for what changed from
the plan. Save format bumped to INFPNT000037 / 0.36.0 for the hips offset. **All milestones
complete; the two AI docs are unblocked.**
**Owner:** Inkternity client.
**Related:** [PHASE9.md](PHASE9.md) (the poser), [ARMATURE-SCHEMA.md](ARMATURE-SCHEMA.md) (rig
ground truth), [PHASE9.5.md](PHASE9.5.md) (pose presets).
**Unblocks:** [ARMATURE_PHOTO_POSE.md](ARMATURE_PHOTO_POSE.md) and
[ARMATURE_LEARNED_IK.md](ARMATURE_LEARNED_IK.md) — both produce joint *positions* and depend
on the position-retarget API defined in §5.5 (milestone M4).

---

## 1. Problem

Posing the armature is slow. Every pose is built one joint at a time by rotating it about one
local axis at a time. Putting a hand on a hip means rotating the shoulder, upper arm, forearm
and hand in turn and iterating. There is no way to say "the hand goes *here*".

This doc is step 1 of the AI-posing roadmap (research session 2026-12-11) and also its
fallback: it is worth shipping on its own, and every AI path needs it, because models output
joint positions that must be solved onto our rig.

## 2. Current behavior (as of this doc)

- **FK only.** `ArmatureModel` stores one local quaternion per joint (`mJointPose`, relative to
  bind) and composes `rest * pose` in `node_local_matrix` (`src/Armature/ArmatureModel.cpp:580`).
  The only mutators are `rotate_joint`, `set_joint_pose` and `reset_pose`.
- **One gizmo.** Click a joint dot to select it, then drag one of three axis dots to rotate about
  that local axis (`ArmatureModalScreen::input_mouse_motion_callback`,
  `src/Armature/ArmatureModalScreen.cpp:488`).
- **No joint limits.** An elbow can bend backwards.
- **No mirroring.** Symmetric poses are built twice.
- **No pose undo inside the editor.** The only undo entry is the whole-component swap pushed on
  Bake (`EditArmatureUndoAction`). A bad drag is fixed by hand or by Reset Pose.
- **No translation in the pose.** Joints only rotate, so the pelvis cannot be moved relative to
  the feet (crouch, lean) except by rotating the legs to compensate.

## 3. Key enabler

Everything needed is already CPU-side and GL-free:

- `joint_world_matrix(j)` / `joint_world_pos(j)` give the current render-space transform of any
  joint, already including the height scale.
- A pose is just `{bone name → local quaternion}` in `ArmatureCanvasComponent::Data::pose` and in
  pose presets. An IK solver only has to *produce quaternions*, so save/load, presets, bake and
  net-sync are untouched. **No file-format change through M4.**
- Converting a desired world rotation to a local pose is one line, because `world(j) =
  world(parent) · T · (rest · pose)`:
  `pose = rest⁻¹ · R_parentWorld⁻¹ · R_desiredWorld`. Render space vs. glTF world differ only by
  the constant `mMeshWorldInv` on the left, which cancels.

## 4. Decisions (PROPOSED — to lock)

1. **Analytic two-bone IK for limbs, not a general solver.** Arms and legs are two-bone chains;
   the closed-form (law of cosines + pole vector) solution is exact, stable and jitter-free.
   No FABRIK/CCD/Jacobian in v1.
2. **New GL-free module `src/Armature/ArmatureIK.{hpp,cpp}`.** `ArmatureModel` only gains small
   accessors (§5.1). Keeps the solver testable headless.
3. **Two pose tools in the Pose tab: Rotate (today's gizmo) and Move (IK).** Rotate stays the
   default so nothing regresses.
4. **Limits are data, not code**, shipped beside the rig as a JSON sidecar — same principle as
   the slider-definition resource in ARMATURE-SCHEMA §2. Limits are on by default with a toggle.
5. **Pose undo is an in-editor snapshot stack**, independent of `WorldUndoManager`. Bake still
   pushes the single component-swap entry.
6. **Bundled rig first.** Chains resolve by canonical bone name, so clean re-exports work too;
   arbitrary user rigs are not a goal.
7. ~~Pelvis translation is deferred to M5.~~ **Built with M3 (2026-12-12)** at zynx's request
   after testing M2: dragging the hips in the Move tool moves the pelvis while the feet stay
   planted. It is the one part that needed a save-format bump (0.36.0).

## 5. Design

### 5.1 `ArmatureModel` additions
- `Eigen::Quaternionf joint_rest_rotation(int j) const` and `int joint_parent(int j) const`
  (parent *joint*, skipping non-joint nodes).
- `void set_joint_world_rotation(int j, const Eigen::Quaternionf& worldRot)` — applies the §3
  conversion.
- `begin_pose_batch()` / `end_pose_batch()` so a solve that writes many joints calls
  `recompute_skin()` once, not once per joint.
- `std::vector<float> pose_snapshot() const` / `void restore_pose(const std::vector<float>&)` for
  undo (a copy of `mJointPose`).

### 5.2 Chain table
A static table of canonical chains, resolved at load with the same trim + lowercase
normalisation the loader already uses for `is_stature_joint`:

| Chain | Root → mid → end | Mid hinge |
|---|---|---|
| Left/right arm | `*UpperArm` → `*LowerArm` → `*Hand` | elbow |
| Left/right leg | `*UpperLeg` → `*LowerLeg` → `*Foot` | knee |

A chain that fails to resolve is simply not offered in Move mode.

### 5.3 Two-bone solve
Inputs: root position, target position, pole direction, the two bone lengths (measured from
current joint world positions, so the height slider is honoured). Clamp the target distance to
`[|a−b|+ε, a+b−ε]`, get the mid angle from the law of cosines, place the mid joint in the plane
defined by the pole, then set world rotations for root and mid via `set_joint_world_rotation`.
The end joint (hand/foot) keeps its **world** orientation during the drag, so a planted foot
stays flat and a hand does not spin as the arm moves.

Pole default: the mid joint's current position projected off the root→target line, so dragging
never flips the elbow or knee. Dragging the mid joint itself in Move mode swivels the pole.

### 5.4 Move tool UX
- Pose tab gets a Rotate / Move radio (like the Camera tab's drag-tool selector).
- In Move mode, pressing a hand or foot dot starts an IK drag. The target moves in the
  camera-facing plane through the joint's current depth (unproject the cursor at the joint's
  NDC depth). Solve on every motion event.
- Pressing an elbow or knee dot swivels that chain's pole. Any other joint falls back to select
  only — Rotate is still how the spine, head and fingers are posed in v1.
- End-effector dots are drawn larger in Move mode so the draggable set is obvious.

### 5.5 Position-retarget API (the contract for the AI docs)
```cpp
struct PoseTargets {                 // rig space: metres, +Y up, figure faces +X
    struct Entry { std::string bone; Eigen::Vector3f pos; float confidence; };
    std::vector<Entry> joints;
};
struct RetargetOptions { float minConfidence = 0.5f; bool applyLimits = true; };
void solve_from_positions(ArmatureModel&, const PoseTargets&, const RetargetOptions&);
```
This is direction-alignment retargeting, so the source skeleton's proportions do not matter:
1. **Pelvis** orientation from the hip-to-hip axis and the hips→shoulders axis.
2. **Spine** — the hips-mid → shoulders-mid bend and twist is distributed across
   `spine`/`chest`/`upperChest`.
3. **Each limb bone** is swung so its bone axis points along (child target − own target).
   Twist is left at the current value unless a secondary cue exists (e.g. hand landmarks).
4. **Head** from head/neck targets when present.
5. Any bone whose targets are missing or below `minConfidence` is **left unchanged**.
6. Limits are applied last if enabled. The whole solve is one batch and one undo step.

### 5.6 Joint limits
Sidecar `assets/data/models/inkternity_default_armature.limits.json`, keyed by canonical bone
name. Two limit kinds: **hinge** (axis + min/max angle; elbows, knees, finger joints) and
**cone + twist** (swing cone half-angle + twist range; shoulders, hips, spine, neck, wrists,
ankles). Enforced by swing-twist decomposing the local pose and clamping — after a Rotate drag
step, inside the two-bone solve (mid angle), and at the end of `solve_from_positions`. A loaded
pose that already violates limits is not altered until the joint is next edited.

### 5.7 Mirror
The figure faces +X with +Y up, so the lateral axis is Z and the mirror plane is Z = 0. For a
bone and its `left*`/`right*` counterpart: `R' = M · R_world · M` with `M = diag(1, 1, −1)`,
assigned to the counterpart via `set_joint_world_rotation`; centre bones mirror onto themselves.
Three buttons: **Copy L → R**, **Copy R → L**, **Flip pose**.

### 5.8 Pose undo
`std::vector<std::vector<float>>` of pose snapshots, capped at 64. Push on mouse-up of any pose
drag and before Reset Pose, Mirror, preset apply and `solve_from_positions`. Ctrl+Z / Ctrl+Shift+Z
in `input_key_callback` while the editor is open; the stack dies with the modal.

## 6. Scope boundaries / non-goals
- No full-body solver, no foot/hand pins that hold while other joints move (that is what
  ARMATURE_LEARNED_IK is for).
- No spine or finger IK; no look-at for the head.
- No limits authoring UI — the JSON is hand-authored for the bundled rig.
- Static reference meshes (`is_static()`) are unaffected; the Pose tab is already hidden.

## 7. Risks & open questions
- **Bone local axes — RESOLVED at M1 (2026-12-11).** The self-test reports local **+Y** runs
  along every limb bone (upper and lower, arms and legs), the usual Blender convention. The
  rest pose is perfectly straight (arms) / straight to 6 decimals (legs), so the default bend
  hint in `default_bend_hint` is what decides the first fold.
- **Which Z sign is "left" — RESOLVED at M1.** Left is **−Z** (left hand at z = −0.696), right
  is +Z.
- **Helper bones.** `*ShoulderBase` / `*UpperLegBase` sit between the canonical bones. Chains
  must walk through them; `joint_parent` handles it, but the two-bone root position must be the
  canonical bone's own origin.
- **Limits tuning** is subjective. Start generous; an over-tight limit is worse than none.

## 8. Milestones
- **M1 — solver core.** §5.1 accessors, chain table, two-bone solve, axis/sign verification. A
  headless self-test behind a dev CLI flag (same style as `--waypoint-report`) that solves a few
  targets and checks end-effector error. *(~1–1.5 days)*
- **M2 — Move tool.** Rotate/Move radio, IK drag, pole swivel. *(~1–1.5 days)*
- **M3 — undo, mirror, limits.** Snapshot stack + keys, three mirror buttons, limits JSON +
  clamp + toggle. *(~2 days)*
- **M4 — `solve_from_positions`.** The retarget API, exercised by loading a landmark JSON from
  disk via a dev flag. **Gate for the two AI docs.** *(~1.5–2 days)*
- **M5 — pelvis translation (BUILT with M3).** `hipsX/Y/Z` in `ArmatureCanvasComponent::Data`
  (plain floats, gated `>= 0.36.0`), `"hips"` in pose-preset JSON, `ArmatureModel::
  set_hips_offset`, and `IK::move_hips` (holds the feet by re-solving both legs; the pelvis
  stops where a leg would over-stretch).

**Rough total M1–M4: ~6–7 days.**

## 9. Touch points
- **New:** `src/Armature/ArmatureIK.{hpp,cpp}`,
  `assets/data/models/inkternity_default_armature.limits.json`.
- **Changed:** `src/Armature/ArmatureModel.{hpp,cpp}` (§5.1),
  `src/Armature/ArmatureModalScreen.{hpp,cpp}` (tool radio, drag handling, undo, mirror, limits
  toggle), `CMakeLists.txt`, `MANUAL.md`.

## 10. Verification
1. Move mode: drag a hand to the hip — the elbow bends naturally and never flips; the hand
   reaches the cursor until the arm is fully extended, then stops cleanly.
2. Drag a foot upward — the knee bends forward, the foot stays level.
3. Drag an elbow — the arm swivels about the shoulder→hand line; the hand stays put.
4. With limits on, the elbow and knee cannot hyperextend in Rotate or Move.
5. Pose one arm, Copy L → R — the other arm matches; Flip swaps them.
6. Ctrl+Z steps back through drags, mirror and Reset Pose; Bake still produces one canvas undo.
7. Save, reload, re-open: the IK-built pose round-trips exactly (it is plain joint rotations).
8. Height at 1.40 m and 2.10 m: IK still reaches targets.

## 11. As built — differences from the plan above (2026-12-12)

- **The solver makes elbows and knees true hinges (supersedes the rotation recipe in §5.3).**
  The triangle is still solved the same way, but the upper bone's rotation is now derived from
  two demands — its direction, and its hinge axis square to the bend plane — and the mid joint
  only flexes about that axis, 0–150°. So the swivel/pole is what sets upper-arm and thigh
  twist, an IK result always satisfies the hinge limit, and a target too close to the root is
  clamped at full flexion (`SolveResult::clamped`). The hinge axis is not authored: it is
  `restUpperDir × flexDirection`, with the flex direction fixed in rig space (a hand swings
  forward, +X; a foot swings back, −X). The default bend side for a straight limb is the
  opposite of that, so arms now default to elbows straight back (the "slightly down" bias in
  M1 was dropped because it twisted the upper arm on the first touch from a T-pose).
- **Limits are authored in rig axes, not bone-local axes (refines §5.6).** A joint's pose is
  read as `A · q · A⁻¹` (A = its rest world rotation), so the JSON says "hinge about −Z" or
  "cone around the rest bone direction" without anyone needing to know a bone's roll. Schema:
  `{"type":"hinge","axis":[x,y,z],"min":deg,"max":deg}` or
  `{"type":"cone","swing":deg,"twist":[min,max]}`. Fingers, toes, jaw and hips are unlimited.
- **Where limits apply.** Automatically only on the rotate gizmo (`rotate_joint`), behind the
  "Joint limits" toggle. IK is hinge-correct by construction but does **not** clamp the
  shoulder/hip ball joints — clamping there would pull the hand or foot off its target. Loading
  a saved pose never clamps. `clamp_joint_to_limit` is public for M4's retarget.
- **Consequence for the gizmo:** on an elbow or knee, only the part of a turn about the hinge
  survives; forearm roll is posed on the hand (its twist range is ±100° for that reason).
- **Mirror copies are body-relative (refines §5.7).** "L > R" / "R > L" mirror across the
  pelvis's own centre plane, so they are correct on a turned figure. "Flip" mirrors the whole
  pose in rig space, pelvis and hips offset included. All three work on rotations *from rest*,
  which sidesteps differences in left/right bone roll.
- **Undo** stores whole-pose snapshots (joint rotations + hips offset), one per drag, pushed
  only if the drag changed something; it uses the app's remappable Undo/Redo keys and has
  buttons in the Pose tab.
- **Self-test coverage** now includes hinge validity of every solve, limits on gizmo turns,
  the hips move (reachable and over-reach), all three mirror modes including a turned figure,
  and snapshot/restore of the hips offset.

### M4 as built (2026-12-12)
- **API** (`src/Armature/ArmatureIK.hpp`): `PoseTargets` (named positions + confidence),
  `RetargetOptions { minConfidence, applyLimits, groundFeet, headPitchBias }`,
  `RetargetResult { groups, clamped }`, `solve_from_positions`, `load_targets_json`.
- **Target names** are rig joint names for the point at that joint: `left/rightUpperLeg` (hip
  joints), `left/rightUpperArm` (shoulder joints), `…LowerArm` (elbow), `…Hand` (wrist),
  `…LowerLeg` (knee), `…Foot` (ankle); plus `leftEar`, `rightEar`, `nose`, and optional
  `…HandTip`, `…Heel`, `…FootTip`. Space: +Y up, forward +X, **left = −Z**.
- **Torso** (differs from §5.5 steps 1–2): the pelvis faces the hip line and the chest the
  shoulder line, both leaning along hips→shoulders; `spine`/`chest`/`upperChest` share the
  difference evenly. Four torso points cannot separate a spine curl from a pelvis tilt, so a
  forward bend comes out as a lean from the pelvis.
- **Limbs** reuse the IK hinge construction, so retargeted elbows and knees are valid hinges.
  A nearly straight limb takes the anatomical bend side. A limb with only root + mid aims its
  upper bone and keeps its current bend.
- **Head**: ears give the lateral axis, the nose the facing; the neck takes half the turn.
  `headPitchBias` is there because a real face's ears→nose line is not level — to be
  calibrated in ARMATURE_PHOTO_POSE M0.
- **Feet** follow the pelvis's facing, not the shin, when heel + toe are given.
- **Grounding** (new): positions are directions only, so a crouch would otherwise lift the
  feet. With `groundFeet` the pelvis is shifted so the lower ankle sits at its rest height.
- **Dev command:** `inkternity --armature-retarget <model.glb> <targets.json> <report.txt>
  [pose.json]`. Targets file: `{"joints":[{"bone":"leftHand","pos":[x,y,z],"confidence":0.9}]}`.
  The optional pose file is a normal pose preset — copy it into the config dir's
  `armature_poses/` to view the result in the editor.
- **Not wired into the editor.** M4 is the API and the dev command only; the first UI caller is
  ARMATURE_PHOTO_POSE.

### Still open
- The cone values in the limits file are first guesses and need artist tuning.
- Rotating the pelvis does not yet hold the feet (only moving it does).
- Hands are not pinned during a hips move; they travel with the body.
