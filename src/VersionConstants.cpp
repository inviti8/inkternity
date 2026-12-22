#include "VersionConstants.hpp"
#include <stdexcept>

namespace VersionConstants {

VersionNumber header_to_version_number(const std::string& header) {
    static std::unordered_map<std::string, VersionNumber> m;
    if(m.empty()) {
        m["INFPNT000001"] = VersionNumber(0, 0, 1);
        m["INFPNT000002"] = VersionNumber(0, 1, 0);
        m["INFPNT000003"] = VersionNumber(0, 2, 0);
        m["INFPNT000004"] = VersionNumber(0, 3, 0);
        m["INFPNT000005"] = VersionNumber(0, 4, 0);
        m["INFPNT000006"] = VersionNumber(0, 5, 0);
        m["INFPNT000007"] = VersionNumber(0, 6, 0);
        m["INFPNT000008"] = VersionNumber(0, 7, 0);
        m["INFPNT000009"] = VersionNumber(0, 8, 0);
        m["INFPNT000010"] = VersionNumber(0, 9, 0);
        m["INFPNT000011"] = VersionNumber(0, 10, 0);
        m["INFPNT000012"] = VersionNumber(0, 11, 0);
        m["INFPNT000013"] = VersionNumber(0, 12, 0); // PHASE4: layer DisplayData gains parallaxDepth + parallaxAnchor
        m["INFPNT000014"] = VersionNumber(0, 13, 0); // PHASE5: CanvasComponentType::PARTICLE (embedded .tfx packages)
        m["INFPNT000015"] = VersionNumber(0, 14, 0); // PHASE5.1: PARTICLE -> legacy .eff (libraryResourceId + effectName)
        m["INFPNT000016"] = VersionNumber(0, 15, 0); // PHASE5.1 polish: PARTICLE gains playMode (AUTO / on-touch)
        m["INFPNT000017"] = VersionNumber(0, 16, 0); // PHASE6: RECTANGLE gains polygonMode + points (editable polygons)
        m["INFPNT000018"] = VersionNumber(0, 17, 0); // PHASE6: ELLIPSE gains affineMode + center/tipA/tipB (shear/skew)
        m["INFPNT000019"] = VersionNumber(0, 18, 0); // PHASE7: RECTANGLE/ELLIPSE gain isMask + maskInvert (shape masks)
        m["INFPNT000020"] = VersionNumber(0, 19, 0); // PHASE8: polygon nodes gain bezier tangents (controlIn/controlOut/nodeType)
        m["INFPNT000021"] = VersionNumber(0, 20, 0); // PARALLAX-SCENES: parallax moves to group level — folder DisplayData gains parallaxRefScale; layer keeps parallaxDepth (anchor now group-level)
        m["INFPNT000022"] = VersionNumber(0, 21, 0); // PHASE9: CanvasComponentType::ARMATURE (re-editable posed-figure component; pose/camera/light + baked raster)
        m["INFPNT000023"] = VersionNumber(0, 22, 0); // PHASE9 M5.1a: ARMATURE gains height (uniform bone-length scale)
        m["INFPNT000024"] = VersionNumber(0, 23, 0); // PHASE9 M5.1b: ARMATURE gains per-material color overrides
        m["INFPNT000025"] = VersionNumber(0, 24, 0); // PHASE9 M5.1c: ARMATURE gains shape-key slider values
        m["INFPNT000026"] = VersionNumber(0, 25, 0); // PHASE9 M6: ARMATURE gains camera lens (fovDeg + ortho)
        m["INFPNT000027"] = VersionNumber(0, 26, 0); // PHASE9 M7: ARMATURE gains modelResourceId (embedded external 3D model)
        m["INFPNT000028"] = VersionNumber(0, 27, 0); // PHASE10 Feature B: flip-book layer group — folder DisplayData gains flipbookFps/PlayStyle/TriggerMode/Invert
        m["INFPNT000029"] = VersionNumber(0, 28, 0); // MOTION-PATH.md: flip-book folder gains an optional MotionPath (bezier animation path)
        m["INFPNT000030"] = VersionNumber(0, 29, 0); // PHASE10.1: Anim-FX group — folder DisplayData gains animFxGroup (particle FX travels a motion path)
        m["INFPNT000031"] = VersionNumber(0, 30, 0); // PHASE10.1: PARTICLE gains boundsScale (artist clip/spread multiplier, particle brush)
        m["INFPNT000032"] = VersionNumber(0, 31, 0); // Scale-aware "on view": folder DisplayData gains autoTriggerMinScreenPx (min on-screen size before AUTO flip-book/anim-fx fires)
        m["INFPNT000033"] = VersionNumber(0, 32, 0); // Consolidate Vectors: CanvasComponentType::VECTORGROUP (many brush strokes baked into one pure-vector component)
        m["INFPNT000034"] = VersionNumber(0, 33, 0); // ANIMATED_IMPORTS: SKELETAL gains playMode (AUTO / on-touch)
        m["INFPNT000035"] = VersionNumber(0, 34, 0); // VECTOR_ERASER/waypoint fix: marker→node linkage block (indices) so skins survive save/load
        m["INFPNT000036"] = VersionNumber(0, 35, 0); // WAYPOINT_BUTTON_TRANSFORM: per-waypoint nav-button buttonPos/buttonPosCustom/buttonScale
        m["INFPNT000042"] = VersionNumber(0, 41, 0); // Waypoint "use as cover" flag (the picture a web export is listed with)
        m["INFPNT000041"] = VersionNumber(0, 40, 0); // EVENTS.md: a sound on an event
        m["INFPNT000040"] = VersionNumber(0, 39, 0); // EVENTS.md M3/M4: waypoint "go here when", particle start/stop rows, flip-book play/stop events
        m["INFPNT000039"] = VersionNumber(0, 38, 0); // EVENTS.md: rig "clip ended" rows become per clip
        m["INFPNT000038"] = VersionNumber(0, 37, 0); // EVENTS.md: canvas event list; fire rows on waypoints; listen/fire rows on rigs
        m["INFPNT000037"] = VersionNumber(0, 36, 0); // ARMATURE_IK M5: ARMATURE gains the hips offset (pelvis translation with planted feet)
    }
    auto it = m.find(header);
    if(it == m.end())
        throw std::runtime_error("[VersionConstants::header_to_version_number] Header " + header + " is invalid");
    return it->second;
}

}
