#include "ArmatureModalScreen.hpp"

#include "ArmatureModel.hpp"
#include "ArmatureBake.hpp"
#include "ArmaturePresets.hpp"
#include "../MainProgram.hpp"
#include "../World.hpp"
#include "../WorldUndoManager.hpp"
#include "../CoordSpaceHelper.hpp"
#include "../CanvasComponents/ArmatureCanvasComponent.hpp"
#include "../ResourceManager.hpp"
#include "../DrawingProgram/DrawingProgram.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerManager.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerListItem.hpp"

#include "../GUIStuff/GUIManager.hpp"
#include "../GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "../GUIStuff/Elements/SelectableButton.hpp"
#include "../GUIStuff/ElementHelpers/ColorPickerHelpers.hpp"
#include "../GUIStuff/ElementHelpers/NumberSliderHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextLabelHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextBoxHelpers.hpp"
#include "../GUIStuff/Elements/ScrollArea.hpp"
#include "../GUIStuff/Elements/ImageDisplay.hpp"

#include <Helpers/ConvertVec.hpp>
#include <Helpers/Logger.hpp>

#include <SDL3/SDL_dialog.h>
#include <chrono>

#include <include/core/SkBitmap.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPaint.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkStream.h>
#include <include/core/SkData.h>
#include <include/core/SkPixmap.h>
#include <include/encode/SkPngEncoder.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>

// GL render path is desktop-GL-3.3 + Ganesh only (same guard family as the rest
// of the armature code). Elsewhere render_3d() is a no-op and the view is blank.
#if defined(USE_BACKEND_OPENGL) && !defined(__EMSCRIPTEN__) && \
    !defined(USE_BACKEND_OPENGLES_3_0) && !defined(USE_BACKEND_OPENGL_2_1) && \
    defined(USE_SKIA_BACKEND_GANESH)
#define ARMATURE_MODAL_GL 1
#include <glad/gl3_3.h>
#include <include/gpu/ganesh/GrDirectContext.h>
#endif

using namespace GUIStuff::ElementHelpers;
using GUIStuff::ScrollArea;
using GUIStuff::ImageDisplay;

namespace {
// PHASE9.5 preset thumbnail size (square). Bigger than brush icons (64²) — a
// figure needs the detail; still tiny on disk.
constexpr int THUMB_DIM = 128;

// Encode a top-down RGBA8 buffer (as ArmatureBake produces) to PNG bytes.
std::vector<uint8_t> encode_rgba_png(const std::vector<uint8_t>& rgba, int dim) {
    if (static_cast<int>(rgba.size()) < dim * dim * 4) return {};
    const SkImageInfo info = SkImageInfo::Make(dim, dim, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    const SkPixmap pix(info, rgba.data(), static_cast<size_t>(dim) * 4);
    SkDynamicMemoryWStream stream;
    if (!SkPngEncoder::Encode(&stream, pix, {})) return {};
    auto data = stream.detachAsData();
    if (!data) return {};
    return std::vector<uint8_t>(data->bytes(), data->bytes() + data->size());
}

// The 22-slider shape-key system (ARMATURE-SCHEMA.md §2). Binary sliders blend
// between two opposing morphs (range [-1,1], centre 0); singular sliders drive
// one morph (range [0,1]). Morph names are the actual glb target names.
struct ShapeSlider { const char* group; const char* label; bool binary; const char* left; const char* right; };
const ShapeSlider kShapeSliders[] = {
    {"Body", "Gender", true, "mesh_body_female", "mesh_body_male"},
    {"Body", "Build", true, "mesh_body_thin", "mesh_body_fat"},
    {"Head", "Round Head", false, nullptr, "mesh_head_round"},
    {"Head", "Egg Head", false, nullptr, "mesh_head_egg"},
    {"Head", "Box Head", false, nullptr, "mesh_head_box"},
    {"Head", "Smooth Head", false, nullptr, "mesh_head_smooth"},
    {"Eyes", "Eye Shape", true, "mesh_eyes_almond", "mesh_eyes_monolid"},
    {"Eyes", "Eye Size", true, "mesh_eyes_small", "mesh_eyes_large"},
    {"Eyes", "Eye Tilt", true, "mesh_eyes_tilt_in", "mesh_eyes_tilt_out"},
    {"Eyes", "Eye Depth", true, "mesh_eyes_sunken", "mesh_eyes_bulge"},
    {"Eyes", "Eye Distance", true, "mesh_eyes_together", "mesh_eyes_apart"},
    {"Eyes", "Eye Asymmetry", true, "mesh_eyes_left_down", "mesh_eyes_right_down"},
    {"Nose", "Nose Size", true, "mesh_nose_small", "mesh_nose_wide"},
    {"Nose", "Nose Length", true, "mesh_nose_flat", "mesh_nose_long"},
    {"Nose", "Nose Height", true, "mesh_nose_short", "mesh_nose_tall"},
    {"Mouth", "Upper Lip", true, "mesh_mouth_upper_lip_thin", "mesh_mouth_upper_lip_thick"},
    {"Mouth", "Lower Lip", true, "mesh_mouth_lower_lip_thin", "mesh_mouth_lower_lip_thick"},
    {"Mouth", "Mouth Size", true, "mesh_mouth_narrow", "mesh_mouth_wide"},
    {"Mouth", "Mouth Depth", true, "mesh_mouth_sunken", "mesh_mouth_protrude"},
    {"Expression", "Frown / Smile", true, "mesh_expression_frown", "mesh_expression_smile"},
    {"Expression", "Brows", true, "mesh_expression_brows_down", "mesh_expression_brows_up"},
    {"Expression", "Eyes Open", true, "mesh_expression_eyes_closed", "mesh_expression_eyes_wide"},
};
constexpr int kShapeSliderCount = static_cast<int>(sizeof(kShapeSliders) / sizeof(kShapeSliders[0]));
}  // namespace

void ArmatureModalScreen::apply_shape_sliders() {
    if (!mModel) return;
    std::vector<float> w(mModel->target_count(), 0.0f);
    for (int i = 0; i < kShapeSliderCount && i < static_cast<int>(mShapeSliders.size()); ++i) {
        const ShapeSlider& cfg = kShapeSliders[i];
        const float v = mShapeSliders[i];
        const int ri = cfg.right ? mModel->find_target(cfg.right) : -1;
        if (cfg.binary) {
            const int li = cfg.left ? mModel->find_target(cfg.left) : -1;
            if (li >= 0) w[li] = std::max(0.0f, -v);
            if (ri >= 0) w[ri] = std::max(0.0f, v);
        } else if (ri >= 0) {
            w[ri] = v;
        }
    }
    mModel->set_morph_weights(w);
}

// ---- PHASE9.5 app-level Character / Scene presets ------------------------

void ArmatureModalScreen::save_scene_preset() {
    if (!mModel || mSceneName.empty()) {
        if (mModel) Logger::get().log("USERINFO", "Name the scene before saving.");
        return;
    }
    if (ArmaturePresets::scene_exists(main.conf.configPath, mSceneName)) {
        Logger::get().log("USERINFO",
            "A scene named \"" + mSceneName + "\" already exists — pick a different name.");
        return;
    }
    ArmaturePresets::Scene s;
    s.name = mSceneName;
    s.camYaw = mCamera.yaw; s.camPitch = mCamera.pitch; s.camDist = mCamera.distance;
    s.camTx = mCamera.target.x(); s.camTy = mCamera.target.y(); s.camTz = mCamera.target.z();
    s.fovDeg = mFovDeg; s.ortho = mCamera.ortho;
    s.lightAz = mLight.azimuth; s.lightEl = mLight.elevation; s.lightInt = mLight.intensity;
    s.lightAmb = mLight.ambient; s.lightSky = mLight.sky;
    // Thumbnail = the current model under THIS scene's own view (shows the mood).
    std::optional<std::vector<uint8_t>> thumb;
    std::vector<uint8_t> rgba;
    if (ArmatureBake::render_armature_rgba(*mModel, mCamera.view_proj(1.0f), mLight.travel_dir(),
                                           mLight.ambient, mLight.intensity, mLight.sky, THUMB_DIM, rgba)) {
#ifdef ARMATURE_MODAL_GL
        main.window.ctx->resetContext();
#endif
        auto png = encode_rgba_png(rgba, THUMB_DIM);
        if (!png.empty()) thumb = std::move(png);
    }
    ArmaturePresets::save_scene(main.conf.configPath, s, thumb);
    mSceneName.clear();
    request_redraw();
}

void ArmatureModalScreen::save_pose_preset() {
    if (!mModel) return;
    if (mPoseName.empty()) { Logger::get().log("USERINFO", "Name the pose before saving."); return; }
    if (ArmaturePresets::pose_exists(main.conf.configPath, mPoseName)) {
        Logger::get().log("USERINFO",
            "A pose named \"" + mPoseName + "\" already exists — pick a different name.");
        return;
    }
    ArmaturePresets::Pose p;
    p.name = mPoseName;
    for (int j = 0; j < mModel->joint_count(); ++j) {  // store only non-identity joints
        const Eigen::Quaternionf q = mModel->joint_pose(j);
        if (q.vec().squaredNorm() > 1e-8f) {
            ArmaturePresets::JointPose jp;
            jp.bone = mModel->joint_name(j);
            jp.qx = q.x(); jp.qy = q.y(); jp.qz = q.z(); jp.qw = q.w();
            p.joints.push_back(std::move(jp));
        }
    }
    {
        const Eigen::Vector3f hips = mModel->hips_offset();
        p.hips[0] = hips.x(); p.hips[1] = hips.y(); p.hips[2] = hips.z();
    }
    // Thumbnail = the posed figure under the current view.
    std::optional<std::vector<uint8_t>> thumb;
    std::vector<uint8_t> rgba;
    if (ArmatureBake::render_armature_rgba(*mModel, mCamera.view_proj(1.0f), mLight.travel_dir(),
                                           mLight.ambient, mLight.intensity, mLight.sky, THUMB_DIM, rgba)) {
#ifdef ARMATURE_MODAL_GL
        main.window.ctx->resetContext();
#endif
        auto png = encode_rgba_png(rgba, THUMB_DIM);
        if (!png.empty()) thumb = std::move(png);
    }
    ArmaturePresets::save_pose(main.conf.configPath, p, thumb);
    mPoseName.clear();
    request_redraw();
}

void ArmatureModalScreen::apply_pose_preset(const ArmaturePresets::Pose& p) {
    if (!mModel) return;
    push_pose_undo();
    mModel->begin_pose_batch();
    mModel->reset_pose();
    for (const auto& jp : p.joints) {
        const int j = mModel->find_joint(jp.bone);
        if (j >= 0) mModel->set_joint_pose(j, Eigen::Quaternionf(jp.qw, jp.qx, jp.qy, jp.qz));
    }
    mModel->set_hips_offset(Eigen::Vector3f(p.hips[0], p.hips[1], p.hips[2]));
    mModel->end_pose_batch();
    request_redraw();
}

// --- In-editor pose undo (ARMATURE_IK.md §5.8) ------------------------------

void ArmatureModalScreen::push_pose_undo() {
    if (!mModel || mModel->is_static()) return;
    mPoseUndo.push_back(mModel->pose_snapshot());
    if (mPoseUndo.size() > POSE_UNDO_MAX) mPoseUndo.erase(mPoseUndo.begin());
    mPoseRedo.clear();
}

void ArmatureModalScreen::pose_undo() {
    if (!mModel || mPoseUndo.empty()) return;
    mPoseRedo.push_back(mModel->pose_snapshot());
    mModel->restore_pose(mPoseUndo.back());
    mPoseUndo.pop_back();
    request_redraw();
}

void ArmatureModalScreen::pose_redo() {
    if (!mModel || mPoseRedo.empty()) return;
    mPoseUndo.push_back(mModel->pose_snapshot());
    mModel->restore_pose(mPoseRedo.back());
    mPoseRedo.pop_back();
    request_redraw();
}

void ArmatureModalScreen::mirror_pose(Armature::IK::MirrorMode mode) {
    if (!mModel || mModel->is_static()) return;
    push_pose_undo();
    Armature::IK::mirror_pose(*mModel, mode);
    request_redraw();
}

void ArmatureModalScreen::apply_scene_preset(const ArmaturePresets::Scene& s) {
    mCamera.yaw = s.camYaw; mCamera.pitch = s.camPitch; mCamera.distance = s.camDist;
    mCamera.target = Eigen::Vector3f(s.camTx, s.camTy, s.camTz);
    mFovDeg = s.fovDeg; mCamera.fovY = mFovDeg * 0.01745329252f; mCamera.ortho = s.ortho;
    mLight.azimuth = s.lightAz; mLight.elevation = s.lightEl; mLight.intensity = s.lightInt;
    mLight.ambient = s.lightAmb; mLight.sky = s.lightSky;
    mFramed = true;  // explicit view; don't auto-reframe
    request_redraw();
}

void ArmatureModalScreen::save_character_preset() {
    if (!mModel) return;
    if (mCharName.empty()) { Logger::get().log("USERINFO", "Name the character before saving."); return; }
    if (ArmaturePresets::character_exists(main.conf.configPath, mCharName)) {
        Logger::get().log("USERINFO",
            "A character named \"" + mCharName + "\" already exists — pick a different name.");
        return;
    }
    ArmaturePresets::Character c;
    c.name = mCharName;
    c.height = mHeight;
    for (int i = 0; i < mModel->material_count(); ++i) {
        const auto col = mModel->material_color(i);
        c.materialColors.push_back({mModel->material_name(i), col[0], col[1], col[2], col[3]});
    }
    c.shapeSliders = mShapeSliders;
    // Thumbnail = the figure (current look) under a neutral 3/4 view + default light,
    // so character thumbs are comparable regardless of the editor's live camera.
    std::optional<std::vector<uint8_t>> thumb;
    Armature::OrbitCamera tcam;
    tcam.frame_bounds(mModel->bounds_min(), mModel->bounds_max());
    tcam.yaw = 0.5f; tcam.pitch = 0.12f;
    Armature::Lighting tlight;
    std::vector<uint8_t> rgba;
    if (ArmatureBake::render_armature_rgba(*mModel, tcam.view_proj(1.0f), tlight.travel_dir(),
                                           tlight.ambient, tlight.intensity, tlight.sky, THUMB_DIM, rgba)) {
#ifdef ARMATURE_MODAL_GL
        main.window.ctx->resetContext();
#endif
        auto png = encode_rgba_png(rgba, THUMB_DIM);
        if (!png.empty()) thumb = std::move(png);
    }
    ArmaturePresets::save_character(main.conf.configPath, c, thumb);
    mCharName.clear();
    request_redraw();
}

void ArmatureModalScreen::apply_character_preset(const ArmaturePresets::Character& c) {
    if (!mModel) return;
    mHeight = c.height;
    mModel->set_height(mHeight);
    mModel->reset_material_colors();
    for (const auto& mc : c.materialColors)
        for (int i = 0; i < mModel->material_count(); ++i)
            if (mModel->material_name(i) == mc.material) {
                mModel->set_material_color(i, mc.r, mc.g, mc.b, mc.a);
                break;
            }
    mMatColors.clear();
    for (int i = 0; i < mModel->material_count(); ++i) {
        const auto col = mModel->material_color(i);
        mMatColors.emplace_back(col[0], col[1], col[2], col[3]);
    }
    mShapeSliders.assign(kShapeSliderCount, 0.0f);
    for (int i = 0; i < kShapeSliderCount && i < static_cast<int>(c.shapeSliders.size()); ++i)
        mShapeSliders[i] = c.shapeSliders[i];
    apply_shape_sliders();
    request_redraw();
}

ArmatureModalScreen::ArmatureModalScreen(MainProgram& m, std::unique_ptr<Screen> prev,
                                         DrawingProgram* editDrawP,
                                         CanvasComponentContainer::ObjInfo* editTarget)
    : Screen(m), mPrev(std::move(prev)), mEditDrawP(editDrawP), mEditTarget(editTarget) {
    if (!mEditTarget) return;
    auto& editComp = static_cast<ArmatureCanvasComponent&>(mEditTarget->obj->get_comp());
    const auto& d = editComp.d;
    // Pick the model. An embedded external model ({} != id) is loaded + GL-uploaded
    // here and owned by the modal; otherwise we borrow the shared default rig.
    if (!(d.modelResourceId == NetworkingObjects::NetObjID{})) {
        mBundledDefault = false;
        auto ref = main.world->netObjMan.get_obj_temporary_ref_from_id<ResourceData>(d.modelResourceId);
        if (ref && ref->data && !ref->data->empty()) {
            auto owned = std::make_unique<Armature::ArmatureModel>();
            std::string err;
            if (owned->load_from_memory(ref->data->data(), ref->data->size(), err,
                                        editComp.zUpToYUpHint) &&
                owned->upload_gl(err)) {
                mOwnedModel = std::move(owned);
                mModel = mOwnedModel.get();
                // A re-export of our rig uses the same bone names → same limits.
                Armature::IK::load_bundled_limits(*mModel);
            } else {
                Logger::get().log("USERINFO", "Armature: embedded model failed to load: " + err);
            }
        }
    }
    if (!mModel) mModel = Armature::default_model();
    if (!mModel) return;
    if (mModel->is_static()) mTab = 0;  // static models have no Pose/Body tabs
    // Seed the camera (frame_bounds first for a sane near/far fit, then override).
    mCamera.frame_bounds(mModel->bounds_min(), mModel->bounds_max());
    mCamera.yaw = d.camYaw;
    mCamera.pitch = d.camPitch;
    mCamera.distance = d.camDist;
    mCamera.target = Eigen::Vector3f(d.camTx, d.camTy, d.camTz);
    mFovDeg = d.fovDeg;
    mCamera.fovY = mFovDeg * 0.01745329252f;
    mCamera.ortho = d.ortho;
    mFramed = true;
    // Seed the light.
    mLight.azimuth = d.lightAz;
    mLight.elevation = d.lightEl;
    mLight.intensity = d.lightInt;
    mLight.ambient = d.lightAmb;
    mLight.sky = d.lightSky;
    // Seed the pose onto the shared model.
    mModel->reset_pose();
    for (const auto& pe : d.pose) {
        const int j = mModel->find_joint(pe.bone);
        if (j >= 0) mModel->set_joint_pose(j, Eigen::Quaternionf(pe.qw, pe.qx, pe.qy, pe.qz));
    }
    mModel->set_hips_offset(Eigen::Vector3f(d.hipsX, d.hipsY, d.hipsZ));
    mModel->set_limits_enabled(mLimitsOn);   // the default rig is a shared singleton
    // Seed customization.
    mHeight = d.height;
    mModel->set_height(mHeight);
    // Material colors: reset to glb defaults, apply saved overrides, then mirror
    // the model's live colors into the editable swatches.
    mModel->reset_material_colors();
    for (const auto& mc : d.materialColors) {
        for (int i = 0; i < mModel->material_count(); ++i)
            if (mModel->material_name(i) == mc.material) {
                mModel->set_material_color(i, mc.r, mc.g, mc.b, mc.a);
                break;
            }
    }
    mMatColors.clear();
    for (int i = 0; i < mModel->material_count(); ++i) {
        const auto c = mModel->material_color(i);
        mMatColors.emplace_back(c[0], c[1], c[2], c[3]);
    }
    // Shape keys: seed slider values from d, then push the morph weights.
    mShapeSliders.assign(kShapeSliderCount, 0.0f);
    for (int i = 0; i < kShapeSliderCount && i < static_cast<int>(d.shapeSliders.size()); ++i)
        mShapeSliders[i] = d.shapeSliders[i];
    apply_shape_sliders();
}

ArmatureModalScreen::~ArmatureModalScreen() { destroy_fbo(); }

void ArmatureModalScreen::request_redraw() {
    mDirty = true;
    main.g.gui.io.redrawSurface = true;
}

void ArmatureModalScreen::view_rect(float& x, float& y, float& size) const {
    const float w = static_cast<float>(main.window.size.x());
    const float h = static_cast<float>(main.window.size.y());
    const float scale = main.g.final_gui_scale();
    const float panelPx = PANEL_W * scale;   // left controls strip
    const float topPx = TOP_BAR_H * scale;   // top tab bar
    const float availW = w - panelPx, availH = h - topPx;
    size = std::max(1.0f, std::min(availW, availH));
    x = panelPx + (availW - size) * 0.5f;
    y = topPx + (availH - size) * 0.5f;
}

// Project a render-space point to device pixels within the view rect.
bool ArmatureModalScreen::project_point(const Eigen::Vector3f& p, float& sx, float& sy) const {
    const Eigen::Vector4f clip = mCamera.view_proj(1.0f) * Eigen::Vector4f(p.x(), p.y(), p.z(), 1.0f);
    if (clip.w() <= 1e-5f) return false;  // behind the camera
    const Eigen::Vector3f ndc = clip.head<3>() / clip.w();
    float rx, ry, rs;
    view_rect(rx, ry, rs);
    sx = rx + (ndc.x() * 0.5f + 0.5f) * rs;
    sy = ry + (1.0f - (ndc.y() * 0.5f + 0.5f)) * rs;  // GL ndc up → screen down
    return true;
}

bool ArmatureModalScreen::project_joint(int jointIndex, float& sx, float& sy) const {
    if (!mModel) return false;
    return project_point(mModel->joint_world_pos(jointIndex), sx, sy);
}

// Inverse of project_point on a fixed depth plane: a constant NDC z is a plane
// parallel to the view plane (perspective and ortho alike), so a drag moves the
// grabbed joint sideways/up-down as seen, never toward or away from the camera.
bool ArmatureModalScreen::unproject_at_depth(float sx, float sy, float ndcZ,
                                             Eigen::Vector3f& out) const {
    float rx, ry, rs;
    view_rect(rx, ry, rs);
    const Eigen::Vector4f ndc((sx - rx) / rs * 2.0f - 1.0f,
                              1.0f - (sy - ry) / rs * 2.0f, ndcZ, 1.0f);
    const Eigen::Vector4f w = mCamera.view_proj(1.0f).inverse() * ndc;
    if (std::abs(w.w()) < 1e-8f) return false;
    out = w.head<3>() / w.w();
    return out.allFinite();
}

const Armature::IK::ChainSet& ArmatureModalScreen::ik_chains() {
    if (mIkChainsModel != mModel) {
        mIkChainsModel = mModel;
        mIkChains = (mModel && !mModel->is_static()) ? Armature::IK::resolve_chains(*mModel)
                                                      : Armature::IK::ChainSet{};
    }
    return mIkChains;
}

float ArmatureModalScreen::gizmo_radius() const { return 46.0f * main.g.final_gui_scale(); }

// Fixed screen-space dot positions around the selected joint: X top, Y lower-
// left, Z lower-right. Each is a grab handle to rotate about that local axis.
bool ArmatureModalScreen::axis_dot_screen(int axis, float& sx, float& sy) const {
    if (mSelectedJoint < 0 || axis < 0 || axis > 2) return false;
    float cx, cy;
    if (!project_joint(mSelectedJoint, cx, cy)) return false;
    static const float deg[3] = {-90.0f, 150.0f, 30.0f};
    const float a = deg[axis] * 3.14159265f / 180.0f;
    const float R = gizmo_radius();
    sx = cx + R * std::cos(a);
    sy = cy + R * std::sin(a);
    return true;
}

int ArmatureModalScreen::pick_joint(float mouseX, float mouseY) const {
    if (!mModel) return -1;
    const float thresh = 13.0f * main.g.final_gui_scale();
    const float t2 = thresh * thresh;
    int best = -1;
    float bestD2 = t2;
    for (int j : mModel->pickable_joints()) {
        float sx, sy;
        if (!project_joint(j, sx, sy)) continue;
        const float dx = sx - mouseX, dy = sy - mouseY;
        const float d2 = dx * dx + dy * dy;
        if (d2 <= bestD2) { bestD2 = d2; best = j; }
    }
    return best;
}

// --- Pose from image ---------------------------------------------------------

namespace {
const SDL_DialogFileFilter kPhotoFilters[] = {{"Image", "png;jpg;jpeg;webp;bmp"}, {"Any File", "*"}};

// May run on any thread, possibly after the editor closed: touch only the box.
void SDLCALL photo_dialog_callback(void* userData, const char* const* fileList, int /*filter*/) {
    auto* boxPtr = static_cast<std::shared_ptr<ArmatureModalScreen::PhotoPick>*>(userData);
    if (fileList && *fileList) {
        std::lock_guard<std::mutex> lock((*boxPtr)->mutex);
        const std::string s(*fileList);   // SDL gives UTF-8
        (*boxPtr)->path = std::filesystem::path(std::u8string(s.begin(), s.end()));
        (*boxPtr)->ready = true;
    }
    delete boxPtr;
}
}  // namespace

void ArmatureModalScreen::set_photo_status(const std::string& text) {
    if (mPhotoStatus == text) return;
    mPhotoStatus = text;
    main.g.gui.set_to_layout();
}

void ArmatureModalScreen::pose_from_image_clicked() {
    if (mPhotoState != PhotoState::IDLE || !mModel || mModel->is_static()) return;
    set_photo_status("");
    SDL_ShowOpenFileDialog(photo_dialog_callback, new std::shared_ptr<PhotoPick>(mPhotoPick),
                           main.window.sdlWindow, kPhotoFilters, 2, nullptr, false);
}

void ArmatureModalScreen::start_photo_detect() {
    mPhotoState = PhotoState::DETECTING;
    set_photo_status("Finding the figure...");
    mPhotoJob = std::async(std::launch::async,
        [bin = mPoseHelper->binary_path(), out = mPoseHelper->new_result_path(), img = mPhotoImage] {
            return Armature::PoseHelper::detect(bin, out, img);
        });
}

void ArmatureModalScreen::poll_photo_pose() {
    if (mPhotoState == PhotoState::IDLE) {
        std::filesystem::path picked;
        {
            std::lock_guard<std::mutex> lock(mPhotoPick->mutex);
            if (!mPhotoPick->ready) return;
            mPhotoPick->ready = false;
            picked = std::move(mPhotoPick->path);
        }
        if (!mModel || mModel->is_static()) return;
        mPhotoImage = std::move(picked);
        if (!mPoseHelper) mPoseHelper = std::make_unique<Armature::PoseHelper>(main.conf.configPath);
        if (mPoseHelper->probe() == Armature::PoseHelper::State::READY) {
            start_photo_detect();
        } else if (mPoseHelper->start_install()) {
            mPhotoState = PhotoState::INSTALLING;
            set_photo_status("Downloading the pose helper (one time)... 0%");
        } else {
            set_photo_status(mPoseHelper->last_error());
        }
        return;
    }

    if (mPhotoState == PhotoState::INSTALLING) {
        using PH = Armature::PoseHelper;
        mPoseHelper->poll_install();
        if (mPoseHelper->state() == PH::State::READY) {
            start_photo_detect();
        } else if (mPoseHelper->state() == PH::State::INSTALL_FAILED) {
            mPhotoState = PhotoState::IDLE;
            set_photo_status(mPoseHelper->last_error());
        } else if (mPoseHelper->stage() == PH::Stage::EXTRACTING) {
            set_photo_status("Setting up the pose helper...");
        } else {
            const int pct = static_cast<int>(mPoseHelper->progress() / 0.8f * 100.0f);
            set_photo_status("Downloading the pose helper (one time)... " + std::to_string(pct) + "%");
        }
        return;
    }

    // DETECTING
    if (!mPhotoJob.valid()) { mPhotoState = PhotoState::IDLE; return; }
    if (mPhotoJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const Armature::PoseHelper::Detection det = mPhotoJob.get();
    mPhotoState = PhotoState::IDLE;
    using DS = Armature::PoseHelper::Detection::Status;
    if (det.status == DS::NO_FIGURE) {
        set_photo_status("No figure found. Photos of one clearly visible person work best.");
        return;
    }
    if (det.status != DS::OK || !mModel || mModel->is_static()) {
        set_photo_status(det.error.empty() ? "Could not pose from that image." : det.error);
        return;
    }
    push_pose_undo();
    Armature::IK::RetargetOptions opts;
    opts.applyLimits = mLimitsOn;
    const Armature::IK::RetargetResult rr = Armature::IK::solve_from_positions(*mModel, det.targets, opts);
    request_redraw();
    set_photo_status(rr.groups >= 9 ? "Posed from image."
                                    : "Posed from image (parts of the figure were not visible).");
}

void ArmatureModalScreen::update() {
    poll_photo_pose();
    if (mWantExit && !mExitQueued) {
        mExitQueued = true;
        // Deferred screen swap: return the screen we replaced; `self` (this modal)
        // is destroyed after the swap. World is owned by MainProgram → canvas intact.
        main.set_screen([this](std::unique_ptr<Screen> /*self*/) {
            return std::move(mPrev);
        });
    }
}

void ArmatureModalScreen::input_global_back_button_callback() { mWantExit = true; }

void ArmatureModalScreen::input_key_callback(const InputManager::KeyCallbackArgs& k) {
    if (!k.down) return;
    if (k.key == InputManager::KEY_GENERIC_ESCAPE) mWantExit = true;
    else if (k.key == InputManager::KEY_UNDO) pose_undo();
    else if (k.key == InputManager::KEY_REDO) pose_redo();
}

void ArmatureModalScreen::input_mouse_button_callback(const InputManager::MouseButtonCallbackArgs& b) {
    using MB = InputManager::MouseButton;
    if (!b.down) {
        mOrbiting = mPanning = mZooming = mJointRotating = false;
        mActiveAxis = -1;
        mIkChain = -1;
        mIkHips = false;
        // One undo step per drag, and only if the drag changed the pose.
        if (!mDragStartPose.empty() && mModel) {
            if (mModel->pose_snapshot() != mDragStartPose) {
                mPoseUndo.push_back(std::move(mDragStartPose));
                if (mPoseUndo.size() > POSE_UNDO_MAX) mPoseUndo.erase(mPoseUndo.begin());
                mPoseRedo.clear();
            }
        }
        mDragStartPose.clear();
        return;
    }
    // Only orbit/pose when the press is inside the 3D viewport square. This blocks
    // the top bar, the controls panel, AND scroll-area content (which cursor_-
    // obstructed misses, since clipped children aren't in the hover-test list).
    if (main.g.gui.cursor_obstructed()) return;
    {
        float rx, ry, rs;
        view_rect(rx, ry, rs);
        if (b.pos.x() < rx || b.pos.x() > rx + rs || b.pos.y() < ry || b.pos.y() > ry + rs)
            return;
    }
    const bool shift = main.input.key(InputManager::KEY_GENERIC_LSHIFT).held;
    if (b.button == MB::LEFT && !shift && mModel && !mModel->is_static())
        mDragStartPose = mModel->pose_snapshot();
    if (b.button == MB::LEFT && !shift) {
        // 1) An axis gizmo dot of the current selection → rotate that axis.
        if (mSelectedJoint >= 0) {
            const float thr = 12.0f * main.g.final_gui_scale();
            int axis = -1;
            float best = thr * thr;
            for (int a = 0; a < 3; ++a) {
                float dx, dy;
                if (!axis_dot_screen(a, dx, dy)) continue;
                const float d2 = (dx - b.pos.x()) * (dx - b.pos.x()) + (dy - b.pos.y()) * (dy - b.pos.y());
                if (d2 <= best) { best = d2; axis = a; }
            }
            if (axis >= 0) {
                mActiveAxis = axis;
                mJointRotating = true;
                float cx, cy;
                project_joint(mSelectedJoint, cx, cy);
                mDragLastVec = Eigen::Vector2f(b.pos.x() - cx, b.pos.y() - cy);
                request_redraw();
                return;
            }
        }
        // 2) A joint dot → select it; 3) empty space → the active camera tool
        //    (orbit deselects; pan/zoom leave the selection alone).
        const int hit = pick_joint(b.pos.x(), b.pos.y());
        if (hit >= 0) {
            mSelectedJoint = hit;
            mActiveAxis = -1;
            // Move tool: a limb end (hand/foot) starts an IK drag, a limb hinge
            // (elbow/knee) a swivel. Any other joint is just selected, so the
            // rotate gizmo still poses the spine, head and fingers.
            if (mPoseTool == PoseTool::MOVE && mModel) {
                const auto& set = ik_chains();
                const Armature::IK::Chain* c = set.chain_for_end(hit);
                const bool swivel = (c == nullptr);
                if (!c) c = set.chain_for_mid(hit);
                const bool hips = (hit == mModel->hips_joint());
                float jx, jy;
                if ((c || hips) && project_joint(hit, jx, jy)) {
                    const Eigen::Vector4f clip = mCamera.view_proj(1.0f) *
                        mModel->joint_world_pos(hit).homogeneous();
                    if (clip.w() > 1e-5f) {
                        mIkNdcZ = clip.z() / clip.w();
                        mIkGrabOffset = Eigen::Vector2f(b.pos.x() - jx, b.pos.y() - jy);
                        if (hips) {
                            // Pelvis: move it, keeping both feet where they are now.
                            mIkHips = true;
                            mPlantedFeet = Armature::IK::capture_feet(*mModel, set);
                        } else {
                            mIkChain = static_cast<int>(c - set.chains.data());
                            mIkSwivel = swivel;
                        }
                    }
                }
            }
            request_redraw();
        }
        else if (mCamTool == CamTool::PAN) { mPanning = true; }
        else if (mCamTool == CamTool::ZOOM) { mZooming = true; }
        else { mSelectedJoint = -1; mActiveAxis = -1; mOrbiting = true; request_redraw(); }
    } else if (b.button == MB::LEFT && shift) {
        mPanning = true;
    } else if (b.button == MB::MIDDLE) {
        mPanning = true;
    }
}

void ArmatureModalScreen::input_mouse_motion_callback(const InputManager::MouseMotionCallbackArgs& m) {
    if (mJointRotating && mModel && mSelectedJoint >= 0 && mActiveAxis >= 0) {
        // Rotate about the joint's local axis `mActiveAxis` by the angle the
        // cursor sweeps around the joint's screen centre. Sign follows whether
        // the axis points toward the camera, so the on-screen motion matches.
        float cx, cy;
        if (project_joint(mSelectedJoint, cx, cy)) {
            const Eigen::Vector2f cur(m.pos.x() - cx, m.pos.y() - cy);
            const Eigen::Vector2f last = mDragLastVec;
            const float angle = std::atan2(last.x() * cur.y() - last.y() * cur.x(), last.dot(cur));
            const Eigen::Matrix3f r = mModel->joint_world_matrix(mSelectedJoint).block<3, 3>(0, 0);
            const Eigen::Vector3f axisWorld = r.col(mActiveAxis).normalized();
            const Eigen::Vector3f fwd = (mCamera.target - mCamera.eye()).normalized();
            const float sgn = (axisWorld.dot(fwd) < 0.0f) ? 1.0f : -1.0f;
            Eigen::Vector3f unit = Eigen::Vector3f::Zero();
            unit[mActiveAxis] = 1.0f;  // local axis
            mModel->rotate_joint(mSelectedJoint,
                                 Eigen::Quaternionf(Eigen::AngleAxisf(angle * sgn, unit)));
            mDragLastVec = cur;
            request_redraw();
        }
    } else if (mIkHips && mModel) {
        Eigen::Vector3f p;
        if (unproject_at_depth(m.pos.x() - mIkGrabOffset.x(), m.pos.y() - mIkGrabOffset.y(),
                               mIkNdcZ, p)) {
            Armature::IK::move_hips(*mModel, ik_chains(), p, mPlantedFeet);
            request_redraw();
        }
    } else if (mIkChain >= 0 && mModel) {
        // IK drag: the cursor (less the grab offset) on the joint's depth plane is
        // where the grabbed joint should be.
        const Armature::IK::Chain& c = ik_chains().chains[static_cast<size_t>(mIkChain)];
        Eigen::Vector3f p;
        if (c.valid() && unproject_at_depth(m.pos.x() - mIkGrabOffset.x(),
                                            m.pos.y() - mIkGrabOffset.y(), mIkNdcZ, p)) {
            if (mIkSwivel) {
                // Hold the end where it is; aim the hinge at the cursor.
                const Eigen::Vector3f endPos = mModel->joint_world_pos(c.end);
                Armature::IK::solve_two_bone(*mModel, c, endPos, &p);
            } else {
                Armature::IK::solve_two_bone(*mModel, c, p);
            }
            request_redraw();
        }
    } else if (mOrbiting) {
        mCamera.orbit(-m.move.x() * 0.01f, -m.move.y() * 0.01f);
        request_redraw();
    } else if (mPanning) {
        const int side = std::max(1, std::min(main.window.size.x(), main.window.size.y()));
        mCamera.pan(m.move.x(), m.move.y(), mCamera.world_per_pixel(side));
        request_redraw();
    } else if (mZooming) {
        // Drag up → zoom in, down → out (matches the wheel; ~per-pixel dolly).
        mCamera.dolly(std::pow(0.99f, -m.move.y()));
        request_redraw();
    }
}

void ArmatureModalScreen::input_mouse_wheel_callback(const InputManager::MouseWheelCallbackArgs& w) {
    if (main.g.gui.cursor_obstructed()) return;  // let the panel scroll/handle it
    const float ticks = (w.amount.y() != 0.0f) ? w.amount.y() : static_cast<float>(w.tickAmount.y());
    if (ticks == 0.0f) return;
    mCamera.dolly(std::pow(0.88f, ticks));  // wheel up → zoom in
    request_redraw();
}

void ArmatureModalScreen::gui_layout_run() {
    auto& gui = main.g.gui;
    // backColor1 panel + text_label's frontColor1 text is the toolbar's readable
    // combo. convert_vec4 handles the SkColor4f→Clay_Color mapping (0..1 here).
    const Clay_Color panelBg = convert_vec4<Clay_Color>(gui.io.theme->backColor1);
    const std::function<void()> markDirty = [this] { request_redraw(); };

    // PHASE9.5 preset tile: thumbnail (when a sidecar exists) + name (click =
    // apply) + an X (delete). Shared by the Character and Scene tabs.
    auto preset_tile = [&](int64_t tileId, const std::string& name, const std::string& thumbPath,
                           const std::function<void()>& onApply, const std::function<void()>& onDelete) {
        gui.new_id(tileId, [&] {
            CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                     .childGap = 4,
                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT}}) {
                if (!thumbPath.empty()) {
                    CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_FIXED(40),
                                                        .height = CLAY_SIZING_FIXED(40)}}}) {
                        gui.element<ImageDisplay>("thumb", ImageDisplay::Data{.imgPath = thumbPath, .radius = 4.0f});
                    }
                }
                CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0)}}}) {
                    text_button(gui, "name", name, {.wide = true, .onClick = onApply});
                }
                text_button(gui, "del", "X", {.onClick = onDelete});
            }
        });
    };

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
    }) {
        // ---- top tab bar: category buttons + Bake/Close ----
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIXED(TOP_BAR_H)},
                .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                .childGap = gui.io.theme->childGap1,
                .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
            },
            .backgroundColor = panelBg,
        }) {
            auto tab = [&](const char* id, std::string_view label, int t) {
                text_button(gui, id, label,
                            {.isSelected = (mTab == t),
                             .onClick = [this, t] { mTab = t; request_redraw(); }});
            };
            // Pose needs a skinned model; Body (height + the default rig's 22-slider
            // shape config) only makes sense for the bundled default. Static/loaded
            // models fall back to Camera/Light/Materials/Lens.
            const bool poseable = mModel && !mModel->is_static();
            if (mTab == 2 && !poseable) mTab = 0;
            if ((mTab == 3 || mTab == 5) && !mBundledDefault) mTab = 0;  // Body + Character
            tab("arm tab camera", "Camera", 0);
            tab("arm tab light", "Light", 1);
            if (poseable) tab("arm tab pose", "Pose", 2);
            if (mBundledDefault) tab("arm tab body", "Body", 3);
            tab("arm tab materials", "Materials", 4);
            // PHASE9.5 — app-level presets. Character is bundled-rig only (D2);
            // Scene (camera+light+lens) is model-agnostic, always available.
            if (mBundledDefault) tab("arm tab character", "Character", 5);
            tab("arm tab scene", "Scene", 6);
            CLAY_AUTO_ID({ .layout = { .sizing = {.width = CLAY_SIZING_GROW(0)} } }) {}  // spacer
            if (mEditTarget)
                text_button(gui, "armature bake", "Bake", {.onClick = [this] { do_bake(); }});
            text_button(gui, "armature close", "Close", {.onClick = [this] { mWantExit = true; }});
        }

        // ---- body: left controls panel (active tab) + 3D view shows through ----
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
            },
        }) {
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIXED(PANEL_W), .height = CLAY_SIZING_GROW(0)},
                    .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                    .childGap = gui.io.theme->childGap1,
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                },
                .backgroundColor = panelBg,
            }) {
                if (mTab == 0) {  // Camera
                    // Drag-tool selector (mirrors the canvas toolbar's pan/zoom
                    // icons). Orbit is the default; pan/zoom match hand.svg/zoom.svg.
                    auto camToolBtn = [&](const char* id, const char* svg, CamTool t) {
                        svg_icon_button(gui, id, svg, {
                            .drawType = GUIStuff::SelectableButton::DrawType::TRANSPARENT_ALL,
                            .isSelected = (mCamTool == t),
                            .onClick = [this, t] { mCamTool = t; request_redraw(); }});
                    };
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = {.width = CLAY_SIZING_GROW(0)},
                            .childGap = gui.io.theme->childGap1,
                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        },
                    }) {
                        camToolBtn("arm cam orbit", "data/icons/RemixIcon/refresh-line.svg", CamTool::ORBIT);
                        camToolBtn("arm cam pan", "data/icons/hand.svg", CamTool::PAN);
                        camToolBtn("arm cam zoom", "data/icons/zoom.svg", CamTool::ZOOM);
                    }
                    text_label(gui, mCamTool == CamTool::PAN ? "Drag: pan"
                                  : mCamTool == CamTool::ZOOM ? "Drag: zoom" : "Drag: orbit");
                    text_label(gui, "Shift+drag pan • wheel zoom");
                    // Lens: FOV (perspective distortion) + an orthographic toggle.
                    slider_scalar_field<float>(gui, "armature fov", "Field of View",
                        &mFovDeg, 10.0f, 100.0f, {.onEdit = [this] {
                            mCamera.fovY = mFovDeg * 0.01745329252f;  // deg→rad
                            request_redraw();
                        }});
                    text_button(gui, "armature ortho",
                                mCamera.ortho ? "Lens: Orthographic" : "Lens: Perspective",
                                {.isSelected = mCamera.ortho, .wide = true, .onClick = [this] {
                                    mCamera.ortho = !mCamera.ortho; request_redraw();
                                }});
                    text_button(gui, "armature reset view", "Reset View",
                                {.wide = true, .onClick = [this] { mFramed = false; request_redraw(); }});
                } else if (mTab == 1) {  // Light
                    slider_scalar_field<float>(gui, "light azimuth", "Azimuth",
                                               &mLight.azimuth, -3.1416f, 3.1416f, {.onEdit = markDirty});
                    slider_scalar_field<float>(gui, "light elevation", "Elevation",
                                               &mLight.elevation, -1.5f, 1.5f, {.onEdit = markDirty});
                    slider_scalar_field<float>(gui, "light intensity", "Intensity",
                                               &mLight.intensity, 0.0f, 2.0f, {.onEdit = markDirty});
                    slider_scalar_field<float>(gui, "light ambient", "Ambient",
                                               &mLight.ambient, 0.0f, 1.0f, {.onEdit = markDirty});
                } else if (mTab == 2) {  // Pose
                    // Pose tool (ARMATURE_IK.md M2): Rotate = the per-axis gizmo;
                    // Move = drag hands/feet with IK, elbows/knees to swivel.
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = {.width = CLAY_SIZING_GROW(0)},
                            .childGap = gui.io.theme->childGap1,
                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        },
                    }) {
                        text_button(gui, "arm pose tool rotate", "Rotate",
                                    {.isSelected = (mPoseTool == PoseTool::ROTATE), .wide = true,
                                     .onClick = [this] { mPoseTool = PoseTool::ROTATE; mIkChain = -1; request_redraw(); }});
                        text_button(gui, "arm pose tool move", "Move (IK)",
                                    {.isSelected = (mPoseTool == PoseTool::MOVE), .wide = true,
                                     .onClick = [this] { mPoseTool = PoseTool::MOVE; request_redraw(); }});
                    }
                    text_label(gui, (mModel && mSelectedJoint >= 0)
                                        ? ("Selected: " + mModel->joint_name(mSelectedJoint))
                                        : std::string("Grab a joint dot in the view,"));
                    if (mPoseTool == PoseTool::MOVE) {
                        text_label(gui, "Drag a hand or foot to move it.");
                        text_label(gui, "Drag an elbow or knee to swivel.");
                        text_label(gui, "Drag the hips: feet stay planted.");
                    } else {
                        text_label(gui, "then a colored axis ring to rotate.");
                    }
                    auto row = [&](const std::function<void()>& content) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0)},
                                .childGap = gui.io.theme->childGap1,
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                            },
                        }) { content(); }
                    };
                    // Pose undo (also on the app's Undo/Redo keys while the editor is open).
                    row([&] {
                        text_button(gui, "arm pose undo", "Undo",
                                    {.wide = true, .onClick = [this] { pose_undo(); }});
                        text_button(gui, "arm pose redo", "Redo",
                                    {.wide = true, .onClick = [this] { pose_redo(); }});
                    });
                    // Mirror: copy one side onto the other, or swap the whole pose.
                    text_label(gui, "Mirror (figure's left / right):");
                    row([&] {
                        using MM = Armature::IK::MirrorMode;
                        text_button(gui, "arm mirror l2r", "L > R",
                                    {.wide = true, .onClick = [this] { mirror_pose(MM::LEFT_TO_RIGHT); }});
                        text_button(gui, "arm mirror r2l", "R > L",
                                    {.wide = true, .onClick = [this] { mirror_pose(MM::RIGHT_TO_LEFT); }});
                        text_button(gui, "arm mirror flip", "Flip",
                                    {.wide = true, .onClick = [this] { mirror_pose(MM::FLIP); }});
                    });
                    text_button(gui, "armature limits",
                                mLimitsOn ? "Joint limits: On" : "Joint limits: Off",
                                {.isSelected = mLimitsOn, .wide = true, .onClick = [this] {
                                    mLimitsOn = !mLimitsOn;
                                    if (mModel) mModel->set_limits_enabled(mLimitsOn);
                                    request_redraw();
                                }});
                    text_button(gui, "armature reset pose", "Reset Pose",
                                {.wide = true, .onClick = [this] {
                                    if (mModel) { push_pose_undo(); mModel->reset_pose(); request_redraw(); }
                                }});
                    // Pose from a photo (ARMATURE_PHOTO_POSE.md). Undo restores the old pose.
                    text_button(gui, "armature pose from image",
                                mPhotoState == PhotoState::IDLE ? "Pose from Image..." : "Working...",
                                {.wide = true, .onClick = [this] { pose_from_image_clicked(); }});
                    if (!mPhotoStatus.empty()) text_label(gui, mPhotoStatus);
                    // PHASE9.5 — save/load named poses (app-level, by bone name).
                    text_label(gui, "Pose presets:");
                    input_text_field(gui, "pose name", "Name", &mPoseName, {.emptyText = "Pose name"});
                    text_button(gui, "save pose", "Save Pose",
                                {.wide = true, .onClick = [this] { save_pose_preset(); }});
                    gui.clipping_element<ScrollArea>("pose scroll", ScrollArea::Options{
                        .scrollVertical = true,
                        .clipVertical = true,
                        .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                        .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                            CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                                     .childGap = gui.io.theme->childGap1,
                                                     .layoutDirection = CLAY_TOP_TO_BOTTOM}}) {
                                auto poses = ArmaturePresets::scan_poses(main.conf.configPath);
                                if (poses.empty()) text_label(gui, "No saved poses yet.");
                                for (auto& po : poses) {
                                    const int64_t tid = 7000 + static_cast<int64_t>(
                                        std::hash<std::string>{}(po.name) & 0x7fffffff);
                                    ArmaturePresets::Pose pp = po;   // value-copy for the capture
                                    const std::string nm = po.name;
                                    preset_tile(tid, po.name, po.thumbPath,
                                        [this, pp] { apply_pose_preset(pp); },
                                        [this, nm] { ArmaturePresets::remove_pose(main.conf.configPath, nm);
                                                     request_redraw(); });
                                }
                            }
                        }});
                } else if (mTab == 3) {  // Body — height + shape keys (scrollable)
                    gui.clipping_element<ScrollArea>("armature body scroll", ScrollArea::Options{
                        .scrollVertical = true,
                        .clipVertical = true,
                        .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                        .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                            CLAY_AUTO_ID({
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                    .childGap = gui.io.theme->childGap1,
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                },
                            }) {
                                slider_scalar_field<float>(gui, "armature height", "Height",
                                    &mHeight, 0.7f, 1.4f, {.onEdit = [this] {
                                        if (mModel) mModel->set_height(mHeight);
                                        request_redraw();
                                    }});
                                // Collapsible shape-key groups.
                                static const char* kGroups[6] =
                                    {"Body", "Head", "Eyes", "Nose", "Mouth", "Expression"};
                                static const char* kGroupIds[6] =
                                    {"armgrp0", "armgrp1", "armgrp2", "armgrp3", "armgrp4", "armgrp5"};
                                for (int g = 0; g < 6; ++g) {
                                    const bool open = mGroupOpen[g];
                                    text_button(gui, kGroupIds[g],
                                        std::string(open ? "- " : "+ ") + kGroups[g],
                                        {.isSelected = open, .wide = true, .onClick = [this, g] {
                                            mGroupOpen[g] = !mGroupOpen[g];
                                            main.g.gui.set_to_layout();
                                            request_redraw();
                                        }});
                                    if (!open) continue;
                                    for (int i = 0; i < kShapeSliderCount &&
                                                    i < static_cast<int>(mShapeSliders.size()); ++i) {
                                        const ShapeSlider& cfg = kShapeSliders[i];
                                        if (std::string(cfg.group) != kGroups[g]) continue;
                                        const float lo = cfg.binary ? -1.0f : 0.0f;
                                        slider_scalar_field<float>(gui, cfg.label, cfg.label,
                                            &mShapeSliders[i], lo, 1.0f, {.onEdit = [this] {
                                                apply_shape_sliders();
                                                request_redraw();
                                            }});
                                    }
                                }
                            }
                        }
                    });
                } else if (mTab == 4 && mModel) {  // Materials
                    static const char* kMatIds[8] = {"armmat0", "armmat1", "armmat2", "armmat3",
                                                     "armmat4", "armmat5", "armmat6", "armmat7"};
                    const int n = std::min(mModel->material_count(), 8);
                    for (int i = 0; i < n && i < static_cast<int>(mMatColors.size()); ++i) {
                        color_picker_button_field(gui, kMatIds[i], mModel->material_name(i), &mMatColors[i],
                            {.hasAlpha = false, .onEdit = [this, i] {
                                const Vector4f& c = mMatColors[i];
                                mModel->set_material_color(i, c[0], c[1], c[2], c[3]);
                                request_redraw();
                            }});
                    }
                } else if (mTab == 5 && mModel) {  // Character presets (bundled rig)
                    input_text_field(gui, "char name", "Name", &mCharName, {.emptyText = "Character name"});
                    text_button(gui, "save character", "Save Character",
                                {.wide = true, .onClick = [this] { save_character_preset(); }});
                    gui.clipping_element<ScrollArea>("character scroll", ScrollArea::Options{
                        .scrollVertical = true,
                        .clipVertical = true,
                        .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                        .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                            CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                                     .childGap = gui.io.theme->childGap1,
                                                     .layoutDirection = CLAY_TOP_TO_BOTTOM}}) {
                                auto chars = ArmaturePresets::scan_characters(main.conf.configPath);
                                if (chars.empty()) text_label(gui, "No saved characters yet.");
                                for (auto& ch : chars) {
                                    const int64_t tid = 5000 + static_cast<int64_t>(
                                        std::hash<std::string>{}(ch.name) & 0x7fffffff);
                                    ArmaturePresets::Character cc = ch;   // value-copy for the capture
                                    const std::string nm = ch.name;
                                    preset_tile(tid, ch.name, ch.thumbPath,
                                        [this, cc] { apply_character_preset(cc); },
                                        [this, nm] { ArmaturePresets::remove_character(main.conf.configPath, nm);
                                                     request_redraw(); });
                                }
                            }
                        }});
                } else if (mTab == 6 && mModel) {  // Scene presets (camera + light + lens)
                    input_text_field(gui, "scene name", "Name", &mSceneName, {.emptyText = "Scene name"});
                    text_button(gui, "save scene", "Save Scene",
                                {.wide = true, .onClick = [this] { save_scene_preset(); }});
                    gui.clipping_element<ScrollArea>("scene scroll", ScrollArea::Options{
                        .scrollVertical = true,
                        .clipVertical = true,
                        .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                        .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                            CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                                     .childGap = gui.io.theme->childGap1,
                                                     .layoutDirection = CLAY_TOP_TO_BOTTOM}}) {
                                auto scenes = ArmaturePresets::scan_scenes(main.conf.configPath);
                                if (scenes.empty()) text_label(gui, "No saved scenes yet.");
                                for (auto& sc : scenes) {
                                    const int64_t tid = 6000 + static_cast<int64_t>(
                                        std::hash<std::string>{}(sc.name) & 0x7fffffff);
                                    ArmaturePresets::Scene scc = sc;   // value-copy for the capture
                                    const std::string nm = sc.name;
                                    preset_tile(tid, sc.name, sc.thumbPath,
                                        [this, scc] { apply_scene_preset(scc); },
                                        [this, nm] { ArmaturePresets::remove_scene(main.conf.configPath, nm);
                                                     request_redraw(); });
                                }
                            }
                        }});
                }
            }
            CLAY_AUTO_ID({ .layout = { .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)} } }) {}
        }
    }
}

#ifdef ARMATURE_MODAL_GL

void ArmatureModalScreen::destroy_fbo() {
    if (mDepthRbo) glDeleteRenderbuffers(1, &mDepthRbo);
    if (mColorTex) glDeleteTextures(1, &mColorTex);
    if (mFbo) glDeleteFramebuffers(1, &mFbo);
    mFbo = mColorTex = mDepthRbo = 0;
    mFboDim = 0;
}

void ArmatureModalScreen::render_3d() {
    if (!mModel) { mModel = Armature::default_model(); if (!mModel) return; }
    if (!mFramed) { mCamera.frame_bounds(mModel->bounds_min(), mModel->bounds_max()); mFramed = true; }

    const int side = std::max(64, std::min(main.window.size.x(), main.window.size.y()));
    const int dim = std::min(side, 1024);  // cap readback cost

    if (mFboDim != dim) {
        destroy_fbo();
        glGenFramebuffers(1, &mFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, mFbo);
        glGenTextures(1, &mColorTex);
        glBindTexture(GL_TEXTURE_2D, mColorTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, dim, dim, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mColorTex, 0);
        glGenRenderbuffers(1, &mDepthRbo);
        glBindRenderbuffer(GL_RENDERBUFFER, mDepthRbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, dim, dim);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, mDepthRbo);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            Logger::get().log("WORLDFATAL", "Armature modal: FBO incomplete.");
            destroy_fbo();
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return;
        }
        mFboDim = dim;
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, mFbo);
    }

    // Full GL-state spec before clear/draw (M1 finding — Skia leaves it dirty).
    glViewport(0, 0, dim, dim);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    glDepthFunc(GL_LESS);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    // Skia can leave GL_FRAMEBUFFER_SRGB enabled; with it on, our shader's linear
    // byte writes get sRGB-encoded into the RGBA8 FBO, brightening the readback.
    // Invisible on the flat mannequin, but it "photocopies" a real texture (the
    // reangle art). Force it off so bytes pass through unchanged.
    glDisable(GL_FRAMEBUFFER_SRGB);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    mModel->draw(mCamera.view_proj(1.0f), mLight.travel_dir(),
                 mLight.ambient, mLight.intensity, mLight.sky);

    mPixels.assign(static_cast<size_t>(dim) * dim * 4, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, dim, dim, GL_RGBA, GL_UNSIGNED_BYTE, mPixels.data());
    mPixelsDim = dim;

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    main.window.ctx->resetContext();  // THE GATE rule: hand GL state back to Skia
}

#else  // !ARMATURE_MODAL_GL

void ArmatureModalScreen::destroy_fbo() {}
void ArmatureModalScreen::render_3d() {}

#endif

void ArmatureModalScreen::draw(SkCanvas* canvas) {
    // 1) Raw-GL 3D pass (+ resetContext inside) BEFORE any Skia canvas ops.
    if (mDirty) { render_3d(); mDirty = false; }

    // 2) Skia: dark backdrop + the composited figure, centred as a square. The
    // square IS the bake region (the on-canvas armature is a square raster), so
    // the figure and the handles below are both confined to it — WYSIWYG.
    canvas->clear(SkColorSetARGB(255, 10, 10, 12));   // margins (outside the square)
    float rx, ry, rs;
    view_rect(rx, ry, rs);
    const SkRect viewSq = SkRect::MakeXYWH(rx, ry, rs, rs);
    {   // Viewport interior: a touch lighter than the margins so the square reads
        // as a distinct region even where the (transparent-backed) figure isn't.
        SkPaint bg;
        bg.setColor(SkColorSetARGB(255, 28, 28, 33));
        canvas->drawRect(viewSq, bg);
    }
    if (!mPixels.empty() && mPixelsDim > 0) {
        SkBitmap bmp;
        if (bmp.tryAllocPixels(SkImageInfo::Make(
                mPixelsDim, mPixelsDim, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType))) {
            auto* dst = static_cast<uint8_t*>(bmp.getPixels());
            const size_t rowBytes = static_cast<size_t>(mPixelsDim) * 4;
            for (int y = 0; y < mPixelsDim; ++y) {  // GL is bottom-up → flip
                const uint8_t* src = mPixels.data() + static_cast<size_t>(mPixelsDim - 1 - y) * rowBytes;
                std::memcpy(dst + static_cast<size_t>(y) * bmp.rowBytes(), src, rowBytes);
            }
            canvas->drawImageRect(bmp.asImage(), viewSq,
                                  SkSamplingOptions(SkFilterMode::kLinear));
        }
    }
    // Outline so the (square) bake bounds read clearly against the backdrop.
    {
        SkPaint border;
        border.setAntiAlias(true);
        border.setStyle(SkPaint::kStroke_Style);
        border.setStrokeWidth(1.0f * main.g.final_gui_scale());
        border.setColor(SkColorSetARGB(130, 200, 200, 210));
        canvas->drawRect(viewSq, border);
    }

    // 3) Joint handles overlay (M4a): dots for pickable joints, ring for the
    // selected one. Clipped to the square so handles never float in the margins
    // outside the rendered (and baked) region — they crop with the figure.
    if (mModel) {
        SkAutoCanvasRestore acr(canvas, true);
        canvas->clipRect(viewSq, true);
        const float scale = main.g.final_gui_scale();
        SkPaint dot;
        dot.setAntiAlias(true);
        dot.setColor(SkColorSetARGB(180, 120, 200, 255));
        for (int j : mModel->pickable_joints()) {
            float sx, sy;
            if (project_joint(j, sx, sy)) canvas->drawCircle(sx, sy, 3.0f * scale, dot);
        }
        // Move tool: mark what can be dragged — limb ends large, hinges medium.
        if (mPoseTool == PoseTool::MOVE) {
            SkPaint ik;
            ik.setAntiAlias(true);
            ik.setColor(SkColorSetARGB(230, 255, 170, 60));
            for (const Armature::IK::Chain& c : ik_chains().chains) {
                if (!c.valid()) continue;
                float sx, sy;
                if (project_joint(c.end, sx, sy)) canvas->drawCircle(sx, sy, 6.0f * scale, ik);
                if (project_joint(c.mid, sx, sy)) canvas->drawCircle(sx, sy, 4.5f * scale, ik);
            }
            float hx, hy;
            if (mModel->hips_joint() >= 0 && project_joint(mModel->hips_joint(), hx, hy))
                canvas->drawCircle(hx, hy, 6.0f * scale, ik);
        }
        if (mSelectedJoint >= 0) {
            float cx, cy;
            if (project_joint(mSelectedJoint, cx, cy)) {
                // Guide circle + 3 axis grab-dots (R=X, G=Y, B=Z).
                SkPaint guide;
                guide.setAntiAlias(true);
                guide.setStyle(SkPaint::kStroke_Style);
                guide.setStrokeWidth(1.5f * scale);
                guide.setColor(SkColorSetARGB(90, 235, 235, 235));
                canvas->drawCircle(cx, cy, gizmo_radius(), guide);

                const SkColor axisCol[3] = {SkColorSetARGB(255, 235, 80, 80),
                                            SkColorSetARGB(255, 90, 205, 90),
                                            SkColorSetARGB(255, 90, 150, 245)};
                for (int a = 0; a < 3; ++a) {
                    float dx, dy;
                    if (!axis_dot_screen(a, dx, dy)) continue;
                    SkPaint line;
                    line.setAntiAlias(true);
                    line.setStyle(SkPaint::kStroke_Style);
                    line.setStrokeWidth(2.0f * scale);
                    line.setColor(axisCol[a]);
                    canvas->drawLine(cx, cy, dx, dy, line);
                    SkPaint fill;
                    fill.setAntiAlias(true);
                    fill.setColor(axisCol[a]);
                    canvas->drawCircle(dx, dy, (a == mActiveAxis ? 8.0f : 6.0f) * scale, fill);
                }
                SkPaint center;
                center.setAntiAlias(true);
                center.setColor(SkColorSetARGB(255, 255, 255, 255));
                canvas->drawCircle(cx, cy, 3.0f * scale, center);
            }
        }
    }
}

namespace {
// Swap-based edit undo (mirrors EditTool.cpp's local class): stores the pre-edit
// data; undo/redo swaps the component's current data with the stored copy.
class EditArmatureUndoAction : public WorldUndoAction {
public:
    EditArmatureUndoAction(std::unique_ptr<CanvasComponent> initData, WorldUndoManager::UndoObjectID id)
        : data(std::move(initData)), undoID(id) {}
    std::string get_name() const override { return "Edit Armature"; }
    bool undo(WorldUndoManager& u) override { return swap(u); }
    bool redo(WorldUndoManager& u) override { return swap(u); }
    bool swap(WorldUndoManager& u) {
        const auto netid = u.get_netid_from_undoid(undoID);
        if (!netid.has_value()) return false;
        auto objPtr = u.world.netObjMan.get_obj_temporary_ref_from_id<CanvasComponentContainer>(netid.value());
        std::unique_ptr<CanvasComponent> cur = objPtr->get_comp().get_data_copy();
        objPtr->get_comp().set_data_from(*data);
        data = std::move(cur);
        objPtr->commit_update(u.world.drawProg);
        objPtr->send_comp_update(u.world.drawProg, true);
        return true;
    }
    std::unique_ptr<CanvasComponent> data;
    WorldUndoManager::UndoObjectID undoID;
};
}  // namespace

void ArmatureModalScreen::do_bake() {
    if (!mEditTarget || !mEditDrawP || !mModel) { mWantExit = true; return; }
    constexpr int DIM = 1024;
    std::vector<uint8_t> rgba;
    if (!ArmatureBake::render_armature_rgba(*mModel, mCamera.view_proj(1.0f), mLight.travel_dir(),
                                            mLight.ambient, mLight.intensity, mLight.sky, DIM, rgba)) {
        Logger::get().log("USERINFO", "Armature bake failed.");
        mWantExit = true;
        return;
    }
#ifdef ARMATURE_MODAL_GL
    main.window.ctx->resetContext();  // hand GL state back to Skia
#endif
    auto& comp = static_cast<ArmatureCanvasComponent&>(mEditTarget->obj->get_comp());
    std::unique_ptr<CanvasComponent> oldData = comp.get_data_copy();  // pre-edit snapshot

    comp.d.camYaw = mCamera.yaw; comp.d.camPitch = mCamera.pitch; comp.d.camDist = mCamera.distance;
    comp.d.camTx = mCamera.target.x(); comp.d.camTy = mCamera.target.y(); comp.d.camTz = mCamera.target.z();
    comp.d.fovDeg = mFovDeg; comp.d.ortho = mCamera.ortho;
    comp.d.lightAz = mLight.azimuth; comp.d.lightEl = mLight.elevation; comp.d.lightInt = mLight.intensity;
    comp.d.lightAmb = mLight.ambient; comp.d.lightSky = mLight.sky;
    comp.d.height = mHeight;
    comp.d.materialColors.clear();
    for (int i = 0; i < mModel->material_count(); ++i) {
        const auto c = mModel->material_color(i);
        comp.d.materialColors.push_back({mModel->material_name(i), c[0], c[1], c[2], c[3]});
    }
    comp.d.shapeSliders = mShapeSliders;
    comp.d.pose.clear();
    for (int j = 0; j < mModel->joint_count(); ++j) {
        const Eigen::Quaternionf q = mModel->joint_pose(j);
        if (q.vec().squaredNorm() > 1e-8f) {  // non-identity → store
            ArmatureCanvasComponent::PoseEntry pe;
            pe.bone = mModel->joint_name(j);
            pe.qx = q.x(); pe.qy = q.y(); pe.qz = q.z(); pe.qw = q.w();
            comp.d.pose.push_back(std::move(pe));
        }
    }
    {
        const Eigen::Vector3f hips = mModel->hips_offset();
        comp.d.hipsX = hips.x(); comp.d.hipsY = hips.y(); comp.d.hipsZ = hips.z();
    }
    comp.set_raster(std::move(rgba), DIM);

    mEditTarget->obj->commit_update(*mEditDrawP);
    mEditTarget->obj->send_comp_update(*mEditDrawP, true);
    mEditDrawP->world.undo.push(std::make_unique<EditArmatureUndoAction>(
        std::move(oldData),
        mEditDrawP->world.undo.get_undoid_from_netid(mEditTarget->obj.get_net_id())));

    mWantExit = true;
}

void ArmatureModalScreen::open_for(DrawingProgram& drawP, CanvasComponentContainer::ObjInfo* target) {
    MainProgram* mp = &drawP.world.main;
    DrawingProgram* dp = &drawP;
    mp->set_screen([mp, dp, target](std::unique_ptr<Screen> prev) -> std::unique_ptr<Screen> {
        return std::make_unique<ArmatureModalScreen>(*mp, std::move(prev), dp, target);
    });
}

namespace {
// Shared create → frame → bake → place for a 3D-model component (the Add-Armature
// and Load-Model actions). `resourceId` is {} for the bundled default rig, else the
// embedded glb's ResourceManager id; the model is rendered once at its rest pose
// for the initial raster. Double-click reopens the editor seeded from the result.
// Returns the placed component (or nullptr on failure), so callers that want to
// open the editor on it immediately (reangle) can, while the plain Add/Load
// actions ignore it and leave it for a double-click.
CanvasComponentContainer::ObjInfo* place_model_component(
        DrawingProgram& drawP, Armature::ArmatureModel& model,
        const NetworkingObjects::NetObjID& resourceId,
        const WorldVec& regionTopLeft = WorldVec{}, const WorldScalar& regionSideWorld = WorldScalar(0),
        double regionRotation = 0.0, bool ortho = false, float frameMargin = 1.3f) {
    auto& world = drawP.world;
    auto& main = world.main;
    auto editLayer = drawP.layerMan.get_editing_layer().lock();
    if (!editLayer || editLayer->is_folder()) {
        Logger::get().log("USERINFO", "Armature: no active layer to add to.");
        return nullptr;
    }
    model.reset_pose();
    model.set_height(1.0f);          // clear any leftover state from a prior edit
    model.reset_material_colors();   // (the default rig is a shared singleton)
    model.reset_morphs();
    // Framing is caller-chosen. Reangle wants orthographic + a tight margin so the
    // baked figure fills the square and registers onto the flat source drawing (no
    // perspective foreshortening); Add-Armature / Load-Model / mesh-reference want
    // the default perspective + looser margin. `ortho` is persisted below via
    // arm.d.ortho so the editor opens the same way.
    Armature::OrbitCamera cam;
    cam.frame_bounds(model.bounds_min(), model.bounds_max(), frameMargin);
    cam.ortho = ortho;
    Armature::Lighting light;

    constexpr int DIM = 1024;
    std::vector<uint8_t> rgba;
    if (!ArmatureBake::render_armature_rgba(model, cam.view_proj(1.0f), light.travel_dir(),
                                            light.ambient, light.intensity, light.sky, DIM, rgba))
        return nullptr;
#ifdef ARMATURE_MODAL_GL
    main.window.ctx->resetContext();
#endif
    auto* container = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::ARMATURE);
    auto& arm = static_cast<ArmatureCanvasComponent&>(container->get_comp());
    arm.d.modelResourceId = resourceId;
    arm.d.camYaw = cam.yaw; arm.d.camPitch = cam.pitch; arm.d.camDist = cam.distance;
    arm.d.camTx = cam.target.x(); arm.d.camTy = cam.target.y(); arm.d.camTz = cam.target.z();
    arm.d.lightAz = light.azimuth; arm.d.lightEl = light.elevation; arm.d.lightInt = light.intensity;
    arm.d.lightAmb = light.ambient; arm.d.lightSky = light.sky;
    arm.d.ortho = cam.ortho;   // reangle opens orthographic; else the default (false)
    arm.set_raster(std::move(rgba), DIM);

    if (regionSideWorld > WorldScalar(0)) {
        // Reangle: place over the exact captured world square, so the baked quad
        // registers onto the source pixels. The DIM-pixel raster spans the side.
        container->coords = CoordSpaceHelper(regionTopLeft,
                                             regionSideWorld.divide_double(static_cast<double>(DIM)),
                                             regionRotation);
    } else {
        // Add-Armature / Load-Model: a square at the view centre, ~half the min
        // window dimension.
        const CoordSpaceHelper& camC = world.drawData.cam.c;
        const float screenPx = 0.5f * std::min(static_cast<float>(main.window.size.x()),
                                               static_cast<float>(main.window.size.y()));
        const WorldVec centerWorld = camC.from_space(main.window.size.cast<float>() * 0.5f);
        const WorldVec half = camC.dir_from_space(Vector2f(screenPx * 0.5f, screenPx * 0.5f));
        const WorldScalar invScale = camC.inverseScale.divide_double(static_cast<double>(DIM) / screenPx);
        container->coords = CoordSpaceHelper(centerWorld - half, invScale, 0.0);
    }

    std::vector<std::pair<CanvasComponentContainer::ObjInfoIterator, CanvasComponentContainer*>> toPlace;
    toPlace.emplace_back(drawP.layerMan.get_edited_layer_end_iterator(), container);
    const auto placed = drawP.layerMan.add_many_components_to_specific_layer(*editLayer, toPlace);
    CanvasComponentContainer::ObjInfo* placedInfo = nullptr;
    for (auto& pit : placed) {
        pit->obj->commit_update(drawP);
        if (pit->obj->get_world_bounds().has_value())
            drawP.layerMan.add_undo_place_component(&(*pit));
        if (!placedInfo) placedInfo = &(*pit);
    }
    return placedInfo;
}

// Shared by reangle and mesh-reference: embed the received .glb, load it (with the
// Z-up→Y-up correction the service's meshes need), GL-upload, place it at the
// captured world region, and open the orbit editor on it straight away. The two
// tools differ only in framing (ortho + tight for reangle's flat-drawing overlay,
// perspective + loose for a draw-over reference), the resource name, and wording.
bool place_service_mesh(DrawingProgram& drawP, std::string_view glb,
                        const WorldVec& regionTopLeft, const WorldScalar& regionSideWorld,
                        double regionRotation, bool ortho, float frameMargin,
                        const char* resourceName, const char* what, bool ownLayer) {
    const std::string label = what;
    const std::string tag = "[" + label + "] ";
    Logger::get().cross_platform_println(tag + "place_service_mesh: glb " +
        std::to_string(glb.size()) + " bytes, ownLayer=" + (ownLayer ? "true" : "false"));
    // Guard the loader against a non-model body (the client already validates,
    // but this is the last line before cgltf).
    if (glb.size() < 12 || std::memcmp(glb.data(), "glTF", 4) != 0) {
        Logger::get().cross_platform_println(tag + "invalid model body (bad glTF magic)");
        Logger::get().log("USERINFO", label + ": the service did not return a valid model.");
        return false;
    }
    auto& world = drawP.world;
    // A draw-over reference gets its OWN layer directly above the artist's drawing
    // (MESH_REFERENCE.md §5): the artist draws the detailed version on top of it,
    // then hides/removes the reference. Reangle instead registers onto the source
    // pixels on the active layer, so it does not create a layer.
    if (ownLayer) {
        Logger::get().cross_platform_println(tag + "creating '3D Reference' layer above the drawing");
        drawP.layerMan.listGUI.create_layer_above_editing("3D Reference");
    }
    // Embed the received bytes in the shared ResourceManager (like Load Model, but
    // from memory) so the on-canvas component persists and re-edits reload it.
    ResourceData resource;
    resource.name = resourceName;
    resource.data = std::make_shared<std::string>(glb);
    const auto& res = world.rMan.add_resource(resource);

    Armature::ArmatureModel model;
    std::string err;
    // zUpToYUp: the service's meshes are Z-up (trimesh/TripoSR/TRELLIS) and would
    // lie down in this Y-up viewer without the correction.
    if (!model.load_from_memory(glb.data(), glb.size(), err, /*zUpToYUp=*/true)) {
        Logger::get().cross_platform_println(tag + "load_from_memory FAILED: " + err);
        Logger::get().log("USERINFO", label + " load: " + err);
        return false;
    }
    Logger::get().cross_platform_println(tag + "load_from_memory OK (static=" +
        std::string(model.is_static() ? "yes" : "no") + ")");
    if (!model.upload_gl(err)) {
        Logger::get().cross_platform_println(tag + "upload_gl FAILED: " + err);
        Logger::get().log("USERINFO", label + " load (GL): " + err);
        return false;
    }
    // An untextured service mesh (mesh reference, or a reangle whose texture
    // failed) carries the glb's base colour — TRELLIS ships flat white — which the
    // flat/lit shader renders as a blown-out silhouette. Force a neutral gray so it
    // reads as a shaded clay mannequin. (Textured reangle keeps its atlas.)
    if (!model.is_textured())
        model.set_all_material_colors(0.55f, 0.55f, 0.58f, 1.0f);
    Logger::get().cross_platform_println(tag + "upload_gl OK → place_model_component");
    // Place it, then open the orbit editor straight away — the artist wants to
    // adjust the view (reangle: bake it; mesh: pick an angle to draw over), so
    // don't make them hunt for the model and double-click it (which also only
    // works from the Edit tool).
    CanvasComponentContainer::ObjInfo* placed =
        place_model_component(drawP, model, res.get_net_id(),
                              regionTopLeft, regionSideWorld, regionRotation, ortho, frameMargin);
    if (!placed) {
        Logger::get().cross_platform_println(tag + "place_model_component returned null (no active layer / bake failed)");
        return false;
    }
    Logger::get().cross_platform_println(tag + "placed OK → opening orbit editor");
    // Mark the component so the editor's reload from the embedded bytes applies the
    // same Z-up→Y-up correction the placed raster was baked with (runtime-only).
    static_cast<ArmatureCanvasComponent&>(placed->obj->get_comp()).zUpToYUpHint = true;
    ArmatureModalScreen::open_for(drawP, placed);
    return true;
}
}  // namespace

void ArmatureModalScreen::add_armature_to_canvas(DrawingProgram& drawP) {
    Armature::ArmatureModel* model = Armature::default_model();
    if (!model) return;  // already logged
    place_model_component(drawP, *model, NetworkingObjects::NetObjID{});
    Logger::get().log("USERINFO", "Added an armature — double-click it to pose.");
}

void ArmatureModalScreen::load_model_into_canvas(DrawingProgram& drawP,
                                                 const std::filesystem::path& path) {
    auto& world = drawP.world;
    // Embed the file once in the shared ResourceManager (dedup-aware) so it persists
    // and re-edits can reload it; the component references it by id.
    auto res = world.rMan.add_resource_file(path);
    if (!res || !res->data || res->data->empty()) {
        Logger::get().log("USERINFO", "Load Model: could not read the file.");
        return;
    }
    // Load + GL-upload an instance just for the initial bake (the on-canvas
    // component re-loads from the embedded bytes when double-clicked to edit).
    Armature::ArmatureModel model;
    std::string err;
    if (!model.load_from_memory(res->data->data(), res->data->size(), err)) {
        Logger::get().log("USERINFO", "Load Model: " + err);
        return;
    }
    if (!model.upload_gl(err)) {
        Logger::get().log("USERINFO", "Load Model (GL): " + err);
        return;
    }
    place_model_component(drawP, model, res.get_net_id());
    Logger::get().log("USERINFO", model.is_static()
        ? "Loaded a static reference model — double-click to adjust the view."
        : "Loaded a posable model — double-click to pose.");
}

bool ArmatureModalScreen::load_reangle_mesh_into_canvas(DrawingProgram& drawP,
                                                        std::string_view glb,
                                                        const WorldVec& regionTopLeft,
                                                        const WorldScalar& regionSideWorld,
                                                        double regionRotation) {
    // Reangle overlays a textured proxy onto a flat drawing: orthographic + a tight
    // frame so the baked figure registers onto the source pixels, on the active layer.
    return place_service_mesh(drawP, glb, regionTopLeft, regionSideWorld, regionRotation,
                              /*ortho=*/true, /*frameMargin=*/1.05f, "reangle.glb", "Reangle",
                              /*ownLayer=*/false);
}

bool ArmatureModalScreen::load_reference_mesh_into_canvas(DrawingProgram& drawP,
                                                          std::string_view glb,
                                                          const WorldVec& regionTopLeft,
                                                          const WorldScalar& regionSideWorld,
                                                          double regionRotation) {
    // A draw-over reference is a real 3D object the artist orbits: default
    // perspective + the looser framing margin, placed where the sketch was drawn,
    // on its own new layer above the drawing.
    return place_service_mesh(drawP, glb, regionTopLeft, regionSideWorld, regionRotation,
                              /*ortho=*/false, /*frameMargin=*/1.3f, "reference.glb", "3D reference",
                              /*ownLayer=*/true);
}
