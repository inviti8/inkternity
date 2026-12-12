#pragma once
// ARMATURE_IK (docs/design/ARMATURE_IK.md). Posing helpers for the armature that
// sit on top of ArmatureModel's FK accessors: analytic two-bone limb IK, a
// planted-feet hips move, pose mirroring, and the joint-limits loader. GL-free:
// pure CPU, builds on every backend, exercised headless by `run_selftest`.
//
// Everything here writes ordinary pose state (per-joint rotations + the hips
// offset), so presets, bake and net-sync need no special handling.

#include <Eigen/Dense>
#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace Armature {

class ArmatureModel;

namespace IK {

enum class ChainId { LEFT_ARM = 0, RIGHT_ARM, LEFT_LEG, RIGHT_LEG, COUNT };

// A two-bone limb: root → mid (the hinge: elbow/knee) → end (hand/foot).
// Indices are joint indices into the model; -1 when the rig lacks the bone.
struct Chain {
    ChainId id = ChainId::COUNT;
    int root = -1, mid = -1, end = -1;
    bool isLeg = false;
    bool valid() const { return root >= 0 && mid >= 0 && end >= 0; }
};

struct ChainSet {
    std::array<Chain, static_cast<size_t>(ChainId::COUNT)> chains;
    // The valid chain whose end / mid joint is `joint`, or nullptr.
    const Chain* chain_for_end(int joint) const;
    const Chain* chain_for_mid(int joint) const;
    const Chain& get(ChainId id) const { return chains[static_cast<size_t>(id)]; }
};

// Whitespace-stripped, lower-cased bone name — the same normalisation the loader
// uses, tolerating the asset's quirks ("leftUpperLeg ", "leftlowerLeg").
std::string normalize_bone_name(const std::string& raw);
// Joint whose normalised name equals `normalizedName`, or -1.
int find_joint_normalized(const ArmatureModel& model, const std::string& normalizedName);

// Resolve the four limb chains by canonical bone name. Chains that don't resolve
// (or whose bones aren't directly parented root→mid→end) come back invalid.
ChainSet resolve_chains(const ArmatureModel& model);

const char* chain_name(ChainId id);

// The most an elbow/knee folds (also the hinge limit shipped in the limits file).
constexpr float MAX_FLEX_RAD = 150.0f * 3.14159265f / 180.0f;

struct SolveResult {
    bool solved = false;    // false = degenerate chain, nothing written
    bool clamped = false;   // target was out of reach (too far or too close)
    float error = 0.0f;     // |end − reachable target| after the solve (metres)
};

// Move the chain's end joint to `target` (render space, metres).
//  - The elbow/knee is a true hinge: the upper bone is twisted so the hinge axis
//    is square to the bend plane, and the mid joint only ever flexes (0..150°).
//    The result therefore always satisfies the hinge limit.
//  - The limb keeps bending in its current plane; a straight limb takes the
//    anatomical default (elbows back, knees forward, relative to the torso).
//  - `pole`, if given, swivels the limb about the root→target line so the mid
//    joint points toward that position (pass target = current end position to
//    swivel without moving the end).
//  - `keepEndWorldRotation` holds the hand/foot's world orientation, so a foot
//    stays level and a hand doesn't spin as the limb moves.
// Must be called outside a pose batch (it reads the cached joint positions).
SolveResult solve_two_bone(ArmatureModel& model, const Chain& chain,
                           const Eigen::Vector3f& target,
                           const Eigen::Vector3f* pole = nullptr,
                           bool keepEndWorldRotation = true);

// --- Hips move with planted feet (ARMATURE_IK.md M5) ------------------------
// Capture where the feet are, then move the pelvis: each planted foot is held at
// its captured position (and orientation) by re-solving its leg. The pelvis
// stops where a leg would have to over-stretch, so the feet never lift.
struct PlantedFeet {
    Eigen::Vector3f pos[2] = {Eigen::Vector3f::Zero(), Eigen::Vector3f::Zero()};  // [left, right]
    bool planted[2] = {false, false};
};
PlantedFeet capture_feet(const ArmatureModel& model, const ChainSet& chains);
void move_hips(ArmatureModel& model, const ChainSet& chains,
               const Eigen::Vector3f& desiredHipsPos, const PlantedFeet& feet);

// --- Mirror (ARMATURE_IK.md §5.7) -------------------------------------------
// LEFT_TO_RIGHT / RIGHT_TO_LEFT copy one side's pose onto the other, mirrored
// across the body's own centre plane (so it works on a turned figure). FLIP
// mirrors the whole pose left↔right, including the pelvis and its offset.
enum class MirrorMode { LEFT_TO_RIGHT, RIGHT_TO_LEFT, FLIP };
void mirror_pose(ArmatureModel& model, MirrorMode mode);

// --- Position retarget (ARMATURE_IK.md §5.5, M4) ----------------------------
// Fit the rig to a set of named 3D joint positions — the common entry point for
// anything that estimates a pose as points (photo landmarks, a learned pose
// network). Positions are used as DIRECTIONS only, so the source's scale,
// placement and proportions don't matter.
//
// Space: +Y up, the figure's forward = +X, the figure's LEFT = −Z (rig space).
//
// Recognised target names (matched case/whitespace-insensitively):
//   torso  leftUpperLeg, rightUpperLeg   (the two hip joints)
//          leftUpperArm, rightUpperArm   (the two shoulder joints)
//   limbs  leftLowerArm, leftHand, leftLowerLeg, leftFoot (+ right…)
//          — i.e. elbow, wrist, knee, ankle, each named by the rig joint there
//   head   leftEar, rightEar, nose
//   tips   leftHandTip (with leftHand), leftHeel + leftFootTip (+ right…)
// Any group whose points are missing or below `minConfidence` is left exactly
// as it was, so a half-body source poses only that half.
struct PoseTargets {
    struct Entry {
        std::string bone;
        Eigen::Vector3f pos = Eigen::Vector3f::Zero();
        float confidence = 1.0f;
    };
    std::vector<Entry> joints;
    // First entry with that (normalised) name at or above the confidence, or nullptr.
    const Entry* find(const std::string& bone, float minConfidence) const;
};
struct RetargetOptions {
    float minConfidence = 0.5f;
    bool applyLimits = true;      // clamp the joints it set into their limits
    bool groundFeet = true;       // rest the body's lowest point on the floor, pelvis centred
    // The rig's ears→nose line isn't exactly level; sources that define "facing"
    // that way can correct the head's pitch here (radians, + = chin up).
    float headPitchBias = 0.0f;
};
struct RetargetResult {
    int groups = 0;    // torso / spine / head / each limb / each hand or foot posed
    int clamped = 0;   // joints the limits pulled back
};
// One skin refresh; callers wanting undo snapshot the pose first.
RetargetResult solve_from_positions(ArmatureModel& model, const PoseTargets& targets,
                                    const RetargetOptions& opts = {});

// Targets file: {"joints":[{"bone":"leftHand","pos":[x,y,z],"confidence":0.9},…]}
bool load_targets_json(const std::string& text, PoseTargets& out, std::string& err);

// Dev flag `--armature-retarget`: load a rig and a targets file, fit, and write a
// text report (how well each bone direction was matched). If `posePresetOut` is
// non-empty, also write the result as a pose preset JSON — drop it into the
// app's armature_poses folder to look at it in the editor.
int run_retarget(const std::filesystem::path& glbPath, const std::filesystem::path& targetsPath,
                 const std::filesystem::path& reportPath, const std::filesystem::path& posePresetOut);

// --- Joint limits (ARMATURE_IK.md §5.6) -------------------------------------
// Parse a limits JSON ({"joints": {"<bone>": {...}}}, angles in degrees) and
// install it on the model, replacing any existing limits. Bones are matched by
// normalised name; unknown bones are ignored. Returns false + `err` on bad JSON.
bool load_limits_json(ArmatureModel& model, const std::string& text, std::string& err);
bool load_limits_file(ArmatureModel& model, const std::filesystem::path& path, std::string& err);
// The limits shipped beside the bundled rig (cwd-relative, like the rig itself).
// Applies to any model using our canonical bone names. Quietly does nothing if
// the file is missing.
void load_bundled_limits(ArmatureModel& model);

// Headless verification (dev flag `--armature-ik-selftest`): loads the .glb (and
// the `<name>.limits.json` beside it), reports the rig facts the design doc
// depends on, then checks the solver, hinge limits, hips move and mirror.
// Writes a text report; returns 0 when every check passes.
int run_selftest(const std::filesystem::path& glbPath, const std::filesystem::path& reportPath);

}  // namespace IK
}  // namespace Armature
