#pragma once
// Shared capture helpers for the hvym-img-tools flows (ReangleFlow, MeshFlow).
//
// Both flows do the same two things with a SquareCanvasCaptureTool result before
// sending it: reject a blank frame, and PNG-encode it. The service expects an
// OPAQUE, WYSIWYG image it can matte (a transparent capture of bare strokes broke
// the isnet matte — REANGLE_PIPELINE.md / project memory), so the capture is taken
// with transparentBackground=false and these helpers judge tone, not alpha.

#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkStream.h>
#include <include/encode/SkPngEncoder.h>

namespace AI {

// Does the capture contain a drawing, or just an empty region? The capture
// composites all visible layers over the canvas background (WYSIWYG, opaque), so an
// empty frame is a near-uniform image (the bare background), not transparency —
// detect it by a lack of tonal range. Fail-open on any read failure.
inline bool capture_has_content(const sk_sp<SkImage>& image) {
    if (!image) return false;
    sk_sp<SkImage> raster = image->makeRasterImage(nullptr);
    SkPixmap pix;
    if (!raster || !raster->peekPixels(&pix)) return true;
    if (pix.info().bytesPerPixel() != 4) return true;   // unknown layout → don't block
    int lo = 255, hi = 0;
    const int w = pix.width(), h = pix.height();
    for (int y = 0; y < h; y += 2) {
        const auto* row = static_cast<const uint8_t*>(pix.addr(0, y));
        if (!row) continue;
        for (int x = 0; x < w; x += 2) {
            const int L = (row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2]) / 3;
            if (L < lo) lo = L;
            if (L > hi) hi = L;
        }
    }
    return (hi - lo) > 16;   // a meaningful tonal spread means there's a drawing
}

// Is the drawing coloured, or line art / grayscale? The textured 3D reference only
// works on coloured art. The capture is opaque over the canvas background, which
// may itself be tinted paper, so a pixel counts only if it is both saturated and
// different from the background (taken from the top-left corner). Coloured when
// at least 2% of the sampled pixels qualify. Fail-open on any read failure.
inline bool capture_is_coloured(const sk_sp<SkImage>& image) {
    if (!image) return false;
    sk_sp<SkImage> raster = image->makeRasterImage(nullptr);
    SkPixmap pix;
    if (!raster || !raster->peekPixels(&pix)) return true;
    if (pix.info().bytesPerPixel() != 4) return true;
    const int w = pix.width(), h = pix.height();
    const auto* first = static_cast<const uint8_t*>(pix.addr(0, 0));
    if (!first || w < 2 || h < 2) return true;
    const int b0 = first[0], b1 = first[1], b2 = first[2];
    long total = 0, coloured = 0;
    for (int y = 0; y < h; y += 2) {
        const auto* row = static_cast<const uint8_t*>(pix.addr(0, y));
        if (!row) continue;
        for (int x = 0; x < w; x += 2) {
            const int c0 = row[x * 4], c1 = row[x * 4 + 1], c2 = row[x * 4 + 2];
            const int hi = c0 > c1 ? (c0 > c2 ? c0 : c2) : (c1 > c2 ? c1 : c2);
            const int lo = c0 < c1 ? (c0 < c2 ? c0 : c2) : (c1 < c2 ? c1 : c2);
            int d0 = c0 - b0, d1 = c1 - b1, d2 = c2 - b2;
            if (d0 < 0) d0 = -d0;
            if (d1 < 0) d1 = -d1;
            if (d2 < 0) d2 = -d2;
            ++total;
            if (hi - lo > 30 && d0 + d1 + d2 > 45) ++coloured;
        }
    }
    return total > 0 && coloured * 50 >= total;
}

// Encode a captured square (RGBA) to PNG. std::nullopt if it can't be read.
inline std::optional<std::vector<uint8_t>> encode_capture_png(const sk_sp<SkImage>& image) {
    if (!image) return std::nullopt;
    sk_sp<SkImage> raster = image->makeRasterImage(nullptr);
    SkPixmap pix;
    if (!raster || !raster->peekPixels(&pix)) return std::nullopt;
    SkDynamicMemoryWStream stream;
    if (!SkPngEncoder::Encode(&stream, pix, {})) return std::nullopt;
    auto data = stream.detachAsData();
    if (!data) return std::nullopt;
    std::vector<uint8_t> bytes(data->size());
    std::memcpy(bytes.data(), data->bytes(), data->size());
    return bytes;
}

}  // namespace AI
