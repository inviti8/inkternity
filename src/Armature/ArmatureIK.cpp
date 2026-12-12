#include "ArmatureIK.hpp"

#include "ArmatureModel.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>

namespace Armature {
namespace IK {

namespace {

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

// Where a STRAIGHT limb should start bending, in render space. The rig faces +X
// with +Y up (ARMATURE-SCHEMA §1): elbows fold back and slightly down, knees
// forward. The rig-space hint is carried by how far the limb's parent joint
// (shoulder / hips) has turned from rest, so it stays right on a turned figure.
Eigen::Vector3f default_bend_hint(const ArmatureModel& model, const Chain& chain) {
    const Eigen::Vector3f rigHint = chain.isLeg ? Eigen::Vector3f(1.0f, 0.0f, 0.0f)
                                                : Eigen::Vector3f(-1.0f, -0.35f, 0.0f).normalized();
    const int parent = model.joint_parent(chain.root);
    if (parent < 0) return rigHint;
    const Eigen::Quaternionf turned =
        model.joint_world_rotation(parent) * model.joint_rest_world_rotation(parent).conjugate();
    return (turned * rigHint).normalized();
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

    // Requested direction + distance, clamped to what the limb can reach. A
    // target on top of the root has no direction: keep the current one.
    Eigen::Vector3f toTarget = target - pr;
    const float dist = toTarget.norm();
    const Eigen::Vector3f dirT = (dist < eps) ? dir0 : Eigen::Vector3f(toTarget / dist);
    const float d = std::clamp(dist, std::abs(a - b) + eps, reach - eps);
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

    // qA turns the upper bone onto its solved direction; qB then turns the lower
    // bone (already carried by qA) onto its solved direction. Both act in the
    // bend plane, so the hinge keeps its axis.
    const Eigen::Quaternionf qA = Eigen::Quaternionf::FromTwoVectors(pm - pr, pm1 - pr);
    const Eigen::Quaternionf qB = Eigen::Quaternionf::FromTwoVectors(qA * (pe - pm), pe1 - pm1);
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

    const Eigen::Quaternionf rootWorld = model.joint_world_rotation(chain.root);
    const Eigen::Quaternionf midWorld = model.joint_world_rotation(chain.mid);
    const Eigen::Quaternionf endWorld = model.joint_world_rotation(chain.end);
    const Eigen::Quaternionf common = qPole * qAim;

    model.begin_pose_batch();
    // Parent-first: each call reads its (already final) parent's rotation.
    model.set_joint_world_rotation(chain.root, common * qA * rootWorld);
    model.set_joint_world_rotation(chain.mid, common * qB * qA * midWorld);
    if (keepEndWorldRotation) model.set_joint_world_rotation(chain.end, endWorld);
    model.end_pose_batch();

    res.solved = true;
    res.error = (model.joint_world_pos(chain.end) - (pr + d * dirT)).norm();
    return res;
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

    // --- Rig facts (ARMATURE_IK §7 open questions) --------------------------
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
        // Which bone-local axis runs along the bone (needed for hinge limits and
        // the position retarget): the child direction in the bone's own frame.
        const Eigen::Vector3f upperLocal =
            model.joint_world_rotation(c.root).conjugate() * (pm - pr).normalized();
        const Eigen::Vector3f lowerLocal =
            model.joint_world_rotation(c.mid).conjugate() * (pe - pm).normalized();
        out << "  bone axis (local): upper " << vec_str(upperLocal) << "  lower "
            << vec_str(lowerLocal) << "\n";
        const float straight = (pm - pr).normalized().dot((pe - pm).normalized());
        out << "  rest straightness (1 = perfectly straight): " << straight << "\n";
    }
    {
        const Chain& la = set.chains[static_cast<size_t>(ChainId::LEFT_ARM)];
        const Chain& ra = set.chains[static_cast<size_t>(ChainId::RIGHT_ARM)];
        if (la.valid() && ra.valid()) {
            const float lz = model.joint_world_pos(la.end).z();
            const float rz = model.joint_world_pos(ra.end).z();
            out << "left hand z = " << lz << ", right hand z = " << rz << "  => LEFT is "
                << (lz > rz ? "+Z" : "-Z") << "\n";
        }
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
            int flips = 0;
            const int N = 200;
            for (int i = 0; i < N; ++i) {
                // Each solve continues from the previous pose, like a real drag.
                const Eigen::Vector3f pr = model.joint_world_pos(c.root);
                const float a = (model.joint_world_pos(c.mid) - pr).norm();
                const float b = (model.joint_world_pos(c.end) - model.joint_world_pos(c.mid)).norm();
                const Eigen::Quaternionf endBefore = model.joint_world_rotation(c.end);
                const float r = (0.15f + 0.8f * rng.next01()) * (a + b);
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
                if ((nr - pr).norm() > 1e-4f) ++flips;   // the root must not move
                if (usePole) {
                    // Mid must lie on the pole's side of the root→end line.
                    const Eigen::Vector3f ax = (ne - nr).normalized();
                    const Eigen::Vector3f mp = (nm - nr) - ax * (nm - nr).dot(ax);
                    const Eigen::Vector3f pp = (pole - nr) - ax * (pole - nr).dot(ax);
                    if (mp.norm() > 1e-3f && pp.norm() > 1e-3f)
                        worstPole = std::max(worstPole, std::acos(std::clamp(
                            mp.normalized().dot(pp.normalized()), -1.0f, 1.0f)));
                }
            }
            out << chain_name(c.id) << ": " << N << " solves  end error " << worstErr
                << " m  bone-length drift " << worstLen << " m  end-rotation drift " << worstEndRot
                << " rad  pole error " << worstPole << " rad\n";
            check(worstErr < 1e-3f, std::string(chain_name(c.id)) + ": end error over 1 mm");
            check(worstLen < 1e-3f, std::string(chain_name(c.id)) + ": bone length changed");
            check(worstEndRot < 1e-2f, std::string(chain_name(c.id)) + ": end world rotation not held");
            check(worstPole < 2e-2f, std::string(chain_name(c.id)) + ": pole not honoured");
            check(flips == 0, std::string(chain_name(c.id)) + ": root joint moved");

            // Out of reach: the limb straightens toward the target and reports it.
            const Eigen::Vector3f pr = model.joint_world_pos(c.root);
            const Eigen::Vector3f dir = Eigen::Vector3f(0.3f, 0.5f, c.isLeg ? 0.2f : -0.4f).normalized();
            const SolveResult far = solve_two_bone(model, c, pr + dir * 10.0f);
            const Eigen::Vector3f ne = model.joint_world_pos(c.end);
            check(far.solved && far.clamped, std::string(chain_name(c.id)) + ": far target not clamped");
            check((ne - pr).normalized().dot(dir) > 0.9999f,
                  std::string(chain_name(c.id)) + ": far target not aimed at");
        }
    }
    model.set_height(1.0f);
    out << "\n";

    // --- Default bend direction from the straight rest pose ------------------
    out << "== Default bend from rest (elbows back/down, knees forward) ==\n";
    for (const Chain& c : set.chains) {
        if (!c.valid()) continue;
        model.reset_pose();
        const Eigen::Vector3f pr = model.joint_world_pos(c.root);
        const Eigen::Vector3f pe = model.joint_world_pos(c.end);
        // Pull the end 30% of the way back toward the root: the limb must fold.
        const Eigen::Vector3f target = pr + (pe - pr) * 0.7f;
        solve_two_bone(model, c, target);
        const Eigen::Vector3f nm = model.joint_world_pos(c.mid);
        const Eigen::Vector3f line = (target - pr).normalized();
        const Eigen::Vector3f bend = ((nm - pr) - line * (nm - pr).dot(line)).normalized();
        out << chain_name(c.id) << ": bend direction " << vec_str(bend) << "\n";
        if (c.isLeg) check(bend.x() > 0.5f, std::string(chain_name(c.id)) + ": knee does not bend forward (+X)");
        else check(bend.x() < -0.3f, std::string(chain_name(c.id)) + ": elbow does not bend backward (-X)");
    }
    model.reset_pose();

    // --- Pose batch + snapshot ----------------------------------------------
    out << "\n== Snapshot / restore ==\n";
    {
        const std::vector<float> rest = model.pose_snapshot();
        const Chain& c = set.chains[static_cast<size_t>(ChainId::LEFT_ARM)];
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
