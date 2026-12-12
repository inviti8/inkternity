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
    // lands on upF, and its hinge axis lands on nF. That is what twists the upper
    // arm/thigh so the elbow/knee folds the way it anatomically can.
    Eigen::Matrix3f from, to;
    from.col(0) = eU; from.col(1) = h;  from.col(2) = eU.cross(h);
    to.col(0) = upF;  to.col(1) = nF;   to.col(2) = upF.cross(nF);
    const Eigen::Quaternionf dRoot = Eigen::Quaternionf(Eigen::Matrix3f(to * from.transpose())).normalized();

    // The mid joint then only flexes about the hinge: the angle that carries the
    // rest lower-bone direction onto the solved one, as seen from the upper bone.
    const Eigen::Vector3f lLocal = dRoot.conjugate() * loF;
    const Eigen::Vector3f eLp = eL - h * eL.dot(h);
    const Eigen::Vector3f lp = lLocal - h * lLocal.dot(h);
    const float flex = std::atan2(h.dot(eLp.cross(lp)), eLp.dot(lp));

    Eigen::Quaternionf rootWorld = dRoot * model.joint_rest_world_rotation(chain.root);
    Eigen::Quaternionf midWorld =
        dRoot * Eigen::Quaternionf(Eigen::AngleAxisf(flex, h)) * model.joint_rest_world_rotation(chain.mid);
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

}  // namespace IK
}  // namespace Armature
