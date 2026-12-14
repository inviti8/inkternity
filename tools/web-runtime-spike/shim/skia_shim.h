#pragma once
// Minimal stand-in for the handful of Skia types the desktop app's rig and particle
// draw adapters use (src/Skeletal/SkiaDragonBones.*, src/CanvasComponents/Particles/
// LegacyFx*). It lets the WebAssembly runtime compile those adapters UNCHANGED:
// instead of rasterising, this "SkCanvas" records textured triangles (position, uv,
// premultiplied colour) into flat arrays the web player uploads to WebGL.
//
// Only what those adapters call is implemented. Not a general Skia replacement.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

// ---------------------------------------------------------------- sk_sp
template <class T>
class sk_sp {
public:
    sk_sp() = default;
    sk_sp(std::nullptr_t) {}
    explicit sk_sp(T* raw) : _p(raw) {}
    T* get() const { return _p.get(); }
    T* operator->() const { return _p.get(); }
    T& operator*() const { return *_p; }
    explicit operator bool() const { return _p != nullptr; }
    bool operator==(std::nullptr_t) const { return _p == nullptr; }
    bool operator!=(std::nullptr_t) const { return _p != nullptr; }
private:
    std::shared_ptr<T> _p;
};

// ---------------------------------------------------------------- colour
using SkColor = uint32_t;   // ARGB, unpremultiplied
using U8CPU = unsigned;
constexpr SkColor SK_ColorWHITE = 0xFFFFFFFFu;
inline SkColor SkColorSetARGB(U8CPU a, U8CPU r, U8CPU g, U8CPU b) {
    return ((a & 0xFFu) << 24) | ((r & 0xFFu) << 16) | ((g & 0xFFu) << 8) | (b & 0xFFu);
}

enum class SkBlendMode { kSrcOver, kPlus, kModulate, kScreen };
enum class SkFilterMode { kNearest, kLinear };
enum class SkTileMode { kClamp };
struct SkSamplingOptions { SkSamplingOptions() = default; explicit SkSamplingOptions(SkFilterMode) {} };

// ---------------------------------------------------------------- geometry
struct SkPoint { float fX = 0.f, fY = 0.f; };

// Only what the app's shared headers mention (Helpers/*.hpp); none of it is drawn with.
struct SkIRect {
    int fLeft = 0, fTop = 0, fRight = 0, fBottom = 0;
    static SkIRect MakeLTRB(int l, int t, int r, int b) { return {l, t, r, b}; }
};
struct SkColor4f {
    float fR = 0.f, fG = 0.f, fB = 0.f, fA = 0.f;
    float operator[](int i) const { return (&fR)[i]; }
    float& operator[](int i) { return (&fR)[i]; }
};
class SkString {
public:
    SkString() = default;
    size_t size() const { return s_.size(); }
    const char* data() const { return s_.data(); }
    char* data() { return s_.data(); }
    const char* c_str() const { return s_.c_str(); }
    void resize(size_t n) { s_.resize(n); }
private:
    std::string s_;
};
struct SkPoint;
template <typename T> struct SkSpan { T* ptr = nullptr; size_t n = 0; };
class SkPath {};
class SkPathBuilder {
public:
    SkPathBuilder& addPolygon(SkSpan<const SkPoint>, bool) { return *this; }
    SkPathBuilder& addCircle(float, float, float) { return *this; }
};

struct SkRect {
    float fLeft = 0.f, fTop = 0.f, fRight = 0.f, fBottom = 0.f;
    static SkRect MakeLTRB(float l, float t, float r, float b) { return {l, t, r, b}; }
    static SkRect MakeXYWH(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }
};

class SkMatrix {
public:
    // x' = sx*x + kx*y + tx ; y' = ky*x + sy*y + ty
    float sx = 1.f, kx = 0.f, tx = 0.f, ky = 0.f, sy = 1.f, ty = 0.f;
    static SkMatrix I() { return {}; }
    static SkMatrix MakeAll(float scaleX, float skewX, float transX,
                            float skewY, float scaleY, float transY, float, float, float) {
        SkMatrix m; m.sx = scaleX; m.kx = skewX; m.tx = transX; m.ky = skewY; m.sy = scaleY; m.ty = transY;
        return m;
    }
    // a * b : apply b first, then a.
    static SkMatrix Concat(const SkMatrix& a, const SkMatrix& b) {
        SkMatrix m;
        m.sx = a.sx * b.sx + a.kx * b.ky;  m.kx = a.sx * b.kx + a.kx * b.sy;  m.tx = a.sx * b.tx + a.kx * b.ty + a.tx;
        m.ky = a.ky * b.sx + a.sy * b.ky;  m.sy = a.ky * b.kx + a.sy * b.sy;  m.ty = a.ky * b.tx + a.sy * b.ty + a.ty;
        return m;
    }
    void map(float x, float y, float& ox, float& oy) const {
        ox = sx * x + kx * y + tx;
        oy = ky * x + sy * y + ty;
    }
    bool mapRect(SkRect* dst, const SkRect& src) const {
        const float xs[4] = {src.fLeft, src.fRight, src.fLeft, src.fRight};
        const float ys[4] = {src.fTop, src.fTop, src.fBottom, src.fBottom};
        float lx = 0, ly = 0, hx = 0, hy = 0;
        for (int i = 0; i < 4; ++i) {
            float x, y; map(xs[i], ys[i], x, y);
            if (i == 0) { lx = hx = x; ly = hy = y; }
            else { lx = x < lx ? x : lx; hx = x > hx ? x : hx; ly = y < ly ? y : ly; hy = y > hy ? y : hy; }
        }
        *dst = {lx, ly, hx, hy};
        return true;
    }
};

// ---------------------------------------------------------------- images
// Every image gets a slot in a global table; the web player maps slot -> GL texture.
// Particle shapes keep their PNG bytes here (the player decodes them); a rig atlas
// has no bytes (the player loads that file itself).
struct ShimImageEntry {
    int width = 0, height = 0;
    std::vector<uint8_t> png;
};
inline std::vector<ShimImageEntry>& shim_images() {
    static std::vector<ShimImageEntry> v;
    return v;
}

class SkShader;
class SkImage {
public:
    SkImage(int id, int w, int h) : _id(id), _w(w), _h(h) {}
    int width() const { return _w; }
    int height() const { return _h; }
    int id() const { return _id; }
    sk_sp<SkShader> makeShader(SkTileMode, SkTileMode, const SkSamplingOptions&) const;
    static sk_sp<SkImage> Register(int w, int h, const void* png, size_t len) {
        ShimImageEntry e; e.width = w; e.height = h;
        if (png && len) e.png.assign(static_cast<const uint8_t*>(png), static_cast<const uint8_t*>(png) + len);
        shim_images().push_back(std::move(e));
        return sk_sp<SkImage>(new SkImage(static_cast<int>(shim_images().size()) - 1, w, h));
    }
private:
    int _id, _w, _h;
};

class SkShader {
public:
    explicit SkShader(const SkImage* i) : image(i) {}
    const SkImage* image;
};
inline sk_sp<SkShader> SkImage::makeShader(SkTileMode, SkTileMode, const SkSamplingOptions&) const {
    return sk_sp<SkShader>(new SkShader(this));
}

class SkData {
public:
    static sk_sp<SkData> MakeWithCopy(const void* p, size_t n) {
        auto* d = new SkData();
        d->_b.assign(static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
        return sk_sp<SkData>(d);
    }
    const void* data() const { return _b.data(); }
    size_t size() const { return _b.size(); }
private:
    std::vector<uint8_t> _b;
};

class SkCodec {
public:
    enum Result { kSuccess, kInvalidInput };
    explicit SkCodec(sk_sp<SkImage> i) : _image(std::move(i)) {}
    std::tuple<sk_sp<SkImage>, Result> getImage() { return {_image, _image ? kSuccess : kInvalidInput}; }
private:
    sk_sp<SkImage> _image;
};

namespace SkPngDecoder {
// "Decoding" here only reads the size from the PNG header and files the bytes in
// the image table; the browser does the real decode.
inline std::unique_ptr<SkCodec> Decode(const sk_sp<SkData>& data, void*) {
    if (!data || data->size() < 24) return nullptr;
    const auto* b = static_cast<const uint8_t*>(data->data());
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(b, sig, 8) != 0) return nullptr;
    const int w = (b[16] << 24) | (b[17] << 16) | (b[18] << 8) | b[19];
    const int h = (b[20] << 24) | (b[21] << 16) | (b[22] << 8) | b[23];
    if (w <= 0 || h <= 0) return nullptr;
    return std::make_unique<SkCodec>(SkImage::Register(w, h, b, data->size()));
}
}  // namespace SkPngDecoder

// ---------------------------------------------------------------- paint
class SkColorFilter {
public:
    SkColor color = SK_ColorWHITE;
    SkBlendMode mode = SkBlendMode::kModulate;
};
namespace SkColorFilters {
inline sk_sp<SkColorFilter> Blend(SkColor c, SkBlendMode m) {
    auto* f = new SkColorFilter(); f->color = c; f->mode = m;
    return sk_sp<SkColorFilter>(f);
}
}  // namespace SkColorFilters

class SkPaint {
public:
    void setShader(sk_sp<SkShader> s) { shader = std::move(s); }
    void setColorFilter(sk_sp<SkColorFilter> f) { filter = std::move(f); }
    void setAlphaf(float a) { alpha = a; }
    void setBlendMode(SkBlendMode m) { blend = m; }
    sk_sp<SkShader> shader;
    sk_sp<SkColorFilter> filter;
    float alpha = 1.f;
    SkBlendMode blend = SkBlendMode::kSrcOver;
};

class SkVertices {
public:
    enum VertexMode { kTriangles_VertexMode };
    static sk_sp<SkVertices> MakeCopy(VertexMode, int vertexCount, const SkPoint* positions,
                                      const SkPoint* texs, const SkColor* colors,
                                      int indexCount, const uint16_t* indices) {
        auto* v = new SkVertices();
        v->positions.assign(positions, positions + vertexCount);
        if (texs) v->texs.assign(texs, texs + vertexCount);
        if (colors) v->colors.assign(colors, colors + vertexCount);
        v->indices.assign(indices, indices + indexCount);
        return sk_sp<SkVertices>(v);
    }
    std::vector<SkPoint> positions, texs;
    std::vector<SkColor> colors;
    std::vector<uint16_t> indices;
};

// ---------------------------------------------------------------- recording canvas
// Output: verts = 8 floats per vertex (x, y, u, v, r, g, b, a) with uv normalised and
// colour premultiplied; indices = uint32 triangle list; batches = 4 ints each
// (image slot, additive 0/1, first index, index count). Consecutive draws that share
// image and blend are merged into one batch.
class SkCanvas {
public:
    enum SrcRectConstraint { kStrict_SrcRectConstraint, kFast_SrcRectConstraint };

    std::vector<float> verts;
    std::vector<uint32_t> indices;
    std::vector<int32_t> batches;

    void reset() { verts.clear(); indices.clear(); batches.clear(); _stack.clear(); _ctm = SkMatrix::I(); }

    void save() { _stack.push_back(_ctm); }
    void restore() { if (!_stack.empty()) { _ctm = _stack.back(); _stack.pop_back(); } }
    void concat(const SkMatrix& m) { _ctm = SkMatrix::Concat(_ctm, m); }
    void translate(float x, float y) { concat(SkMatrix::MakeAll(1, 0, x, 0, 1, y, 0, 0, 1)); }
    void scale(float x, float y) { concat(SkMatrix::MakeAll(x, 0, 0, 0, y, 0, 0, 0, 1)); }
    void rotate(float degrees) {
        const float r = degrees * 3.14159265358979323846f / 180.f, c = std::cos(r), s = std::sin(r);
        concat(SkMatrix::MakeAll(c, -s, 0, s, c, 0, 0, 0, 1));
    }

    void drawVertices(const sk_sp<SkVertices>& v, SkBlendMode, const SkPaint& paint) {
        if (!v || !paint.shader || !paint.shader->image) return;
        const SkImage* img = paint.shader->image;
        const float iw = 1.f / static_cast<float>(img->width()), ih = 1.f / static_cast<float>(img->height());
        const uint32_t base = static_cast<uint32_t>(verts.size() / 8);
        for (size_t i = 0; i < v->positions.size(); ++i) {
            float x, y; _ctm.map(v->positions[i].fX, v->positions[i].fY, x, y);
            const SkPoint t = i < v->texs.size() ? v->texs[i] : SkPoint{};
            const SkColor c = i < v->colors.size() ? v->colors[i] : SK_ColorWHITE;
            const float a = ((c >> 24) & 0xFF) / 255.f * paint.alpha;
            push(x, y, t.fX * iw, t.fY * ih,
                 ((c >> 16) & 0xFF) / 255.f * a, ((c >> 8) & 0xFF) / 255.f * a, (c & 0xFF) / 255.f * a, a);
        }
        const uint32_t first = static_cast<uint32_t>(indices.size());
        for (uint16_t i : v->indices) indices.push_back(base + i);
        batch(img->id(), paint.blend == SkBlendMode::kPlus, first, static_cast<uint32_t>(v->indices.size()));
    }

    void drawImageRect(const sk_sp<SkImage>& image, const SkRect& src, const SkRect& dst,
                       const SkSamplingOptions&, const SkPaint* paint, SrcRectConstraint) {
        if (!image) return;
        const float iw = 1.f / static_cast<float>(image->width()), ih = 1.f / static_cast<float>(image->height());
        float r = 1.f, g = 1.f, b = 1.f, a = 1.f;
        bool additive = false;
        if (paint) {
            if (paint->filter) {
                const SkColor c = paint->filter->color;
                r = ((c >> 16) & 0xFF) / 255.f; g = ((c >> 8) & 0xFF) / 255.f; b = (c & 0xFF) / 255.f;
            }
            a = paint->alpha;
            additive = paint->blend == SkBlendMode::kPlus;
        }
        const uint32_t base = static_cast<uint32_t>(verts.size() / 8);
        const float xs[4] = {dst.fLeft, dst.fRight, dst.fLeft, dst.fRight};
        const float ys[4] = {dst.fTop, dst.fTop, dst.fBottom, dst.fBottom};
        const float us[4] = {src.fLeft, src.fRight, src.fLeft, src.fRight};
        const float vs[4] = {src.fTop, src.fTop, src.fBottom, src.fBottom};
        for (int i = 0; i < 4; ++i) {
            float x, y; _ctm.map(xs[i], ys[i], x, y);
            push(x, y, us[i] * iw, vs[i] * ih, r * a, g * a, b * a, a);
        }
        const uint32_t first = static_cast<uint32_t>(indices.size());
        const uint32_t q[6] = {0, 1, 2, 2, 1, 3};
        for (uint32_t i : q) indices.push_back(base + i);
        batch(image->id(), additive, first, 6);
    }

private:
    void push(float x, float y, float u, float v, float r, float g, float b, float a) {
        const float f[8] = {x, y, u, v, r, g, b, a};
        verts.insert(verts.end(), f, f + 8);
    }
    void batch(int image, bool additive, uint32_t first, uint32_t count) {
        const size_t n = batches.size();
        if (n >= 4 && batches[n - 4] == image && batches[n - 3] == (additive ? 1 : 0) &&
            static_cast<uint32_t>(batches[n - 2] + batches[n - 1]) == first) {
            batches[n - 1] += static_cast<int32_t>(count);
            return;
        }
        batches.push_back(image); batches.push_back(additive ? 1 : 0);
        batches.push_back(static_cast<int32_t>(first)); batches.push_back(static_cast<int32_t>(count));
    }
    SkMatrix _ctm;
    std::vector<SkMatrix> _stack;
};
