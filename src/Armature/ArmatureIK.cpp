#include "ArmatureIK.hpp"

#include "ArmatureModel.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <optional>
#include <sstream>
#include <vector>

namespace Armature {
namespace IK {

namespace {

constexpr float PI = 3.14159265f;
constexpr float DEG = PI / 180.0f;

struct ChainDef {
    ChainId id;
    const char* root;
    const char* mid;
    const char* end;
    bool isLeg;
};

// Canonical (normalised) bone names — VRM-humanoid vocabulary, ARMATURE-SCHEMA §1.
constexpr ChainDef CHAIN_DEFS[] = {
    {ChainId::LEFT_ARM,  "leftupperarm",  "leftlowerarm",  "lefthand",  false},
    {ChainId::RIGHT_ARM, "rightupperarm", "rightlowerarm", "righthand", false},
    {ChainId::LEFT_LEG,  "leftupperleg",  "leftlowerleg",  "leftfoot",  true},
    {ChainId::RIGHT_LEG, "rightupperleg", "rightlowerleg", "rightfoot", true},
};

// Any unit vector perpendicular to `v` (v need not be normalised).
Eigen::Vector3f any_perpendicular(const Eigen::Vector3f& v) {
    const Eigen::Vector3f a = (std::abs(v.x()) < 0.9f * v.norm()) ? Eigen::Vector3f::UnitX()
                                                                  : Eigen::Vector3f::UnitY();
    return v.cross(a).normalized();
}

// The direction a limb's END travels when the hinge flexes, in rig space at rest
// (the rig faces +X, +Y up — ARMATURE-SCHEMA §1): a foot swings back, a hand
// swings forward. The hinge axis and the default bend side both follow from it.
Eigen::Vector3f flex_direction(const Chain& chain) {
    return chain.isLeg ? Eigen::Vector3f(-1.0f, 0.0f, 0.0f) : Eigen::Vector3f(1.0f, 0.0f, 0.0f);
}

// Where a STRAIGHT limb's mid joint should go when it starts bending, in render
// space: opposite the flex direction (knees forward, elbows back). The rig-space
// hint is carried by how far the limb's parent joint (shoulder / hips) has turned
// from rest, so it stays right on a turned figure.
Eigen::Vector3f default_bend_hint(const ArmatureModel& model, const Chain& chain) {
    const Eigen::Vector3f rigHint = -flex_direction(chain);
    const int parent = model.joint_parent(chain.root);
    if (parent < 0) return rigHint;
    const Eigen::Quaternionf turned =
        model.joint_world_rotation(parent) * model.joint_rest_world_rotation(parent).conjugate();
    return (turned * rigHint).normalized();
}

// Mirror a rotation across the rig's centre plane (Z = 0): M·R·M, M = diag(1,1,−1).
Eigen::Quaternionf reflect_z(const Eigen::Quaternionf& q) {
    return Eigen::Quaternionf(q.w(), -q.x(), -q.y(), q.z());
}

// World rotations that put a limb's upper bone along `upDir` and its lower bone
// along `loDir` with the elbow/knee acting as a true hinge about world axis
// `hingeDir` (unit, square to both; turning about it by a positive angle carries
// upDir onto loDir). Shared by the IK solve and the position retarget.
void limb_rotations(const ArmatureModel& model, const Chain& chain,
                    const Eigen::Vector3f& upDir, const Eigen::Vector3f& hingeDir,
                    const Eigen::Vector3f& loDir,
                    Eigen::Quaternionf& rootWorld, Eigen::Quaternionf& midWorld) {
    // The same things at rest, in rig space: bone directions and the hinge axis.
    const Eigen::Vector3f rr = model.joint_rest_world_pos(chain.root);
    const Eigen::Vector3f rm = model.joint_rest_world_pos(chain.mid);
    const Eigen::Vector3f re = model.joint_rest_world_pos(chain.end);
    const Eigen::Vector3f eU = (rm - rr).normalized();
    const Eigen::Vector3f eL = (re - rm).normalized();
    Eigen::Vector3f h = eU.cross(flex_direction(chain));
    if (h.norm() < 1e-4f) h = any_perpendicular(eU);
    h.normalize();

    // The upper bone's rotation from rest is fixed by two demands: its direction
    // lands on upDir, and its hinge axis lands on hingeDir. That is what twists
    // the upper arm/thigh so the elbow/knee folds the way it anatomically can.
    Eigen::Matrix3f from, to;
    from.col(0) = eU;   from.col(1) = h;        from.col(2) = eU.cross(h);
    to.col(0) = upDir;  to.col(1) = hingeDir;   to.col(2) = upDir.cross(hingeDir);
    const Eigen::Quaternionf dRoot =
        Eigen::Quaternionf(Eigen::Matrix3f(to * from.transpose())).normalized();

    // The mid joint then only flexes about the hinge: the angle that carries the
    // rest lower-bone direction onto the wanted one, as seen from the upper bone.
    const Eigen::Vector3f lLocal = dRoot.conjugate() * loDir;
    const Eigen::Vector3f eLp = eL - h * eL.dot(h);
    const Eigen::Vector3f lp = lLocal - h * lLocal.dot(h);
    const float flex = std::clamp(std::atan2(h.dot(eLp.cross(lp)), eLp.dot(lp)), 0.0f, MAX_FLEX_RAD);

    rootWorld = dRoot * model.joint_rest_world_rotation(chain.root);
    midWorld = dRoot * Eigen::Quaternionf(Eigen::AngleAxisf(flex, h)) *
               model.joint_rest_world_rotation(chain.mid);
}

// Rotation whose columns are a right-handed frame built from a lateral axis
// (figure's left→right, +Z at rest) and an up hint (+Y at rest); forward (+X at
// rest) follows. Because the rest frame is the identity, this IS the rotation
// from rest. Returns false if the two are too close to parallel.
bool body_frame(const Eigen::Vector3f& lateral, const Eigen::Vector3f& upHint,
                Eigen::Quaternionf& out) {
    if (lateral.norm() < 1e-6f) return false;
    const Eigen::Vector3f z = lateral.normalized();
    Eigen::Vector3f y = upHint - z * upHint.dot(z);
    if (y.norm() < 1e-4f) return false;
    y.normalize();
    Eigen::Matrix3f m;
    m.col(0) = y.cross(z);
    m.col(1) = y;
    m.col(2) = z;
    out = Eigen::Quaternionf(m).normalized();
    return true;
}

}  // namespace

std::string normalize_bone_name(const std::string& raw) {
    std::string n;
    n.reserve(raw.size());
    for (char c : raw)
        if (!std::isspace(static_cast<unsigned char>(c)))
            n += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return n;
}

int find_joint_normalized(const ArmatureModel& model, const std::string& normalizedName) {
    for (int j = 0; j < model.joint_count(); ++j)
        if (normalize_bone_name(model.joint_name(j)) == normalizedName) return j;
    return -1;
}

const char* chain_name(ChainId id) {
    switch (id) {
        case ChainId::LEFT_ARM:  return "left arm";
        case ChainId::RIGHT_ARM: return "right arm";
        case ChainId::LEFT_LEG:  return "left leg";
        case ChainId::RIGHT_LEG: return "right leg";
        default:                 return "?";
    }
}

const Chain* ChainSet::chain_for_end(int joint) const {
    for (const Chain& c : chains)
        if (c.valid() && c.end == joint) return &c;
    return nullptr;
}

const Chain* ChainSet::chain_for_mid(int joint) const {
    for (const Chain& c : chains)
        if (c.valid() && c.mid == joint) return &c;
    return nullptr;
}

ChainSet resolve_chains(const ArmatureModel& model) {
    ChainSet set;
    for (const ChainDef& def : CHAIN_DEFS) {
        Chain c;
        c.id = def.id;
        c.isLeg = def.isLeg;
        c.root = find_joint_normalized(model, def.root);
        c.mid = find_joint_normalized(model, def.mid);
        c.end = find_joint_normalized(model, def.end);
        // The analytic solve assumes a rigid root→mid→end triangle, which only
        // holds when the bones are directly parented. Anything else: no IK.
        if (c.valid() &&
            (model.joint_parent(c.mid) != c.root || model.joint_parent(c.end) != c.mid))
            c.root = c.mid = c.end = -1;
        set.chains[static_cast<size_t>(def.id)] = c;
    }
    return set;
}

SolveResult solve_two_bone(ArmatureModel& model, const Chain& chain,
                           const Eigen::Vector3f& target, const Eigen::Vector3f* pole,
                           bool keepEndWorldRotation) {
    SolveResult res;
    if (!chain.valid()) return res;

    const Eigen::Vector3f pr = model.joint_world_pos(chain.root);
    const Eigen::Vector3f pm = model.joint_world_pos(chain.mid);
    const Eigen::Vector3f pe = model.joint_world_pos(chain.end);
    const float a = (pm - pr).norm();   // upper bone
    const float b = (pe - pm).norm();   // lower bone
    if (a < 1e-6f || b < 1e-6f) return res;
    const float reach = a + b;
    const float eps = 1e-4f * reach;

    // Current root→end direction; a fully folded limb has none, so borrow the
    // upper bone's.
    Eigen::Vector3f dir0 = pe - pr;
    if (dir0.norm() < eps) dir0 = pm - pr;
    dir0.normalize();

    // Requested direction + distance, clamped to what the limb can do: no further
    // than fully straight, no closer than fully flexed. A target on top of the
    // root has no direction: keep the current one.
    const Eigen::Vector3f toTarget = target - pr;
    const float dist = toTarget.norm();
    const Eigen::Vector3f dirT = (dist < eps) ? dir0 : Eigen::Vector3f(toTarget / dist);
    const float dMin = std::sqrt(std::max(0.0f, a * a + b * b + 2.0f * a * b * std::cos(MAX_FLEX_RAD)));
    const float d = std::clamp(dist, std::max(dMin, std::abs(a - b) + eps), reach - eps);
    res.clamped = (d != dist);

    // Bend side: the part of the upper bone perpendicular to root→end. A straight
    // limb has none, so use the anatomical default.
    Eigen::Vector3f u = (pm - pr) - dir0 * (pm - pr).dot(dir0);
    if (u.norm() < 1e-3f * a) {
        const Eigen::Vector3f hint = default_bend_hint(model, chain);
        u = hint - dir0 * hint.dot(dir0);
        if (u.norm() < 1e-4f) u = any_perpendicular(dir0);
    }
    u.normalize();

    // Solve the triangle in the current bend plane, end still along dir0.
    const float cosA = std::clamp((a * a + d * d - b * b) / (2.0f * a * d), -1.0f, 1.0f);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
    const Eigen::Vector3f pm1 = pr + a * (cosA * dir0 + sinA * u);
    const Eigen::Vector3f pe1 = pr + d * dir0;

    // Aim the solved limb at the target with the smallest turn.
    const Eigen::Quaternionf qAim = Eigen::Quaternionf::FromTwoVectors(dir0, dirT);

    // Optional swivel about the root→target line toward the pole.
    Eigen::Quaternionf qPole = Eigen::Quaternionf::Identity();
    if (pole) {
        const Eigen::Vector3f midDir = qAim * (pm1 - pr);
        const Eigen::Vector3f mp = midDir - dirT * midDir.dot(dirT);
        const Eigen::Vector3f toPole = *pole - pr;
        const Eigen::Vector3f pp = toPole - dirT * toPole.dot(dirT);
        if (mp.norm() > 1e-4f * a && pp.norm() > 1e-4f * a) {
            // Signed angle about dirT (FromTwoVectors would pick an arbitrary
            // axis when the two are opposite).
            const float ang = std::atan2(dirT.dot(mp.cross(pp)), mp.dot(pp));
            qPole = Eigen::Quaternionf(Eigen::AngleAxisf(ang, dirT));
        }
    }

    // Final geometry: where the mid and end joints go, and the bend side.
    const Eigen::Quaternionf common = qPole * qAim;
    const Eigen::Vector3f pmF = pr + common * (pm1 - pr);
    const Eigen::Vector3f peF = pr + d * dirT;
    const Eigen::Vector3f upF = (pmF - pr).normalized();
    const Eigen::Vector3f loF = (peF - pmF).normalized();
    const Eigen::Vector3f uF = (common * u).normalized();
    // Hinge axis in the world: turning about it by a positive angle carries the
    // upper bone's direction onto the lower bone's (flexion).
    Eigen::Vector3f nF = uF.cross(dirT);
    if (nF.norm() < 1e-6f) nF = any_perpendicular(upF);
    nF.normalize();

    Eigen::Quaternionf rootWorld, midWorld;
    limb_rotations(model, chain, upF, nF, loF, rootWorld, midWorld);
    const Eigen::Quaternionf endWorld = model.joint_world_rotation(chain.end);

    model.begin_pose_batch();
    // Parent-first: each call reads its (already final) parent's rotation.
    model.set_joint_world_rotation(chain.root, rootWorld);
    model.set_joint_world_rotation(chain.mid, midWorld);
    model.end_pose_batch();

    // A rest pose that isn't perfectly straight/planar leaves a sub-millimetre
    // miss; take it out with one tiny rigid turn of the whole limb.
    const Eigen::Vector3f got = model.joint_world_pos(chain.end) - pr;
    const bool fix = (got - (peF - pr)).norm() > 1e-6f && got.norm() > eps;
    model.begin_pose_batch();
    if (fix) {
        const Eigen::Quaternionf qFix = Eigen::Quaternionf::FromTwoVectors(got, peF - pr);
        model.set_joint_world_rotation(chain.root, qFix * rootWorld);
        model.set_joint_world_rotation(chain.mid, qFix * midWorld);
    }
    if (keepEndWorldRotation) model.set_joint_world_rotation(chain.end, endWorld);
    model.end_pose_batch();

    res.solved = true;
    res.error = (model.joint_world_pos(chain.end) - peF).norm();
    return res;
}

// --- Hips move with planted feet -------------------------------------------

PlantedFeet capture_feet(const ArmatureModel& model, const ChainSet& chains) {
    PlantedFeet f;
    const Chain* legs[2] = {&chains.get(ChainId::LEFT_LEG), &chains.get(ChainId::RIGHT_LEG)};
    for (int i = 0; i < 2; ++i) {
        if (!legs[i]->valid()) continue;
        f.pos[i] = model.joint_world_pos(legs[i]->end);
        f.planted[i] = true;
    }
    return f;
}

void move_hips(ArmatureModel& model, const ChainSet& chains,
               const Eigen::Vector3f& desiredHipsPos, const PlantedFeet& feet) {
    const int hips = model.hips_joint();
    if (hips < 0) return;
    const Chain* legs[2] = {&chains.get(ChainId::LEFT_LEG), &chains.get(ChainId::RIGHT_LEG)};

    // The legs hang off the pelvis rigidly, so moving the pelvis by `delta` moves
    // each hip joint by `delta`. Shorten the move until both planted feet are
    // still within reach of their hip joint (a few passes settle the two legs).
    Eigen::Vector3f delta = desiredHipsPos - model.joint_world_pos(hips);
    for (int pass = 0; pass < 4; ++pass) {
        for (int i = 0; i < 2; ++i) {
            if (!feet.planted[i] || !legs[i]->valid()) continue;
            const Eigen::Vector3f root = model.joint_world_pos(legs[i]->root);
            const float a = (model.joint_world_pos(legs[i]->mid) - root).norm();
            const float b = (model.joint_world_pos(legs[i]->end) -
                             model.joint_world_pos(legs[i]->mid)).norm();
            const float maxReach = (a + b) * (1.0f - 2e-4f);
            const Eigen::Vector3f v = root + delta - feet.pos[i];
            const float len = v.norm();
            if (len > maxReach && len > 1e-6f)
                delta = feet.pos[i] + v * (maxReach / len) - root;
        }
    }

    model.set_hips_offset(model.hips_offset() + delta);
    for (int i = 0; i < 2; ++i)
        if (feet.planted[i] && legs[i]->valid())
            solve_two_bone(model, *legs[i], feet.pos[i]);
}

// --- Mirror -----------------------------------------------------------------

void mirror_pose(ArmatureModel& model, MirrorMode mode) {
    const int n = model.joint_count();
    if (n <= 0) return;

    // Left/right partner by name ("left…" ↔ "right…"); centre bones pair with
    // themselves; a sided bone with no counterpart has none (-1).
    std::vector<std::string> names(static_cast<size_t>(n));
    for (int j = 0; j < n; ++j) names[static_cast<size_t>(j)] = normalize_bone_name(model.joint_name(j));
    auto find = [&](const std::string& nm) {
        for (int j = 0; j < n; ++j)
            if (names[static_cast<size_t>(j)] == nm) return j;
        return -1;
    };
    enum class Side { CENTRE, LEFT, RIGHT };
    std::vector<Side> side(static_cast<size_t>(n), Side::CENTRE);
    std::vector<int> partner(static_cast<size_t>(n), -1);
    for (int j = 0; j < n; ++j) {
        const std::string& nm = names[static_cast<size_t>(j)];
        if (nm.rfind("left", 0) == 0) {
            side[static_cast<size_t>(j)] = Side::LEFT;
            partner[static_cast<size_t>(j)] = find("right" + nm.substr(4));
        } else if (nm.rfind("right", 0) == 0) {
            side[static_cast<size_t>(j)] = Side::RIGHT;
            partner[static_cast<size_t>(j)] = find("left" + nm.substr(5));
        } else {
            partner[static_cast<size_t>(j)] = j;
        }
    }

    // Work with each joint's world rotation FROM REST (D = W · Wrest⁻¹). Mirroring
    // those is independent of how each bone's local axes happen to be rolled.
    std::vector<Eigen::Quaternionf> rest(static_cast<size_t>(n)), delta(static_cast<size_t>(n));
    for (int j = 0; j < n; ++j) {
        rest[static_cast<size_t>(j)] = model.joint_rest_world_rotation(j);
        delta[static_cast<size_t>(j)] =
            model.joint_world_rotation(j) * rest[static_cast<size_t>(j)].conjugate();
    }
    const int hips = model.hips_joint();
    const Eigen::Quaternionf body = (hips >= 0) ? delta[static_cast<size_t>(hips)]
                                                : Eigen::Quaternionf::Identity();

    std::vector<std::optional<Eigen::Quaternionf>> target(static_cast<size_t>(n));
    for (int j = 0; j < n; ++j) {
        const int p = partner[static_cast<size_t>(j)];
        if (p < 0) continue;
        const Eigen::Quaternionf& dj = delta[static_cast<size_t>(j)];
        if (mode == MirrorMode::FLIP) {
            target[static_cast<size_t>(p)] = reflect_z(dj);
        } else {
            const Side from = (mode == MirrorMode::LEFT_TO_RIGHT) ? Side::LEFT : Side::RIGHT;
            if (side[static_cast<size_t>(j)] != from) continue;
            // Mirror relative to the pelvis, so a turned figure copies correctly.
            target[static_cast<size_t>(p)] = body * reflect_z(body.conjugate() * dj);
        }
    }

    // Apply parent-first (set_joint_world_rotation reads the parent's final pose).
    std::vector<int> depth(static_cast<size_t>(n), 0), order(static_cast<size_t>(n));
    for (int j = 0; j < n; ++j)
        for (int c = model.joint_parent(j); c >= 0; c = model.joint_parent(c)) ++depth[static_cast<size_t>(j)];
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int x, int y) {
        return depth[static_cast<size_t>(x)] < depth[static_cast<size_t>(y)];
    });

    model.begin_pose_batch();
    for (int j : order)
        if (target[static_cast<size_t>(j)])
            model.set_joint_world_rotation(j, *target[static_cast<size_t>(j)] * rest[static_cast<size_t>(j)]);
    if (mode == MirrorMode::FLIP) {
        Eigen::Vector3f off = model.hips_offset();
        off.z() = -off.z();
        model.set_hips_offset(off);
    }
    model.end_pose_batch();
}

// --- Position retarget (ARMATURE_IK.md §5.5) --------------------------------

const PoseTargets::Entry* PoseTargets::find(const std::string& bone, float minConfidence) const {
    const std::string want = normalize_bone_name(bone);
    for (const Entry& e : joints)
        if (e.confidence >= minConfidence && normalize_bone_name(e.bone) == want) return &e;
    return nullptr;
}

RetargetResult solve_from_positions(ArmatureModel& model, const PoseTargets& targets,
                                    const RetargetOptions& opts) {
    RetargetResult res;
    if (model.is_static() || model.joint_count() <= 0) return res;
    const ChainSet chains = resolve_chains(model);
    auto T = [&](const char* name) { return targets.find(name, opts.minConfidence); };
    auto J = [&](const char* name) { return find_joint_normalized(model, name); };
    auto rest_delta = [&](int joint) {   // a joint's current world rotation from rest
        return model.joint_world_rotation(joint) * model.joint_rest_world_rotation(joint).conjugate();
    };
    std::vector<int> touched;
    auto set_delta = [&](int joint, const Eigen::Quaternionf& fromRest) {
        if (joint < 0) return;
        model.set_joint_world_rotation(joint, fromRest * model.joint_rest_world_rotation(joint));
        touched.push_back(joint);
    };

    model.begin_pose_batch();

    // 1) Torso. The pelvis faces where the hip line says, the chest where the
    //    shoulder line says; both lean along the hips→shoulders line. The spine
    //    bones share the turn between them evenly.
    const auto* lHip = T("leftUpperLeg");   const auto* rHip = T("rightUpperLeg");
    const auto* lSh = T("leftUpperArm");    const auto* rSh = T("rightUpperArm");
    const int hips = model.hips_joint();
    Eigen::Quaternionf pelvis = (hips >= 0) ? rest_delta(hips) : Eigen::Quaternionf::Identity();
    Eigen::Quaternionf chestD = pelvis;
    bool haveChest = false;
    if (lHip && rHip && lSh && rSh) {
        const Eigen::Vector3f up = 0.5f * (lSh->pos + rSh->pos) - 0.5f * (lHip->pos + rHip->pos);
        Eigen::Quaternionf q;
        if (hips >= 0 && body_frame(rHip->pos - lHip->pos, up, q)) {
            pelvis = q;
            set_delta(hips, pelvis);
            ++res.groups;
        }
        if (body_frame(rSh->pos - lSh->pos, up, q)) { chestD = q; haveChest = true; }
    } else if (lHip && rHip && hips >= 0) {
        // Hips only: turn the pelvis about its current up axis to face the hip line.
        Eigen::Quaternionf q;
        if (body_frame(rHip->pos - lHip->pos, pelvis * Eigen::Vector3f::UnitY(), q)) {
            pelvis = q;
            set_delta(hips, pelvis);
            ++res.groups;
        }
    }
    if (haveChest) {
        const int spineBones[3] = {J("spine"), J("chest"), J("upperchest")};
        int n = 0;
        for (int b : spineBones) if (b >= 0) ++n;
        int i = 0;
        for (int b : spineBones) {
            if (b < 0) continue;
            ++i;
            set_delta(b, pelvis.slerp(static_cast<float>(i) / static_cast<float>(n), chestD));
        }
        if (n > 0) ++res.groups;
    } else {
        // No shoulder line: the chest keeps whatever it has now.
        const int uc = J("upperchest");
        if (uc >= 0) chestD = rest_delta(uc);
    }

    // 2) Head: ears give the lateral axis, the nose the facing. The neck takes
    //    half the turn from the chest.
    const auto* lEar = T("leftEar"); const auto* rEar = T("rightEar"); const auto* nose = T("nose");
    if (lEar && rEar && nose) {
        const Eigen::Vector3f lat = rEar->pos - lEar->pos;
        const Eigen::Vector3f fwd = nose->pos - 0.5f * (lEar->pos + rEar->pos);
        Eigen::Quaternionf headD;
        // up = lateral × forward (Z × X = Y), tipped by the rig's ear→nose pitch.
        if (lat.norm() > 1e-6f && body_frame(lat, lat.cross(fwd), headD)) {
            headD = headD * Eigen::Quaternionf(Eigen::AngleAxisf(opts.headPitchBias, Eigen::Vector3f::UnitZ()));
            const int neck = J("neck"), head = J("head");
            if (neck >= 0) set_delta(neck, chestD.slerp(0.5f, headD));
            if (head >= 0) { set_delta(head, headD); ++res.groups; }
        }
    }

    // 3) Limbs. Root/mid/end positions give the two bone directions; the bend
    //    plane gives the hinge. A limb with only root+mid aims its upper bone.
    for (const Chain& c : chains.chains) {
        if (!c.valid()) continue;
        const auto* tr = targets.find(model.joint_name(c.root), opts.minConfidence);
        const auto* tm = targets.find(model.joint_name(c.mid), opts.minConfidence);
        const auto* te = targets.find(model.joint_name(c.end), opts.minConfidence);
        if (!tr || !tm) continue;
        Eigen::Vector3f up = tm->pos - tr->pos;
        if (up.norm() < 1e-6f) continue;
        up.normalize();
        if (!te || (te->pos - tm->pos).norm() < 1e-6f) {
            // Upper bone only: smallest turn from where it points now; the
            // elbow/knee keeps its current bend.
            const Eigen::Vector3f now =
                (model.joint_world_rotation(c.root) * Eigen::Vector3f::UnitY()).normalized();
            model.set_joint_world_rotation(
                c.root, Eigen::Quaternionf::FromTwoVectors(now, up) * model.joint_world_rotation(c.root));
            touched.push_back(c.root);
            ++res.groups;
            continue;
        }
        const Eigen::Vector3f lo = (te->pos - tm->pos).normalized();
        Eigen::Vector3f hinge = up.cross(lo);
        if (hinge.norm() < 0.03f) {
            // Nearly straight: the data doesn't say which way it bends, so use
            // the anatomical side (carried by the limb's parent).
            const Eigen::Vector3f hint = default_bend_hint(model, c);
            Eigen::Vector3f u = hint - up * hint.dot(up);
            if (u.norm() < 1e-4f) u = any_perpendicular(up);
            hinge = u.cross(up);
        }
        hinge.normalize();
        Eigen::Quaternionf rootWorld, midWorld;
        limb_rotations(model, c, up, hinge, lo, rootWorld, midWorld);
        const Eigen::Quaternionf endLocal = model.joint_pose(c.end);   // wrist/ankle stays as posed
        model.set_joint_world_rotation(c.root, rootWorld);
        model.set_joint_world_rotation(c.mid, midWorld);
        model.set_joint_pose(c.end, endLocal);
        touched.push_back(c.root);
        touched.push_back(c.mid);
        ++res.groups;
    }

    // 4) Hands and feet, when the source says where they point. Each starts from
    //    the orientation its limb carries it to, then swings onto the direction.
    struct Tip { const char* joint; const char* from; const char* to; const char* carrier; bool foot; };
    const Tip tips[] = {
        {"lefthand",  "leftHand",  "leftHandTip",  "leftlowerarm",  false},
        {"righthand", "rightHand", "rightHandTip", "rightlowerarm", false},
        {"leftfoot",  "leftHeel",  "leftFootTip",  "leftlowerleg",  true},
        {"rightfoot", "rightHeel", "rightFootTip", "rightlowerleg", true},
    };
    for (const Tip& t : tips) {
        const int joint = J(t.joint);
        const auto* a = T(t.from);
        const auto* b = T(t.to);
        if (joint < 0 || !a || !b || (b->pos - a->pos).norm() < 1e-6f) continue;
        const Eigen::Vector3f dir = (b->pos - a->pos).normalized();
        Eigen::Quaternionf base;
        Eigen::Vector3f ref;
        if (t.foot) {
            // Heel→toe is level and forward at rest; a foot follows the pelvis,
            // not the shin (a bent knee doesn't tip a planted foot).
            base = pelvis;
            ref = pelvis * Eigen::Vector3f::UnitX();
        } else {
            const int carrier = J(t.carrier);
            base = (carrier >= 0) ? rest_delta(carrier) : Eigen::Quaternionf::Identity();
            ref = base * (model.joint_rest_world_rotation(joint) * Eigen::Vector3f::UnitY());
        }
        set_delta(joint, Eigen::Quaternionf::FromTwoVectors(ref, dir) * base);
        ++res.groups;
    }

    // 5) Limits last, parent-first (`touched` is already in that order per group;
    //    clamping one joint doesn't invalidate another's own limit).
    if (opts.applyLimits && model.has_limits())
        for (int j : touched)
            if (model.clamp_joint_to_limit(j)) ++res.clamped;

    model.end_pose_batch();

    // 6) Positions are used as directions only, so a crouch would lift the feet
    //    instead of lowering the pelvis. Rest the body's LOWEST point on the floor
    //    (the height the ankles have at rest): feet for a stand or crouch, hands
    //    for a handstand, the pelvis for a seat — so the figure never sinks out
    //    of view. Sideways the pelvis goes back to where it stands at rest.
    if (opts.groundFeet && hips >= 0) {
        float floorY = 0.0f, lowest = 0.0f;
        bool haveFloor = false, any = false;
        auto consider = [&](int joint) {
            if (joint < 0) return;
            const float y = model.joint_world_pos(joint).y();
            lowest = any ? std::min(lowest, y) : y;
            any = true;
        };
        for (ChainId id : {ChainId::LEFT_LEG, ChainId::RIGHT_LEG}) {
            const Chain& c = chains.get(id);
            if (!c.valid()) continue;
            const float y = model.joint_rest_world_pos(c.end).y();
            floorY = haveFloor ? std::min(floorY, y) : y;
            haveFloor = true;
        }
        for (const Chain& c : chains.chains) {
            if (!c.valid()) continue;
            consider(c.mid);
            consider(c.end);
        }
        consider(hips);
        consider(J("head"));
        if (haveFloor && any) {
            Eigen::Vector3f off = model.hips_offset();
            off.x() = 0.0f;
            off.z() = 0.0f;
            off.y() -= (lowest - floorY);
            model.set_hips_offset(off);
        }
    }
    return res;
}

bool load_targets_json(const std::string& text, PoseTargets& out, std::string& err) {
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("joints") || !j["joints"].is_array()) {
        err = "targets file is not valid JSON with a \"joints\" array";
        return false;
    }
    out.joints.clear();
    for (const auto& e : j["joints"]) {
        if (!e.is_object() || !e.contains("pos") || !e["pos"].is_array() || e["pos"].size() != 3) continue;
        PoseTargets::Entry t;
        t.bone = e.value("bone", std::string());
        if (t.bone.empty()) continue;
        for (int c = 0; c < 3; ++c) t.pos[c] = e["pos"][static_cast<size_t>(c)].get<float>();
        t.confidence = e.value("confidence", 1.0f);
        out.joints.push_back(std::move(t));
    }
    return true;
}

// --- Joint limits -----------------------------------------------------------

bool load_limits_json(ArmatureModel& model, const std::string& text, std::string& err) {
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("joints") || !j["joints"].is_object()) {
        err = "limits file is not valid JSON with a \"joints\" object";
        return false;
    }
    model.clear_limits();
    for (auto it = j["joints"].begin(); it != j["joints"].end(); ++it) {
        const int joint = find_joint_normalized(model, normalize_bone_name(it.key()));
        const nlohmann::json& v = it.value();
        if (joint < 0 || !v.is_object()) continue;
        ArmatureModel::JointLimit lim;
        const std::string type = v.value("type", std::string());
        if (type == "hinge") {
            lim.kind = ArmatureModel::JointLimit::Kind::HINGE;
            if (v.contains("axis") && v["axis"].is_array() && v["axis"].size() == 3)
                for (int c = 0; c < 3; ++c) lim.axis[c] = v["axis"][static_cast<size_t>(c)].get<float>();
            lim.minAngle = v.value("min", 0.0f) * DEG;
            lim.maxAngle = v.value("max", 0.0f) * DEG;
        } else if (type == "cone") {
            lim.kind = ArmatureModel::JointLimit::Kind::CONE;
            lim.swing = v.value("swing", 180.0f) * DEG;
            if (v.contains("twist") && v["twist"].is_array() && v["twist"].size() == 2) {
                lim.twistMin = v["twist"][0].get<float>() * DEG;
                lim.twistMax = v["twist"][1].get<float>() * DEG;
            }
        } else {
            continue;
        }
        model.set_joint_limit(joint, lim);
    }
    return true;
}

bool load_limits_file(ArmatureModel& model, const std::filesystem::path& path, std::string& err) {
    std::ifstream f(path, std::ios::in | std::ios::binary);
    if (!f) { err = "cannot open " + path.string(); return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    return load_limits_json(model, ss.str(), err);
}

void load_bundled_limits(ArmatureModel& model) {
    if (model.is_static()) return;
    std::string err;
    load_limits_file(model, "data/models/inkternity_default_armature.limits.json", err);
}

// --- Headless self-test ----------------------------------------------------

namespace {

// Tiny deterministic generator (xorshift32) — the report must be reproducible.
struct Rng {
    uint32_t s = 0x9E3779B9u;
    float next01() {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return static_cast<float>(s & 0xFFFFFFu) / static_cast<float>(0x1000000u);
    }
    Eigen::Vector3f unit() {
        for (;;) {
            Eigen::Vector3f v(next01() * 2 - 1, next01() * 2 - 1, next01() * 2 - 1);
            const float n = v.norm();
            if (n > 0.1f && n <= 1.0f) return v / n;
        }
    }
};

std::string vec_str(const Eigen::Vector3f& v) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(3) << "(" << v.x() << ", " << v.y() << ", " << v.z() << ")";
    return o.str();
}

// The point set a pose source would give us, read off the rig's CURRENT pose.
PoseTargets targets_from_model(const ArmatureModel& model, const ChainSet& set) {
    PoseTargets t;
    auto add = [&](const std::string& name, const Eigen::Vector3f& pos) {
        PoseTargets::Entry e;
        e.bone = name;
        e.pos = pos;
        t.joints.push_back(std::move(e));
    };
    for (const Chain& c : set.chains) {
        if (!c.valid()) continue;
        for (int j : {c.root, c.mid, c.end}) add(model.joint_name(j), model.joint_world_pos(j));
    }
    const int head = find_joint_normalized(model, "head");
    if (head >= 0) {
        // Synthetic ears + nose in the head's own frame (rest: ears on ±Z, nose +X).
        const Eigen::Quaternionf d =
            model.joint_world_rotation(head) * model.joint_rest_world_rotation(head).conjugate();
        const Eigen::Vector3f c = model.joint_world_pos(head) + d * Eigen::Vector3f(0.0f, 0.08f, 0.0f);
        add("leftEar", c + d * Eigen::Vector3f(0.0f, 0.0f, -0.08f));
        add("rightEar", c + d * Eigen::Vector3f(0.0f, 0.0f, 0.08f));
        add("nose", c + d * Eigen::Vector3f(0.1f, 0.0f, 0.0f));
    }
    return t;
}

// Largest angle (radians) between each limb bone's direction and the direction
// its targets ask for. Bones without both end points are skipped.
float worst_bone_direction_error(const ArmatureModel& model, const ChainSet& set,
                                 const PoseTargets& t, float minConfidence, std::ostream* detail) {
    float worst = 0.0f;
    for (const Chain& c : set.chains) {
        if (!c.valid()) continue;
        const int pairs[2][2] = {{c.root, c.mid}, {c.mid, c.end}};
        for (const auto& pr : pairs) {
            const auto* a = t.find(model.joint_name(pr[0]), minConfidence);
            const auto* b = t.find(model.joint_name(pr[1]), minConfidence);
            if (!a || !b || (b->pos - a->pos).norm() < 1e-6f) continue;
            const Eigen::Vector3f want = (b->pos - a->pos).normalized();
            const Eigen::Vector3f got =
                (model.joint_world_pos(pr[1]) - model.joint_world_pos(pr[0])).normalized();
            const float ang = std::acos(std::clamp(want.dot(got), -1.0f, 1.0f));
            worst = std::max(worst, ang);
            if (detail)
                *detail << "  " << model.joint_name(pr[0]) << " -> " << model.joint_name(pr[1])
                        << ": " << ang * 180.0f / PI << " deg\n";
        }
    }
    return worst;
}

// How far clamp_joint_to_limit would move this joint (radians); pose untouched.
float limit_violation(ArmatureModel& model, int joint) {
    const Eigen::Quaternionf before = model.joint_pose(joint);
    if (!model.clamp_joint_to_limit(joint)) return 0.0f;
    const float moved = model.joint_pose(joint).angularDistance(before);
    model.set_joint_pose(joint, before);
    return moved;
}

}  // namespace

int run_selftest(const std::filesystem::path& glbPath, const std::filesystem::path& reportPath) {
    std::ofstream out(reportPath, std::ios::out | std::ios::trunc);
    if (!out) return 2;
    out << "ARMATURE_IK self-test\nmodel: " << glbPath.string() << "\n\n";

    std::vector<char> bytes;
    {
        std::ifstream f(glbPath, std::ios::binary | std::ios::ate);
        if (!f) { out << "FAIL: cannot open model\n"; return 1; }
        bytes.resize(static_cast<size_t>(f.tellg()));
        f.seekg(0);
        f.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    ArmatureModel model;
    std::string err;
    if (!model.load_from_memory(bytes.data(), bytes.size(), err)) {
        out << "FAIL: load: " << err << "\n";
        return 1;
    }
    if (model.is_static()) { out << "FAIL: model loaded as a static mesh (no rig)\n"; return 1; }

    int failures = 0;
    auto check = [&](bool ok, const std::string& what) {
        if (!ok) { ++failures; out << "  FAIL: " << what << "\n"; }
    };

    const ChainSet set = resolve_chains(model);

    // --- Rig facts ----------------------------------------------------------
    out << "== Rig facts (rest pose, render space: +Y up, figure faces +X) ==\n";
    out << "joints: " << model.joint_count() << "\n";
    for (const Chain& c : set.chains) {
        out << chain_name(c.id) << ": ";
        if (!c.valid()) { out << "UNRESOLVED\n"; ++failures; continue; }
        const Eigen::Vector3f pr = model.joint_world_pos(c.root);
        const Eigen::Vector3f pm = model.joint_world_pos(c.mid);
        const Eigen::Vector3f pe = model.joint_world_pos(c.end);
        out << model.joint_name(c.root) << " -> " << model.joint_name(c.mid) << " -> "
            << model.joint_name(c.end) << "\n";
        out << "  root " << vec_str(pr) << "  mid " << vec_str(pm) << "  end " << vec_str(pe) << "\n";
        out << "  lengths: upper " << (pm - pr).norm() << "  lower " << (pe - pm).norm() << "\n";
        const Eigen::Vector3f upperLocal =
            model.joint_world_rotation(c.root).conjugate() * (pm - pr).normalized();
        const Eigen::Vector3f lowerLocal =
            model.joint_world_rotation(c.mid).conjugate() * (pe - pm).normalized();
        out << "  bone axis (local): upper " << vec_str(upperLocal) << "  lower "
            << vec_str(lowerLocal) << "\n";
        const float straight = (pm - pr).normalized().dot((pe - pm).normalized());
        out << "  rest straightness (1 = perfectly straight): " << straight << "\n";
        check((model.joint_rest_world_pos(c.end) - pe).norm() < 1e-5f,
              std::string(chain_name(c.id)) + ": rest position accessor disagrees with the rest pose");
    }
    {
        const Chain& la = set.get(ChainId::LEFT_ARM);
        const Chain& ra = set.get(ChainId::RIGHT_ARM);
        if (la.valid() && ra.valid()) {
            const float lz = model.joint_world_pos(la.end).z();
            const float rz = model.joint_world_pos(ra.end).z();
            out << "left hand z = " << lz << ", right hand z = " << rz << "  => LEFT is "
                << (lz > rz ? "+Z" : "-Z") << "\n";
        }
    }
    out << "hips joint: " << (model.hips_joint() >= 0 ? model.joint_name(model.hips_joint()) : "NONE") << "\n";
    check(model.hips_joint() >= 0, "rig has no hips joint");

    // --- Limits file --------------------------------------------------------
    std::filesystem::path limitsPath = glbPath;
    limitsPath.replace_extension(".limits.json");
    out << "\n== Limits ==\nfile: " << limitsPath.string() << "\n";
    {
        std::string lerr;
        const bool ok = load_limits_file(model, limitsPath, lerr);
        if (!ok) out << "  " << lerr << "\n";
        check(ok && model.has_limits(), "limits file missing or empty");
    }
    out << "\n";

    // --- set_joint_world_rotation round trip --------------------------------
    out << "== World-rotation round trip ==\n";
    {
        Rng rng;
        float worst = 0.0f;
        for (const Chain& c : set.chains) {
            if (!c.valid()) continue;
            for (int j : {c.root, c.mid, c.end}) {
                const Eigen::Quaternionf want(Eigen::AngleAxisf(rng.next01() * 3.0f, rng.unit()));
                model.set_joint_world_rotation(j, want);
                const float ang = model.joint_world_rotation(j).angularDistance(want);
                worst = std::max(worst, ang);
            }
        }
        out << "worst angular error: " << worst << " rad\n";
        check(worst < 1e-3f, "world-rotation round trip exceeds 1e-3 rad");
        model.reset_pose();
    }
    out << "\n";

    // --- Solves --------------------------------------------------------------
    out << "== Two-bone solves ==\n";
    for (float height : {1.0f, 0.8f, 1.2f}) {
        model.reset_pose();
        model.set_height(height);
        out << "-- height scale " << height << " --\n";
        for (const Chain& c : set.chains) {
            if (!c.valid()) continue;
            Rng rng;
            rng.s += static_cast<uint32_t>(c.id) * 7919u;
            float worstErr = 0.0f, worstLen = 0.0f, worstEndRot = 0.0f, worstPole = 0.0f;
            float worstHinge = 0.0f;
            int moved = 0;
            const int N = 200;
            for (int i = 0; i < N; ++i) {
                // Each solve continues from the previous pose, like a real drag.
                const Eigen::Vector3f pr = model.joint_world_pos(c.root);
                const float a = (model.joint_world_pos(c.mid) - pr).norm();
                const float b = (model.joint_world_pos(c.end) - model.joint_world_pos(c.mid)).norm();
                const Eigen::Quaternionf endBefore = model.joint_world_rotation(c.end);
                const float r = (0.3f + 0.65f * rng.next01()) * (a + b);
                const Eigen::Vector3f target = pr + rng.unit() * r;
                const bool usePole = (i % 4 == 3);
                const Eigen::Vector3f pole = pr + rng.unit() * (a + b);
                const SolveResult sr = solve_two_bone(model, c, target, usePole ? &pole : nullptr);
                if (!sr.solved) { check(false, "solve refused a reachable target"); continue; }

                const Eigen::Vector3f nr = model.joint_world_pos(c.root);
                const Eigen::Vector3f nm = model.joint_world_pos(c.mid);
                const Eigen::Vector3f ne = model.joint_world_pos(c.end);
                worstErr = std::max(worstErr, (ne - target).norm());
                worstLen = std::max(worstLen, std::abs((nm - nr).norm() - a));
                worstLen = std::max(worstLen, std::abs((ne - nm).norm() - b));
                worstEndRot = std::max(worstEndRot,
                                       model.joint_world_rotation(c.end).angularDistance(endBefore));
                if ((nr - pr).norm() > 1e-4f) ++moved;   // the root must not move
                if (usePole) {
                    // Mid must lie on the pole's side of the root→end line.
                    const Eigen::Vector3f ax = (ne - nr).normalized();
                    const Eigen::Vector3f mp = (nm - nr) - ax * (nm - nr).dot(ax);
                    const Eigen::Vector3f pp = (pole - nr) - ax * (pole - nr).dot(ax);
                    if (mp.norm() > 1e-3f && pp.norm() > 1e-3f)
                        worstPole = std::max(worstPole, std::acos(std::clamp(
                            mp.normalized().dot(pp.normalized()), -1.0f, 1.0f)));
                }
                // The elbow/knee must come out as a pure, in-range hinge.
                worstHinge = std::max(worstHinge, limit_violation(model, c.mid));
            }
            out << chain_name(c.id) << ": " << N << " solves  end error " << worstErr
                << " m  bone-length drift " << worstLen << " m  end-rotation drift " << worstEndRot
                << " rad  pole error " << worstPole << " rad  hinge violation " << worstHinge << " rad\n";
            const std::string nm = chain_name(c.id);
            check(worstErr < 1e-3f, nm + ": end error over 1 mm");
            check(worstLen < 1e-3f, nm + ": bone length changed");
            check(worstEndRot < 1e-2f, nm + ": end world rotation not held");
            check(worstPole < 2e-2f, nm + ": pole not honoured");
            check(worstHinge < 5e-3f, nm + ": IK result violates the hinge limit");
            check(moved == 0, nm + ": root joint moved");

            // Out of reach: the limb straightens toward the target and reports it.
            const Eigen::Vector3f pr = model.joint_world_pos(c.root);
            const Eigen::Vector3f dir = Eigen::Vector3f(0.3f, 0.5f, c.isLeg ? 0.2f : -0.4f).normalized();
            const SolveResult far = solve_two_bone(model, c, pr + dir * 10.0f);
            const Eigen::Vector3f ne = model.joint_world_pos(c.end);
            check(far.solved && far.clamped, nm + ": far target not clamped");
            check((ne - pr).normalized().dot(dir) > 0.9999f, nm + ": far target not aimed at");
            // Too close: the limb folds to its limit, no further.
            const SolveResult nearR = solve_two_bone(model, c, pr + dir * 0.01f);
            check(nearR.solved && nearR.clamped, nm + ": near target not clamped");
            check(limit_violation(model, c.mid) < 5e-3f, nm + ": over-flexed on a near target");
        }
    }
    model.set_height(1.0f);
    out << "\n";

    // --- Default bend direction from the straight rest pose ------------------
    out << "== Default bend from rest (elbows back, knees forward) ==\n";
    for (const Chain& c : set.chains) {
        if (!c.valid()) continue;
        model.reset_pose();
        const Eigen::Vector3f pr = model.joint_world_pos(c.root);
        const Eigen::Vector3f pe = model.joint_world_pos(c.end);
        // Pull the end 30% of the way back toward the root: the limb must fold.
        const Eigen::Vector3f target = pr + (pe - pr) * 0.7f;
        // A first touch from rest must not twist the upper bone.
        const Eigen::Quaternionf rootBefore = model.joint_world_rotation(c.root);
        solve_two_bone(model, c, target);
        const Eigen::Vector3f nm = model.joint_world_pos(c.mid);
        const Eigen::Vector3f line = (target - pr).normalized();
        const Eigen::Vector3f bend = ((nm - pr) - line * (nm - pr).dot(line)).normalized();
        const Eigen::Vector3f boneAxis = (pe - pr).normalized();
        // Twist = the part of the root's turn about its own (rest) bone direction.
        const Eigen::Quaternionf turn = model.joint_world_rotation(c.root) * rootBefore.conjugate();
        const float twist = 2.0f * std::atan2(std::abs(turn.vec().dot(boneAxis)), std::abs(turn.w()));
        out << chain_name(c.id) << ": bend direction " << vec_str(bend) << "  upper-bone twist "
            << twist << " rad\n";
        const std::string nmC = chain_name(c.id);
        if (c.isLeg) check(bend.x() > 0.5f, nmC + ": knee does not bend forward (+X)");
        else check(bend.x() < -0.5f, nmC + ": elbow does not bend backward (-X)");
        check(twist < 0.05f, nmC + ": first bend from rest twists the upper bone");
    }
    model.reset_pose();
    out << "\n";

    // --- Gizmo rotation respects limits --------------------------------------
    out << "== Limits on interactive rotation ==\n";
    {
        float worst = 0.0f;
        for (const Chain& c : set.chains) {
            if (!c.valid()) continue;
            for (int axis = 0; axis < 3; ++axis) {
                for (float ang : {2.5f, -2.5f}) {
                    model.reset_pose();
                    Eigen::Vector3f ax = Eigen::Vector3f::Zero();
                    ax[axis] = 1.0f;
                    model.rotate_joint(c.mid, Eigen::Quaternionf(Eigen::AngleAxisf(ang, ax)));
                    worst = std::max(worst, limit_violation(model, c.mid));
                }
            }
        }
        out << "worst hinge violation after a 143-degree gizmo turn: " << worst << " rad\n";
        check(worst < 1e-3f, "rotate_joint left an elbow/knee outside its hinge limit");
        // With limits off the same turn goes through untouched.
        model.reset_pose();
        model.set_limits_enabled(false);
        const Chain& c = set.get(ChainId::LEFT_LEG);
        if (c.valid()) {
            model.rotate_joint(c.mid, Eigen::Quaternionf(Eigen::AngleAxisf(2.5f, Eigen::Vector3f::UnitY())));
            check(std::abs(Eigen::AngleAxisf(model.joint_pose(c.mid)).angle() - 2.5f) < 1e-3f,
                  "limits were applied while disabled");
        }
        model.set_limits_enabled(true);
        model.reset_pose();
    }
    out << "\n";

    // --- Hips move with planted feet ----------------------------------------
    out << "== Hips move, feet planted ==\n";
    if (model.hips_joint() >= 0) {
        const int hips = model.hips_joint();
        const Chain* legs[2] = {&set.get(ChainId::LEFT_LEG), &set.get(ChainId::RIGHT_LEG)};
        auto feet_error = [&](const PlantedFeet& f) {
            float e = 0.0f;
            for (int i = 0; i < 2; ++i)
                if (f.planted[i]) e = std::max(e, (model.joint_world_pos(legs[i]->end) - f.pos[i]).norm());
            return e;
        };
        model.reset_pose();
        const PlantedFeet feet = capture_feet(model, set);
        const Eigen::Vector3f start = model.joint_world_pos(hips);

        // Reachable: crouch down and forward.
        const Eigen::Vector3f want = start + Eigen::Vector3f(0.10f, -0.25f, 0.03f);
        move_hips(model, set, want, feet);
        const float hipsErr = (model.joint_world_pos(hips) - want).norm();
        const float footErr = feet_error(feet);
        out << "crouch: hips error " << hipsErr << " m  feet drift " << footErr << " m\n";
        check(hipsErr < 1e-3f, "hips did not reach a reachable position");
        check(footErr < 1e-3f, "feet drifted during a crouch");
        for (int i = 0; i < 2; ++i)
            if (feet.planted[i])
                check(limit_violation(model, legs[i]->mid) < 5e-3f, "knee outside its hinge in a crouch");

        // Unreachable: a metre straight up. The pelvis must stop, feet stay down.
        move_hips(model, set, start + Eigen::Vector3f(0.0f, 1.0f, 0.0f), feet);
        const float rise = model.joint_world_pos(hips).y() - start.y();
        const float footErr2 = feet_error(feet);
        out << "over-reach: pelvis rose " << rise << " m of the 1 m asked  feet drift " << footErr2 << " m\n";
        check(footErr2 < 1e-3f, "feet lifted when the pelvis was dragged out of reach");
        check(rise < 0.05f, "pelvis kept rising past what the legs allow");

        // Undo round trip covers the hips offset too.
        const std::vector<float> snap = model.pose_snapshot();
        move_hips(model, set, start + Eigen::Vector3f(0.0f, -0.3f, 0.0f), feet);
        model.restore_pose(snap);
        check((model.pose_snapshot() == snap), "snapshot/restore lost the hips offset");
        model.reset_pose();
        check(model.hips_offset().norm() == 0.0f, "reset_pose left a hips offset");
        check((model.joint_world_pos(hips) - start).norm() < 1e-6f, "pelvis not back at rest");
    }
    out << "\n";

    // --- Mirror ---------------------------------------------------------------
    out << "== Mirror ==\n";
    {
        const Chain& la = set.get(ChainId::LEFT_ARM);
        const Chain& ra = set.get(ChainId::RIGHT_ARM);
        const Chain& ll = set.get(ChainId::LEFT_LEG);
        const Chain& rl = set.get(ChainId::RIGHT_LEG);
        const int hips = model.hips_joint();
        if (la.valid() && ra.valid() && ll.valid() && rl.valid() && hips >= 0) {
            auto refl = [](Eigen::Vector3f v) { v.z() = -v.z(); return v; };
            model.reset_pose();
            solve_two_bone(model, la, model.joint_world_pos(la.root) + Eigen::Vector3f(0.25f, -0.15f, -0.1f));
            solve_two_bone(model, ll, model.joint_world_pos(ll.root) + Eigen::Vector3f(0.3f, -0.4f, -0.05f));
            const Eigen::Vector3f lHand = model.joint_world_pos(la.end);
            const Eigen::Vector3f lFoot = model.joint_world_pos(ll.end);
            const Eigen::Vector3f lElbow = model.joint_world_pos(la.mid);

            mirror_pose(model, MirrorMode::LEFT_TO_RIGHT);
            const float copyErr = std::max({(model.joint_world_pos(ra.end) - refl(lHand)).norm(),
                                            (model.joint_world_pos(rl.end) - refl(lFoot)).norm(),
                                            (model.joint_world_pos(ra.mid) - refl(lElbow)).norm()});
            const float srcErr = (model.joint_world_pos(la.end) - lHand).norm();
            out << "copy L->R: mirrored-position error " << copyErr << " m  source drift " << srcErr << " m\n";
            check(copyErr < 1e-3f, "copy L->R is not a mirror image");
            check(srcErr < 1e-5f, "copy L->R moved the source side");
            check(limit_violation(model, ra.mid) < 5e-3f, "mirrored elbow violates its hinge");

            // Flip: an asymmetric pose swaps sides; flipping twice restores it.
            model.reset_pose();
            solve_two_bone(model, la, model.joint_world_pos(la.root) + Eigen::Vector3f(0.25f, -0.15f, -0.1f));
            model.set_hips_offset(Eigen::Vector3f(0.0f, -0.05f, 0.07f));
            const Eigen::Vector3f lh = model.joint_world_pos(la.end);
            const Eigen::Vector3f rh = model.joint_world_pos(ra.end);
            const std::vector<float> before = model.pose_snapshot();
            mirror_pose(model, MirrorMode::FLIP);
            const float flipErr = std::max((model.joint_world_pos(ra.end) - refl(lh)).norm(),
                                           (model.joint_world_pos(la.end) - refl(rh)).norm());
            mirror_pose(model, MirrorMode::FLIP);
            const std::vector<float> after = model.pose_snapshot();
            float poseDiff = 0.0f;
            for (int j = 0; j < model.joint_count(); ++j) {
                const Eigen::Quaternionf qa(after[static_cast<size_t>(j) * 4 + 3], after[static_cast<size_t>(j) * 4],
                                            after[static_cast<size_t>(j) * 4 + 1], after[static_cast<size_t>(j) * 4 + 2]);
                const Eigen::Quaternionf qb(before[static_cast<size_t>(j) * 4 + 3], before[static_cast<size_t>(j) * 4],
                                            before[static_cast<size_t>(j) * 4 + 1], before[static_cast<size_t>(j) * 4 + 2]);
                poseDiff = std::max(poseDiff, qa.angularDistance(qb));
            }
            out << "flip: mirrored-position error " << flipErr << " m  double-flip pose difference "
                << poseDiff << " rad\n";
            check(flipErr < 1e-3f, "flip is not a mirror image");
            check(poseDiff < 1e-3f, "flipping twice did not restore the pose");

            // Turned figure: copy must mirror across the BODY's plane, not the world's.
            model.reset_pose();
            const Eigen::Quaternionf yaw(Eigen::AngleAxisf(1.1f, Eigen::Vector3f::UnitY()));
            model.set_joint_world_rotation(hips, yaw * model.joint_rest_world_rotation(hips));
            solve_two_bone(model, la, model.joint_world_pos(la.root) + yaw * Eigen::Vector3f(0.25f, -0.15f, -0.1f));
            const Eigen::Vector3f hp = model.joint_world_pos(hips);
            const Eigen::Vector3f lBody = yaw.conjugate() * (model.joint_world_pos(la.end) - hp);
            mirror_pose(model, MirrorMode::LEFT_TO_RIGHT);
            const Eigen::Vector3f rBody = yaw.conjugate() * (model.joint_world_pos(ra.end) - hp);
            const float turnedErr = (rBody - refl(lBody)).norm();
            out << "copy L->R on a turned figure: body-space error " << turnedErr << " m\n";
            check(turnedErr < 2e-3f, "copy L->R is wrong on a turned figure");
        } else {
            check(false, "mirror test needs both arms, both legs and hips");
        }
        model.reset_pose();
    }

    // --- Position retarget (M4) -----------------------------------------------
    out << "\n== Retarget from positions ==\n";
    {
        const Chain& la = set.get(ChainId::LEFT_ARM);
        const Chain& ra = set.get(ChainId::RIGHT_ARM);
        const Chain& ll = set.get(ChainId::LEFT_LEG);
        const Chain& rl = set.get(ChainId::RIGHT_LEG);
        const int hips = model.hips_joint();
        const int head = find_joint_normalized(model, "head");
        RetargetOptions exact;
        exact.applyLimits = false;   // the round trip must be exact; limits are tested apart
        exact.groundFeet = false;
        Rng rng;
        float worstDir = 0.0f, worstTorso = 0.0f, worstHead = 0.0f;
        const int N = 40;
        for (int i = 0; i < N && hips >= 0; ++i) {
            // Build a pose: turned + leaning pelvis, turned head, all four limbs moved.
            model.reset_pose();
            const Eigen::Quaternionf turn =
                Eigen::AngleAxisf((rng.next01() - 0.5f) * 3.0f, Eigen::Vector3f::UnitY()) *
                Eigen::AngleAxisf((rng.next01() - 0.5f) * 0.6f, Eigen::Vector3f::UnitZ());
            model.set_joint_world_rotation(hips, turn * model.joint_rest_world_rotation(hips));
            if (head >= 0)
                model.rotate_joint(head, Eigen::Quaternionf(Eigen::AngleAxisf(
                    (rng.next01() - 0.5f) * 0.8f, rng.unit())));
            for (const Chain* c : {&la, &ra, &ll, &rl}) {
                const Eigen::Vector3f pr = model.joint_world_pos(c->root);
                const float reach = (model.joint_world_pos(c->mid) - pr).norm() +
                                    (model.joint_world_pos(c->end) - model.joint_world_pos(c->mid)).norm();
                solve_two_bone(model, *c, pr + rng.unit() * reach * (0.45f + 0.45f * rng.next01()));
            }
            // What a pose source would report — then scaled and shifted, because
            // only directions may matter.
            PoseTargets t = targets_from_model(model, set);
            const Eigen::Quaternionf pelvisWant = model.joint_world_rotation(hips);
            const Eigen::Quaternionf headWant =
                (head >= 0) ? model.joint_world_rotation(head) : Eigen::Quaternionf::Identity();
            for (auto& e : t.joints) e.pos = e.pos * 1.7f + Eigen::Vector3f(3.0f, -2.0f, 5.0f);

            model.reset_pose();
            const RetargetResult rr = solve_from_positions(model, t, exact);
            check(rr.groups >= 7, "retarget posed fewer groups than it was given");
            worstDir = std::max(worstDir, worst_bone_direction_error(model, set, t, 0.5f, nullptr));
            worstTorso = std::max(worstTorso, model.joint_world_rotation(hips).angularDistance(pelvisWant));
            if (head >= 0)
                worstHead = std::max(worstHead, model.joint_world_rotation(head).angularDistance(headWant));
            for (const Chain* c : {&la, &ra, &ll, &rl})
                check(limit_violation(model, c->mid) < 5e-3f, "retargeted elbow/knee is not a valid hinge");
        }
        out << N << " round trips: worst limb-direction error " << worstDir << " rad  pelvis error "
            << worstTorso << " rad  head error " << worstHead << " rad\n";
        check(worstDir < 2e-2f, "retarget does not reproduce limb directions");
        check(worstTorso < 2e-2f, "retarget does not reproduce the pelvis orientation");
        check(worstHead < 2e-2f, "retarget does not reproduce the head orientation");

        // Low confidence: that limb must be left exactly as it was.
        if (la.valid() && ra.valid()) {
            model.reset_pose();
            solve_two_bone(model, la, model.joint_world_pos(la.root) + Eigen::Vector3f(0.2f, -0.2f, -0.1f));
            solve_two_bone(model, ra, model.joint_world_pos(ra.root) + Eigen::Vector3f(0.2f, 0.1f, 0.2f));
            PoseTargets t = targets_from_model(model, set);
            for (auto& e : t.joints)
                if (normalize_bone_name(e.bone).rfind("left", 0) == 0 &&
                    normalize_bone_name(e.bone).find("arm") != std::string::npos) e.confidence = 0.1f;
            model.reset_pose();
            const Eigen::Vector3f lHandRest = model.joint_world_pos(la.end);
            solve_from_positions(model, t, exact);
            const float untouched = (model.joint_world_pos(la.end) - lHandRest).norm();
            const float rightErr = worst_bone_direction_error(model, set, t, 0.5f, nullptr);
            out << "low-confidence left arm: moved " << untouched << " m (want 0); other limbs error "
                << rightErr << " rad\n";
            check(untouched < 1e-5f, "a low-confidence limb was posed anyway");
            check(rightErr < 2e-2f, "confident limbs were not posed when another was low-confidence");
        }

        // Grounding: a deep knee bend must lower the pelvis, not lift the feet.
        if (ll.valid() && rl.valid() && hips >= 0) {
            model.reset_pose();
            const PlantedFeet feet = capture_feet(model, set);
            move_hips(model, set, model.joint_world_pos(hips) + Eigen::Vector3f(0.0f, -0.3f, 0.0f), feet);
            const float pelvisWant = model.joint_world_pos(hips).y();
            const PoseTargets t = targets_from_model(model, set);
            model.reset_pose();
            RetargetOptions grounded = exact;
            grounded.groundFeet = true;
            solve_from_positions(model, t, grounded);
            const float pelvisErr = std::abs(model.joint_world_pos(hips).y() - pelvisWant);
            const float footErr = std::max((model.joint_world_pos(ll.end) - feet.pos[0]).norm(),
                                           (model.joint_world_pos(rl.end) - feet.pos[1]).norm());
            out << "crouch from positions: pelvis height error " << pelvisErr << " m  feet off the floor by "
                << footErr << " m\n";
            check(pelvisErr < 5e-3f && footErr < 5e-3f, "grounding did not reproduce a crouch");
        }

        // Upside down: the hands, not the ankles, must end on the floor — the
        // figure must not sink below it (it used to leave the view entirely).
        if (hips >= 0 && la.valid() && ll.valid()) {
            model.reset_pose();
            const float floorY = std::min(model.joint_rest_world_pos(ll.end).y(),
                                          model.joint_rest_world_pos(rl.end).y());
            model.set_joint_world_rotation(hips, Eigen::Quaternionf(Eigen::AngleAxisf(PI, Eigen::Vector3f::UnitZ())) *
                                                     model.joint_rest_world_rotation(hips));
            const PoseTargets t = targets_from_model(model, set);
            model.reset_pose();
            RetargetOptions grounded = exact;
            grounded.groundFeet = true;
            solve_from_positions(model, t, grounded);
            float low = 1e9f;
            for (int j = 0; j < model.joint_count(); ++j) low = std::min(low, model.joint_world_pos(j).y());
            const float sink = floorY - low;   // how far any joint is under the floor
            const float feetUp = model.joint_world_pos(ll.end).y() - model.joint_world_pos(hips).y();
            out << "inverted figure: deepest joint " << sink << " m below the floor; ankles "
                << feetUp << " m above the pelvis\n";
            check(sink < 0.25f, "an inverted figure sank through the floor");
            check(feetUp > 0.3f, "inverted figure was not reproduced");
        }

        // With limits on it must run and leave every limited joint it set in range.
        {
            model.reset_pose();
            solve_two_bone(model, la, model.joint_world_pos(la.root) + Eigen::Vector3f(-0.3f, 0.2f, 0.1f));
            const PoseTargets t = targets_from_model(model, set);
            model.reset_pose();
            const RetargetResult rr = solve_from_positions(model, t);
            out << "with limits: " << rr.groups << " groups posed, " << rr.clamped << " joints clamped\n";
            check(limit_violation(model, la.root) < 1e-3f, "retarget left a joint outside its limit");
        }
        model.reset_pose();
    }

    // --- Snapshot / restore ---------------------------------------------------
    out << "\n== Snapshot / restore ==\n";
    {
        const std::vector<float> rest = model.pose_snapshot();
        const Chain& c = set.get(ChainId::LEFT_ARM);
        if (c.valid()) {
            const Eigen::Vector3f before = model.joint_world_pos(c.end);
            solve_two_bone(model, c, model.joint_world_pos(c.root) + Eigen::Vector3f(0.2f, -0.2f, 0.0f));
            model.restore_pose(rest);
            const float back = (model.joint_world_pos(c.end) - before).norm();
            out << "end returns to rest within " << back << " m\n";
            check(back < 1e-5f, "restore_pose did not restore the pose");
        }
    }

    out << "\n" << (failures == 0 ? "RESULT: PASS" : "RESULT: FAIL (" + std::to_string(failures) + ")")
        << "\n";
    return failures == 0 ? 0 : 1;
}

int run_retarget(const std::filesystem::path& glbPath, const std::filesystem::path& targetsPath,
                 const std::filesystem::path& reportPath, const std::filesystem::path& posePresetOut) {
    std::ofstream out(reportPath, std::ios::out | std::ios::trunc);
    if (!out) return 2;
    out << "ARMATURE retarget\nmodel:   " << glbPath.string() << "\ntargets: " << targetsPath.string() << "\n\n";

    std::vector<char> bytes;
    {
        std::ifstream f(glbPath, std::ios::binary | std::ios::ate);
        if (!f) { out << "FAIL: cannot open model\n"; return 1; }
        bytes.resize(static_cast<size_t>(f.tellg()));
        f.seekg(0);
        f.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    ArmatureModel model;
    std::string err;
    if (!model.load_from_memory(bytes.data(), bytes.size(), err) || model.is_static()) {
        out << "FAIL: model did not load as a poseable rig: " << err << "\n";
        return 1;
    }
    std::filesystem::path limitsPath = glbPath;
    limitsPath.replace_extension(".limits.json");
    if (!load_limits_file(model, limitsPath, err)) out << "note: no limits loaded (" << err << ")\n";

    PoseTargets targets;
    {
        std::ifstream f(targetsPath, std::ios::in | std::ios::binary);
        if (!f) { out << "FAIL: cannot open targets\n"; return 1; }
        std::stringstream ss;
        ss << f.rdbuf();
        if (!load_targets_json(ss.str(), targets, err)) { out << "FAIL: " << err << "\n"; return 1; }
    }
    out << "targets read: " << targets.joints.size() << "\n";

    const RetargetOptions opts;
    const RetargetResult rr = solve_from_positions(model, targets, opts);
    out << "groups posed: " << rr.groups << "   joints clamped by limits: " << rr.clamped << "\n";
    const Eigen::Vector3f hipsOff = model.hips_offset();
    out << "hips offset: " << vec_str(hipsOff) << "\n\nlimb bone direction error (target vs result):\n";
    const ChainSet set = resolve_chains(model);
    const float worst = worst_bone_direction_error(model, set, targets, opts.minConfidence, &out);
    out << "worst: " << worst * 180.0f / PI << " deg\n";

    if (!posePresetOut.empty()) {
        nlohmann::json j;
        j["version"] = 1;
        j["format"] = "inkternity-armature-pose";
        j["name"] = posePresetOut.stem().string();
        j["joints"] = nlohmann::json::array();
        for (int k = 0; k < model.joint_count(); ++k) {
            const Eigen::Quaternionf q = model.joint_pose(k);
            if (q.vec().squaredNorm() > 1e-8f)
                j["joints"].push_back({{"bone", model.joint_name(k)},
                                       {"qx", q.x()}, {"qy", q.y()}, {"qz", q.z()}, {"qw", q.w()}});
        }
        j["hips"] = {hipsOff.x(), hipsOff.y(), hipsOff.z()};
        std::ofstream pf(posePresetOut, std::ios::out | std::ios::trunc);
        if (!pf) { out << "FAIL: cannot write pose preset\n"; return 1; }
        pf << j.dump(2);
        out << "\npose preset written: " << posePresetOut.string() << "\n";
    }
    return rr.groups > 0 ? 0 : 1;
}

}  // namespace IK
}  // namespace Armature
