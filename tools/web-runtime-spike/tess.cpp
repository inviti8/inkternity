// Vector strokes for the web reader: the app's own tessellation
// (src/CanvasComponents/BrushStrokeTessellation.cpp, unmodified) behind a small C
// API. The export ships stroke points; the player calls this to get triangles, so
// the web draws exactly the geometry the desktop app draws.
#include "BrushStrokeTessellation.hpp"

#include <emscripten/emscripten.h>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
std::vector<float> g_verts;        // x, y per vertex; 3 vertices per triangle
std::vector<uint32_t> g_counts;    // vertices produced by each stroke
}

extern "C" {

// points: x, y, width per point, all strokes one after another.
// meta:   6 floats per stroke: point count, round caps (0/1), then the stroke's
//         placement inside its element: tx, ty, scale, rotation.
// Returns the number of floats in tess_verts().
EMSCRIPTEN_KEEPALIVE int tess_strokes(const float* points, const float* meta, int strokes) {
    g_verts.clear();
    g_counts.clear();
    std::vector<BrushStrokeCanvasComponentPoint> pts;
    for (int s = 0; s < strokes; ++s) {
        const float* m = meta + s * 6;
        const size_t n = static_cast<size_t>(m[0]);
        pts.resize(n);
        for (size_t i = 0; i < n; ++i) { pts[i].pos = Vector2f{points[0], points[1]}; pts[i].width = points[2]; points += 3; }
        const size_t before = g_verts.size();
        if (n > 0) {
            const float tx = m[2], ty = m[3], sc = m[4];
            const float cs = static_cast<float>(std::cos(static_cast<double>(m[5]))), sn = static_cast<float>(std::sin(static_cast<double>(m[5])));
            const bool identity = tx == 0.f && ty == 0.f && sc == 1.f && m[5] == 0.f;
            // Same calls as the desktop draw path at full detail.
            const auto smoothed = BrushTess::smooth_points(pts, 0, pts.size() - 1, BrushTess::DEFAULT_SMOOTHNESS);
            BrushTess::create_triangles([&](Vector2f a, Vector2f b, Vector2f c) {
                for (const Vector2f& p : {a, b, c}) {
                    if (identity) { g_verts.push_back(p.x()); g_verts.push_back(p.y()); continue; }
                    const Vector2f sp = sc * p;
                    g_verts.push_back(tx + cs * sp.x() - sn * sp.y());
                    g_verts.push_back(ty + sn * sp.x() + cs * sp.y());
                }
                return false;
            }, pts, m[1] != 0.f, smoothed, 0, nullptr);
        }
        g_counts.push_back(static_cast<uint32_t>((g_verts.size() - before) / 2));
    }
    return static_cast<int>(g_verts.size());
}
EMSCRIPTEN_KEEPALIVE const float* tess_verts() { return g_verts.data(); }
EMSCRIPTEN_KEEPALIVE const uint32_t* tess_counts() { return g_counts.data(); }

}
