#pragma once
#include "../CoordSpaceHelperTransform.hpp"
#include "Layers/DrawingProgramLayerManager.hpp"
#include "DrawingProgramCache.hpp"
#include "../InputManager.hpp"

class DrawingProgram;
class PhoneDrawingProgramScreen;

class DrawingProgramSelection {
    public:
        DrawingProgramSelection(DrawingProgram& initDrawP);
        void selection_gui(Toolbar& t);
        void phone_selection_gui(PhoneDrawingProgramScreen& t);
        // Per-single-selection controls for a SKELETAL rig (clip picker + trigger
        // mode). Rendered both by the select tools' selection_gui and by the Edit
        // tool's toolbox (that's what shows when you click a rig). Returns true if
        // it rendered anything (a single skeletal rig was selected).
        bool render_single_skeletal_settings(Toolbar& t);
        bool render_single_particle_settings();
        void add_from_cam_coord_collider_to_selection(const SCollision::ColliderCollection<float>& cC, DrawingProgramLayerManager::LayerSelector layerSelector, bool frontObjectOnly);
        void remove_from_cam_coord_collider_to_selection(const SCollision::ColliderCollection<float>& cC, DrawingProgramLayerManager::LayerSelector layerSelector, bool frontObjectOnly);
        void erase_component(CanvasComponentContainer::ObjInfo* objToCheck);
        bool is_something_selected();
        bool is_selected(CanvasComponentContainer::ObjInfo* objToCheck);
        void draw_components(SkCanvas* canvas, const DrawData& drawData);
        void draw_gui(SkCanvas* canvas, const DrawData& drawData);
        bool is_being_transformed();
        void update();
        void sort_selection();
        void deselect_all();
        void paste_clipboard(Vector2f pasteScreenPos);
        void paste_image_process_event(const CustomEvents::PasteEvent& paste);
        std::unordered_set<CanvasComponentContainer::ObjInfo*> get_selection_as_set();
        void push_selection_to_front();
        void push_selection_to_back();
        void delete_all();
        void selection_to_clipboard();
        // Clone the current selection in place (small screen-down-right offset) on
        // the active layer and select the clones. Undoable. No-op if nothing is
        // selected or no layer is being edited.
        void duplicate_selection();
        CanvasComponentContainer::ObjInfo* get_front_object_colliding_with_in_editing_layer(const SCollision::ColliderCollection<float>& cC);
        void input_key_callback_modify_selection(const InputManager::KeyCallbackArgs& key);
        void input_key_callback_display_selection(const InputManager::KeyCallbackArgs& key);
        void input_mouse_button_on_canvas_callback_modify_selection(const InputManager::MouseButtonCallbackArgs& button);
        void input_mouse_motion_callback_modify_selection(const InputManager::MouseMotionCallbackArgs& motion);
    private:
        void translate_key(unsigned keyPressed, bool pressed);
        bool mouse_collided_with_selection_aabb();
        bool mouse_collided_with_scale_point();
        bool mouse_collided_with_rotate_center_handle_point();
        bool mouse_collided_with_rotate_handle_point();

        bool is_empty_transform();

        void commit_transform_selection();
        void rebuild_cam_space();
        Vector2f get_rotation_point_pos_from_angle(double angle);

        void update_selection_stroke_color();

        void check_add_stroke_color_change_undo();
        struct StrokeColorChangeData {
            Vector4f newColor = {1.0f, 1.0f, 1.0f, 0.0f};
            Vector4f oldColor = {1.0f, 1.0f, 1.0f, 0.0f};
            std::unordered_map<NetworkingObjects::NetObjID, Vector4f> oldColorData;
        } strokeColorChangeData;

        void set_to_selection(const std::vector<CanvasComponentContainer::ObjInfo*>& newSelection);
        void add_to_selection(const std::vector<CanvasComponentContainer::ObjInfo*>& newSelection);
        void calculate_aabb();
        void reset_all();
        void reset_transform_data();
        std::function<bool(const std::shared_ptr<DrawingProgramCacheBVHNode>&)> erase_select_objects_in_bvh_func(std::vector<CanvasComponentContainer::ObjInfo*>& selectedComponents, const SCollision::ColliderCollection<float>& cC, const SCollision::ColliderCollection<WorldScalar>& cCWorld, DrawingProgramLayerManager::LayerSelector layerSelector);

        SCollision::ColliderCollection<float> camSpaceSelection;
        std::array<WorldVec, 4> selectionRectPoints;
        CoordSpaceHelperTransform selectionTransformCoords;
        std::vector<CanvasComponentContainer::ObjInfo*> selectedSet;
        SCollision::AABB<WorldScalar> initialSelectionAABB;
        DrawingProgram& drawP;

        enum class TransformOperation {
            NONE = 0,
            TRANSLATE,
            SCALE,
            ROTATE_RELOCATE_CENTER,
            ROTATE
        } transformOpHappening = TransformOperation::NONE;

        struct TranslationData {
            WorldVec startPos;
            bool translateWithKeys;
        } translateData;

        struct ScaleData {
            WorldVec startPos;
            WorldVec centerPos;
            WorldVec currentPos;
            Vector2f handlePoint;
        } scaleData;

        struct RotationData {
            WorldVec centerPos;
            Vector2f centerHandlePoint;
            Vector2f handlePoint;
            double rotationAngle = 0.0;
        } rotateData;
};
