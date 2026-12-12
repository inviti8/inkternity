#pragma once
// ARMATURE_IK (docs/design/ARMATURE_IK.md) — M1. Analytic two-bone IK for the
// armature's limbs. GL-free: pure CPU on top of ArmatureModel's FK accessors, so
// it builds on every backend and can be exercised headless (`run_selftest`).
//
// A solve only ever writes ordinary per-joint pose rotations, so save/load,
// pose presets, bake and net-sync are untouched (no file-format change).

#include <Eigen/Dense>
#include <array>
#include <filesystem>
#include <string>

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

struct SolveResult {
    bool solved = false;    // false = degenerate chain, nothing written
    bool clamped = false;   // target was out of reach; the limb is at its limit
    float error = 0.0f;     // |end − reachable target| after the solve (metres)
};

// Move the chain's end joint to `target` (render space, metres).
//  - The hinge keeps bending in its current plane; a straight limb takes a
//    natural default (elbows back/down, knees forward, relative to the torso).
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

// Headless verification (dev flag `--armature-ik-selftest`): loads the .glb,
// reports the rig facts ARMATURE_IK §7 left open (bone axes, which Z is left),
// then solves a deterministic batch of targets per chain and checks the results.
// Writes a text report; returns 0 when every check passes.
int run_selftest(const std::filesystem::path& glbPath, const std::filesystem::path& reportPath);

}  // namespace IK
}  // namespace Armature
