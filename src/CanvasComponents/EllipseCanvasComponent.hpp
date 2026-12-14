#pragma once
#include "CanvasComponent.hpp"
#include "../CoordSpaceHelper.hpp"
#include <include/core/SkPath.h>

class EllipseCanvasComponent : public CanvasComponent {
    public:
        virtual CanvasComponentType get_type() const override;
        virtual void save(cereal::PortableBinaryOutputArchive& a) const override;
        virtual void load(cereal::PortableBinaryInputArchive& a) override;
        virtual void save_file(cereal::PortableBinaryOutputArchive& a) const override;
        virtual void load_file(cereal::PortableBinaryInputArchive& a, VersionNumber version) override;
        virtual void change_stroke_color(const Vector4f& newStrokeColor) override;
        virtual std::optional<Vector4f> get_stroke_color() const override;
        virtual std::unique_ptr<CanvasComponent> get_data_copy() const override;
        virtual void set_data_from(const CanvasComponent& other) override;
        virtual bool is_mask() const override { return d.isMask; }
        virtual bool is_mask_inverted() const override { return d.maskInvert; }
        virtual std::optional<SkPath> get_mask_path() const override;
        // The shape's outline in component-local space (what draw() fills/strokes).
        const SkPath& get_shape_path() const { return ellipsePath; }

        // User input data
        struct Data {
            Vector4f strokeColor;
            Vector4f fillColor;
            float strokeWidth;
            Vector2f p1;
            Vector2f p2;
            uint8_t fillStrokeMode;
            // PHASE6: shear/skew. When affineMode is true the ellipse is defined by
            // center + two semi-axis tips (absolute, local space): semi-axis A =
            // tipA - center, semi-axis B = tipB - center. Non-perpendicular axes =
            // a sheared/skewed ellipse. When false this is the legacy axis-aligned
            // ellipse from the p1/p2 bbox — old files load with affineMode=false and
            // are unchanged; an ellipse converts (losslessly) to affine on first edit.
            bool affineMode = false;
            Vector2f center;
            Vector2f tipA;
            Vector2f tipB;
            // PHASE7: clip mask flags (see RectangleCanvasComponent::Data).
            bool isMask = false;
            bool maskInvert = false;
            bool operator==(const Data& o) const = default;
        } d;

    private:
        void create_draw_data();
        void create_collider();
        virtual void draw(SkCanvas* canvas, const DrawData& drawData, const std::shared_ptr<void>& predrawData) const override;
        virtual void initialize_draw_data(DrawingProgram& drawP) override;
        virtual bool collides_within_coords(const SCollision::ColliderCollection<float>& checkAgainst) const override;
        virtual SCollision::AABB<float> get_obj_coord_bounds() const override;
        void create_triangles(const std::function<bool(Vector2f, Vector2f, Vector2f)>& passTriangleFunc);
        SCollision::BVHContainer<float> collisionTree;
        SkPath ellipsePath;
};
