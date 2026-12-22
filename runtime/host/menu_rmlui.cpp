/**
 * @file menu_rmlui.cpp
 * @brief A menu presenter (menu_int.h) that draws the model with RmlUi: relift writes the view as plain markup
 * (classes for the kinds of rows, the page tabs, the focused row's help and the hints), and the game's theme (an
 * RCSS file and its fonts) decides how it looks. RmlUi draws through a CPU renderer into the menu's own canvas, so
 * every host shows it as it shows the default presenter. Text uses relift's font reader (ttf.c), so RmlUi needs no
 * font library.
 *
 * Built only when relift's build has RmlUi's source (runtime_link.rs); then the program uses it when it ships a theme
 * (menu/ beside it, read through rl_asset_load): theme.rcss, fonts.txt (one font per line: "<family> <weight>
 * <normal|italic> <file>", the file relative to the folder) and menu.txt (configure below).
 */
extern "C" {
#include "core.h"
#include "menu_int.h"
#include "png.h"
#include "ttf.h"
}

#include <RmlUi/Core.h>
#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/FontEngineInterface.h>
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/SystemInterface.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

/* ---- the system */

class System final : public Rml::SystemInterface {
public:
    double GetElapsedTime() override
    {
        using namespace std::chrono;
        return duration<double>(steady_clock::now() - start_).count();
    }
    bool LogMessage(Rml::Log::Type type, const Rml::String &message) override
    {
        int level = type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT ? RL_LOG_WARN
                    : type == Rml::Log::LT_WARNING                            ? RL_LOG_WARN
                                                                              : RL_LOG_DEBUG;
        rl_log(level, "menu", "rmlui: %s", message.c_str());
        return true;
    }

private:
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

/* ---- drawing on the canvas */

struct Texture {
    int w = 0, h = 0;
    std::vector<uint8_t> px; /* premultiplied RGBA8 */
    /** @brief Sampled between texels (a theme's picture); glyphs are drawn texel for pixel. */
    bool linear = false;
};

bool read_file(const std::string &path, std::vector<uint8_t> &out);

struct Geometry {
    std::vector<Rml::Vertex> v;
    std::vector<int> i;
};

class Canvas final : public Rml::RenderInterface {
public:
    rl_tp_canvas *cv = nullptr;

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override
    {
        auto *g = new Geometry;
        g->v.assign(vertices.begin(), vertices.end());
        g->i.assign(indices.begin(), indices.end());
        return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
    }
    void ReleaseGeometry(Rml::CompiledGeometryHandle h) override { delete reinterpret_cast<Geometry *>(h); }
    void RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f t, Rml::TextureHandle tex) override
    {
        const Geometry *g = reinterpret_cast<const Geometry *>(h);
        const Texture *x = reinterpret_cast<const Texture *>(tex);
        for (size_t k = 0; k + 2 < g->i.size(); k += 3)
            triangle(g->v[(size_t)g->i[k]], g->v[(size_t)g->i[k + 1]], g->v[(size_t)g->i[k + 2]], t, x);
    }
    /** @brief A theme's picture (a PNG beside its style sheet), premultiplied, sampled between texels. */
    Rml::TextureHandle LoadTexture(Rml::Vector2i &dims, const Rml::String &source) override
    {
        std::vector<uint8_t> file;
        uint32_t w = 0, h = 0;
        uint8_t *rgba = read_file(source, file) ? rl_png_read_rgba(file.data(), file.size(), &w, &h) : nullptr;
        if (!rgba) {
            rl_log(RL_LOG_WARN, "menu", "rmlui: no picture %s (a PNG the reader knows)", source.c_str());
            dims = { 0, 0 };
            return 0;
        }
        auto *x = new Texture;
        x->w = (int)w;
        x->h = (int)h;
        x->linear = true;
        x->px.assign(rgba, rgba + (size_t)w * h * 4);
        free(rgba);
        for (size_t i = 0; i < x->px.size(); i += 4)
            for (int k = 0; k < 3; k++)
                x->px[i + (size_t)k] = (uint8_t)((x->px[i + (size_t)k] * x->px[i + 3] + 127) / 255);
        dims = { (int)w, (int)h };
        return reinterpret_cast<Rml::TextureHandle>(x);
    }
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dims) override
    {
        auto *x = new Texture;
        x->w = dims.x;
        x->h = dims.y;
        x->px.assign(src.begin(), src.end());
        return reinterpret_cast<Rml::TextureHandle>(x);
    }
    void ReleaseTexture(Rml::TextureHandle h) override { delete reinterpret_cast<Texture *>(h); }
    void EnableScissorRegion(bool on) override { scissor_ = on; }
    void SetScissorRegion(Rml::Rectanglei r) override { clip_ = r; }
    /** @brief A theme's transform (rotate, scale): applied to each vertex as it is drawn (2D: z is 0). */
    void SetTransform(const Rml::Matrix4f *m) override
    {
        transformed_ = m != nullptr;
        if (m)
            transform_ = *m;
    }

private:
    bool scissor_ = false;
    Rml::Rectanglei clip_;
    bool transformed_ = false;
    Rml::Matrix4f transform_;

    /** @brief A vertex's place on the canvas: moved by t, then the transform's. */
    Rml::Vector2f place(const Rml::Vertex &v, Rml::Vector2f t) const
    {
        Rml::Vector2f p = v.position + t;
        if (!transformed_)
            return p;
        Rml::Vector4f q = transform_ * Rml::Vector4f(p.x, p.y, 0, 1);
        return q.w != 0 ? Rml::Vector2f(q.x / q.w, q.y / q.w) : Rml::Vector2f(q.x, q.y);
    }

    /** @brief Texture t at (u, v): the nearest texel, or the four round it blended (a linear texture), clamped. */
    static void sample(const Texture &t, float u, float v, float out[4])
    {
        auto at = [&](int x, int y) {
            x = std::clamp(x, 0, t.w - 1);
            y = std::clamp(y, 0, t.h - 1);
            return &t.px[((size_t)y * (size_t)t.w + (size_t)x) * 4];
        };
        if (!t.linear) {
            const uint8_t *p = at((int)std::floor(u * (float)t.w), (int)std::floor(v * (float)t.h));
            for (int k = 0; k < 4; k++)
                out[k] = p[k];
            return;
        }
        float x = u * (float)t.w - 0.5f, y = v * (float)t.h - 0.5f;
        int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
        float fx = x - (float)x0, fy = y - (float)y0;
        const uint8_t *a = at(x0, y0), *b = at(x0 + 1, y0), *c = at(x0, y0 + 1), *d = at(x0 + 1, y0 + 1);
        for (int k = 0; k < 4; k++)
            out[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
    }

    static float edge(float ax, float ay, float bx, float by, float px, float py)
    {
        return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    }

    /** @brief Fills a triangle: pixel centres inside it (top-left rule on shared edges), colour and texture
     * interpolated, blended premultiplied over the canvas. */
    void triangle(const Rml::Vertex &a, const Rml::Vertex &b, const Rml::Vertex &c, Rml::Vector2f t,
                  const Texture *tex)
    {
        Rml::Vector2f pa = place(a, t), pb = place(b, t), pc = place(c, t);
        float ax = pa.x, ay = pa.y, bx = pb.x, by = pb.y, cx = pc.x, cy = pc.y;
        float area = edge(ax, ay, bx, by, cx, cy);
        if (area == 0)
            return;
        const Rml::Vertex *v0 = &a, *v1 = &b, *v2 = &c;
        if (area < 0) {
            std::swap(bx, cx);
            std::swap(by, cy);
            std::swap(v1, v2);
            area = -area;
        }
        int x0 = (int)std::floor(std::min({ ax, bx, cx })), x1 = (int)std::ceil(std::max({ ax, bx, cx }));
        int y0 = (int)std::floor(std::min({ ay, by, cy })), y1 = (int)std::ceil(std::max({ ay, by, cy }));
        int lx = 0, ly = 0, hx = (int)cv->w, hy = (int)cv->h;
        if (scissor_) {
            lx = std::max(lx, clip_.Left());
            ly = std::max(ly, clip_.Top());
            hx = std::min(hx, clip_.Right());
            hy = std::min(hy, clip_.Bottom());
        }
        x0 = std::max(x0, lx);
        y0 = std::max(y0, ly);
        x1 = std::min(x1, hx);
        y1 = std::min(y1, hy);
        /* top-left rule: an edge owns the pixels on it when it is a top edge or a left edge */
        auto bias = [](float ex, float ey, float fx, float fy) {
            float dx = fx - ex, dy = fy - ey;
            return (dy < 0 || (dy == 0 && dx > 0)) ? 0.0f : -1e-6f;
        };
        float b0 = bias(bx, by, cx, cy), b1 = bias(cx, cy, ax, ay), b2 = bias(ax, ay, bx, by);
        for (int y = y0; y < y1; y++) {
            float py = (float)y + 0.5f;
            uint8_t *row = cv->px + (size_t)y * cv->w * 4;
            for (int x = x0; x < x1; x++) {
                float px = (float)x + 0.5f;
                float w0 = edge(bx, by, cx, cy, px, py), w1 = edge(cx, cy, ax, ay, px, py),
                      w2 = edge(ax, ay, bx, by, px, py);
                if (w0 + b0 < 0 || w1 + b1 < 0 || w2 + b2 < 0)
                    continue;
                w0 /= area;
                w1 /= area;
                w2 /= area;
                float col[4];
                for (int k = 0; k < 4; k++)
                    col[k] = (w0 * v0->colour[k] + w1 * v1->colour[k] + w2 * v2->colour[k]) / 255.0f;
                if (tex && tex->w > 0) {
                    float u = w0 * v0->tex_coord.x + w1 * v1->tex_coord.x + w2 * v2->tex_coord.x;
                    float v = w0 * v0->tex_coord.y + w1 * v1->tex_coord.y + w2 * v2->tex_coord.y;
                    float s[4];
                    sample(*tex, u, v, s);
                    for (int k = 0; k < 4; k++)
                        col[k] *= s[k] / 255.0f;
                }
                if (col[3] <= 0)
                    continue;
                uint8_t *d = row + (size_t)x * 4;
                float q = 1 - col[3];
                for (int k = 0; k < 4; k++)
                    d[k] = (uint8_t)std::min(255.0f, col[k] * 255.0f + d[k] * q + 0.5f);
            }
        }
    }
};

/* ---- text, with relift's font reader */

struct Face {
    std::vector<uint8_t> data;
    rl_ttf ttf{};
    std::string family;
    Rml::Style::FontStyle style;
    Rml::Style::FontWeight weight;
};

struct Glyph {
    int ax = 0, ay = 0, w = 0, h = 0; /* in the atlas */
    int bx = 0, by = 0;               /* bitmap offset from the pen on the baseline */
    float advance = 0;
};

constexpr int ATLAS = 1024;

/**
 * @brief RmlUi hands the font engine whole font sizes (it truncates the computed size), which moves text by up to a
 * pixel per letter from a theme's fractional sizes. So the presenter asks for every size in steps of 1/FONT_STEPS of a
 * pixel: Files scales each font-size of a style sheet by FONT_STEPS, and the engine divides it back.
 */
constexpr int FONT_STEPS = 64;

struct Handle {
    Face *face = nullptr;
    int size = 0;
    float px = 0;
    Rml::FontMetrics metrics{};
    std::unordered_map<Rml::Character, Glyph> glyphs;
    std::vector<uint8_t> atlas;
    int pen_x = 1, pen_y = 1, row_h = 0;
    int version = 1;
    bool texture_stale = true;
    Rml::CallbackTexture texture;
};

class Fonts final : public Rml::FontEngineInterface {
public:
    bool LoadFontFace(const Rml::String &file, int, bool, Rml::Style::FontWeight weight) override
    {
        return load_file(file, "", Rml::Style::FontStyle::Normal, weight);
    }
    bool LoadFontFace(const Rml::String &file, int, const Rml::String &family, Rml::Style::FontStyle style,
                      Rml::Style::FontWeight weight, bool) override
    {
        return load_file(file, family, style, weight);
    }
    bool LoadFontFace(Rml::Span<const Rml::byte> data, int, const Rml::String &family, Rml::Style::FontStyle style,
                      Rml::Style::FontWeight weight, bool) override
    {
        return add(std::vector<uint8_t>(data.begin(), data.end()), family, style, weight);
    }

    bool load_file(const std::string &path, const std::string &family, Rml::Style::FontStyle style,
                   Rml::Style::FontWeight weight)
    {
        FILE *f = std::fopen(path.c_str(), "rb");
        if (!f) {
            rl_log(RL_LOG_WARN, "menu", "rmlui: no font %s", path.c_str());
            return false;
        }
        std::vector<uint8_t> d;
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
            d.insert(d.end(), buf, buf + n);
        std::fclose(f);
        return add(std::move(d), family, style, weight);
    }

    Rml::FontFaceHandle GetFontFaceHandle(const Rml::String &family, Rml::Style::FontStyle style,
                                          Rml::Style::FontWeight weight, int size) override
    {
        Face *best = nullptr;
        int score = 1 << 30;
        for (auto &f : faces_) {
            int s = (lower(f->family) == lower(family) ? 0 : 100000) + (f->style == style ? 0 : 10000) +
                    std::abs((int)f->weight - (int)weight);
            if (s < score) {
                score = s;
                best = f.get();
            }
        }
        if (!best)
            return 0;
        for (auto &h : handles_)
            if (h->face == best && h->size == size)
                return reinterpret_cast<Rml::FontFaceHandle>(h.get());
        auto h = std::make_unique<Handle>();
        h->face = best;
        h->size = size;
        h->px = (float)size / FONT_STEPS;
        float asc, desc;
        rl_ttf_metrics(&best->ttf, h->px, &asc, &desc);
        h->metrics.size = (int)std::lround(h->px);
        h->metrics.ascent = asc;
        h->metrics.descent = -desc;
        h->metrics.line_spacing = asc - desc;
        rl_ttf_bitmap b;
        uint32_t xg = rl_ttf_glyph(&best->ttf, 'x');
        h->metrics.x_height = rl_ttf_render(&best->ttf, xg, h->px, 0, &b) ? (float)b.h : h->px * 0.5f;
        if (b.px)
            free(b.px);
        h->metrics.underline_position = h->metrics.descent * 0.4f;
        h->metrics.underline_thickness = std::max(1.0f, h->px / 16.0f);
        h->metrics.has_ellipsis = rl_ttf_glyph(&best->ttf, 0x2026) != 0;
        h->atlas.assign((size_t)ATLAS * ATLAS * 4, 0);
        handles_.push_back(std::move(h));
        return reinterpret_cast<Rml::FontFaceHandle>(handles_.back().get());
    }

    Rml::FontEffectsHandle PrepareFontEffects(Rml::FontFaceHandle, const Rml::FontEffectList &) override { return 0; }
    const Rml::FontMetrics &GetFontMetrics(Rml::FontFaceHandle h) override
    {
        return reinterpret_cast<Handle *>(h)->metrics;
    }

    int GetStringWidth(Rml::FontFaceHandle hh, Rml::StringView s, const Rml::TextShapingContext &ctx,
                       Rml::Character) override
    {
        Handle *h = reinterpret_cast<Handle *>(hh);
        float w = 0;
        for (auto it = Rml::StringIteratorU8(s); it; ++it)
            w += glyph(h, *it).advance + ctx.letter_spacing;
        return (int)std::lround(w);
    }

    int GenerateString(Rml::RenderManager &rm, Rml::FontFaceHandle hh, Rml::FontEffectsHandle, Rml::StringView s,
                       Rml::Vector2f pos, Rml::ColourbPremultiplied colour, float, const Rml::TextShapingContext &ctx,
                       Rml::TexturedMeshList &out) override
    {
        Handle *h = reinterpret_cast<Handle *>(hh);
        /* every glyph first, so the atlas the meshes point at holds them all */
        for (auto it = Rml::StringIteratorU8(s); it; ++it)
            glyph(h, *it);
        if (h->texture_stale || !h->texture) {
            h->texture_stale = false;
            Handle *self = h;
            h->texture = rm.MakeCallbackTexture([self](const Rml::CallbackTextureInterface &ti) {
                return ti.GenerateTexture(Rml::Span<const Rml::byte>(self->atlas.data(), self->atlas.size()),
                                          { ATLAS, ATLAS });
            });
        }
        out.resize(1);
        out[0].texture = h->texture;
        Rml::Mesh &m = out[0].mesh;
        float pen = 0;
        float bx0 = std::round(pos.x), by0 = std::round(pos.y);
        for (auto it = Rml::StringIteratorU8(s); it; ++it) {
            const Glyph &g = glyph(h, *it);
            if (g.w > 0) {
                float x = std::round(bx0 + pen) + (float)g.bx, y = by0 + (float)g.by;
                int base = (int)m.vertices.size();
                const float u0 = (float)g.ax / ATLAS, v0 = (float)g.ay / ATLAS;
                const float u1 = (float)(g.ax + g.w) / ATLAS, v1 = (float)(g.ay + g.h) / ATLAS;
                m.vertices.push_back({ { x, y }, colour, { u0, v0 } });
                m.vertices.push_back({ { x + (float)g.w, y }, colour, { u1, v0 } });
                m.vertices.push_back({ { x + (float)g.w, y + (float)g.h }, colour, { u1, v1 } });
                m.vertices.push_back({ { x, y + (float)g.h }, colour, { u0, v1 } });
                for (int k : { 0, 1, 2, 0, 2, 3 })
                    m.indices.push_back(base + k);
            }
            pen += g.advance + ctx.letter_spacing;
        }
        return (int)std::lround(pen);
    }

    int GetVersion(Rml::FontFaceHandle h) override { return reinterpret_cast<Handle *>(h)->version; }
    void ReleaseFontResources() override
    {
        for (auto &h : handles_)
            h->texture.Release();
        handles_.clear();
    }

private:
    std::vector<std::unique_ptr<Face>> faces_;
    std::vector<std::unique_ptr<Handle>> handles_;

    static std::string lower(std::string s)
    {
        for (auto &c : s)
            c = (char)std::tolower((unsigned char)c);
        return s;
    }

    bool add(std::vector<uint8_t> d, const std::string &family, Rml::Style::FontStyle style,
             Rml::Style::FontWeight weight)
    {
        auto f = std::make_unique<Face>();
        f->data = std::move(d);
        if (!rl_ttf_init(&f->ttf, f->data.data(), f->data.size())) {
            rl_log(RL_LOG_WARN, "menu", "rmlui: not a font the reader knows (%s)", family.c_str());
            return false;
        }
        f->family = family;
        f->style = style;
        f->weight = weight;
        faces_.push_back(std::move(f));
        return true;
    }

    /** @brief The glyph of c at h's size, drawn into h's atlas the first time. */
    const Glyph &glyph(Handle *h, Rml::Character c)
    {
        auto it = h->glyphs.find(c);
        if (it != h->glyphs.end())
            return it->second;
        Glyph g;
        uint32_t id = rl_ttf_glyph(&h->face->ttf, (uint32_t)c);
        g.advance = rl_ttf_advance(&h->face->ttf, id, h->px);
        rl_ttf_bitmap b;
        if (rl_ttf_render(&h->face->ttf, id, h->px, 0, &b)) {
            if (h->pen_x + (int)b.w + 1 > ATLAS) {
                h->pen_x = 1;
                h->pen_y += h->row_h + 1;
                h->row_h = 0;
            }
            if (h->pen_y + (int)b.h + 1 <= ATLAS) {
                g.ax = h->pen_x;
                g.ay = h->pen_y;
                g.w = (int)b.w;
                g.h = (int)b.h;
                g.bx = b.x;
                g.by = b.y;
                for (uint32_t y = 0; y < b.h; y++)
                    for (uint32_t x = 0; x < b.w; x++) {
                        uint8_t a = b.px[y * b.w + x];
                        uint8_t *p = &h->atlas[(((size_t)g.ay + y) * ATLAS + (size_t)g.ax + x) * 4];
                        p[0] = p[1] = p[2] = p[3] = a; /* white, premultiplied */
                    }
                h->pen_x += g.w + 1;
                h->row_h = std::max(h->row_h, g.h);
                h->texture_stale = true;
                h->version++;
            }
            free(b.px);
        }
        return h->glyphs.emplace(c, g).first->second;
    }
};

/* ---- the presenter */

/** @brief The bytes of a theme file: an absolute path as it is, else through rl_asset_load (beside the program, in
 * its package). */
bool read_file(const std::string &path, std::vector<uint8_t> &out)
{
    out.clear();
    if (!path.empty() && path[0] == '/') {
        FILE *f = std::fopen(path.c_str(), "rb");
        if (!f)
            return false;
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
            out.insert(out.end(), buf, buf + n);
        std::fclose(f);
        return true;
    }
    size_t n = 0;
    void *d = rl_asset_load(path.c_str(), &n);
    if (!d)
        return false;
    out.assign((uint8_t *)d, (uint8_t *)d + n);
    free(d);
    return true;
}

/** @brief RmlUi's files (the theme's style sheet) through read_file. */
class Files final : public Rml::FileInterface {
public:
    Rml::FileHandle Open(const Rml::String &path) override
    {
        auto *f = new File;
        if (!read_file(path, f->data)) {
            delete f;
            return 0;
        }
        if (path.size() > 5 && path.compare(path.size() - 5, 5, ".rcss") == 0)
            f->data = fine_font_sizes(f->data);
        return reinterpret_cast<Rml::FileHandle>(f);
    }

    /**
     * @brief The style sheet with its font sizes in FONT_STEPS (see FONT_STEPS) and what is relative to a font size
     * kept as it was: each absolute font-size times FONT_STEPS; a unitless or percent line-height, and every em or
     * rem length, divided by it; and the initial line-height (1.2) given to body divided by it too.
     */
    static std::vector<uint8_t> fine_font_sizes(const std::vector<uint8_t> &in)
    {
        std::string s(in.begin(), in.end()), out = "body { line-height: " + number(1.2 / FONT_STEPS) + "; }\n";
        for (size_t c; (c = s.find("/*")) != std::string::npos;) {
            size_t e = s.find("*/", c + 2);
            s.erase(c, e == std::string::npos ? std::string::npos : e + 2 - c);
        }
        size_t i = 0;
        while (i < s.size()) {
            size_t open = s.find('{', i);
            if (open == std::string::npos)
                break;
            out.append(s, i, open + 1 - i);
            i = open + 1;
            size_t next = s.find_first_of(";{}", i);
            if (next != std::string::npos && s[next] == '{')
                continue;
            while (i < s.size() && s[i] != '}') {
                size_t end = s.find_first_of(";}", i);
                if (end == std::string::npos)
                    end = s.size();
                std::string decl = s.substr(i, end - i);
                size_t colon = decl.find(':');
                if (colon == std::string::npos) {
                    out += decl;
                } else {
                    std::string name = decl.substr(0, colon);
                    name.erase(0, name.find_first_not_of(" \t\r\n"));
                    name.erase(name.find_last_not_of(" \t\r\n") + 1);
                    out += decl.substr(0, colon + 1) + scaled_value(name, decl.substr(colon + 1));
                }
                i = end;
                if (i < s.size() && s[i] == ';')
                    out += s[i++];
            }
            while (i < s.size() && s[i] == '}')
                out += s[i++];
        }
        out.append(s, std::min(i, s.size()), std::string::npos);
        return std::vector<uint8_t>(out.begin(), out.end());
    }

    static std::string number(double v)
    {
        char b[64];
        std::snprintf(b, sizeof b, "%.9g", v);
        return b;
    }

    /** @brief One declaration's value with its numbers scaled as fine_font_sizes says. */
    static std::string scaled_value(const std::string &name, const std::string &v)
    {
        std::string out;
        size_t i = 0;
        while (i < v.size()) {
            bool starts = (std::isdigit((unsigned char)v[i]) || (v[i] == '.' && i + 1 < v.size() &&
                                                                  std::isdigit((unsigned char)v[i + 1]))) &&
                          (i == 0 || !(std::isalnum((unsigned char)v[i - 1]) || v[i - 1] == '#' || v[i - 1] == '-' ||
                                       v[i - 1] == '_'));
            if (!starts) {
                out += v[i++];
                continue;
            }
            size_t e = i;
            while (e < v.size() && (std::isdigit((unsigned char)v[e]) || v[e] == '.'))
                e++;
            size_t u = e;
            while (u < v.size() && (std::isalpha((unsigned char)v[u]) || v[u] == '%'))
                u++;
            std::string unit = v.substr(e, u - e);
            double x = std::atof(v.substr(i, e - i).c_str());
            bool relative = unit == "em" || unit == "rem";
            if (name == "font-size") {
                if (!relative && unit != "%")
                    x *= FONT_STEPS;
            } else if (relative || (name == "line-height" && (unit.empty() || unit == "%"))) {
                x /= FONT_STEPS;
            }
            out += number(x) + unit;
            i = u;
        }
        return out;
    }
    void Close(Rml::FileHandle h) override { delete reinterpret_cast<File *>(h); }
    size_t Read(void *buffer, size_t size, Rml::FileHandle h) override
    {
        File *f = reinterpret_cast<File *>(h);
        size_t n = std::min(size, f->data.size() - f->at);
        std::memcpy(buffer, f->data.data() + f->at, n);
        f->at += n;
        return n;
    }
    bool Seek(Rml::FileHandle h, long offset, int origin) override
    {
        File *f = reinterpret_cast<File *>(h);
        long base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? (long)f->at : (long)f->data.size();
        long at = base + offset;
        if (at < 0 || at > (long)f->data.size())
            return false;
        f->at = (size_t)at;
        return true;
    }
    size_t Tell(Rml::FileHandle h) override { return reinterpret_cast<File *>(h)->at; }

private:
    struct File {
        std::vector<uint8_t> data;
        size_t at = 0;
    };
};

struct Hit {
    float x0, y0, x1, y1;
    int kind, index;
};

/** @brief A tab of the theme's strip: its title and the settings page it shows. */
struct Tab {
    std::string title, page;
};

/**
 * @brief A hint of the theme's footer or of its compact bar: its words ({title}: the focused row's; {enter}: its
 * enter label, else Open), its keys, and when it shows: always (""), or any of "|"-separated conditions: "value" (the
 * focused row changes with Left and Right), "value-only" (and has no enter label), "action" (Enter presses it),
 * "enter" (it has an enter label), "sub" (on a page a row opened), "top" (on a tab's page), "cards" (on a page of
 * cards), "editing" (an edit step runs), "available" (the focused row's value is available); terms joined by "&"
 * must all hold, and a term after "!" must not.
 */
struct Hint {
    std::string label;
    std::vector<std::string> keys;
    std::string when;
};

/**
 * @brief A page the theme draws as cards (`cards`): whole pages of them under the section tabs, as many to a row as
 * fit the longest title (at most cols), with a strip under them (the page, the range, Enter's button). Lengths in dp:
 * the gap between cards, the room a card needs beside its title, a card's least width, and the pitch of a row of
 * cards with values and without (no value available: bare).
 */
struct Cards {
    std::string page;
    int cols = 5;
    float gap = 0, pad = 0, min = 0, pitch = 0, pitch_bare = 0;
};

/** @brief A page of cards as drawn: columns, cards on a page, a card's pitch across and down and the gap, in pixels. */
struct Grid {
    int cols = 0, per = 0;
    float across = 0, down = 0, gap = 0;
};

/** @brief An action row the theme draws as a spinner of another setting (Left and Right step it, the action applies). */
struct Spin {
    std::string key, shows;
};

/** @brief A row the theme draws as a button with its own words (a setting whose choices open from it). */
struct Button {
    std::string key, label;
};

struct State {
    bool ready = false, failed = false, configured = false;
    std::string theme = "menu";
    System system;
    Canvas canvas;
    Fonts fonts;
    Files files;
    Rml::Context *context = nullptr;
    Rml::ElementDocument *doc = nullptr;
    std::string body;
    std::vector<Hit> hits;
    bool drew_default = false;
    /* the theme's menu.txt */
    std::vector<Tab> tabs;
    std::vector<std::string> tab_keys;
    std::vector<Hint> hints, compact_hints;
    std::string compact_tabs;
    std::vector<Button> buttons, enter_labels;
    /** @brief Rows drawn as a page link (`opener <key>`): an empty well with a right arrow. */
    std::vector<std::string> openers;
    std::vector<std::string> filter_pages;
    std::vector<Button> formats;
    /** @brief `stepper` lines: number rows shown as a stepped value, without the bar. */
    std::vector<std::string> steppers;
    std::vector<Cards> cards;
    std::string cards_note, cards_width, editing_label;
    std::vector<Button> unavailable, enter_edit, enter_toggle, help_when;
    float filters_fit[4] = { 0, 0, 0, 0 };
    float filters_min_px = 0;
    /** @brief More helps help_fit fits (`help_fit_text`): room below the words (dp), a title, and words. */
    struct FitText {
        float extra;
        std::string title, words;
    };
    std::vector<FitText> fit_texts;
    /** @brief The banner's logo (`logo`): its picture, words, and how it fits (dp). */
    std::string logo_file, logo_name;
    float logo_inset = 0, logo_least = 0, logo_step = 0, logo_gap = 0;
    int help_shadow = 0;
    bool help_fit = false;
    bool live_backdrop = false;
    std::vector<Spin> spinners;
    std::string version;
    bool spins = false;

    ~State()
    {
        /* RmlUi lets go of the interfaces before they are destroyed */
        if (ready) {
            fonts.ReleaseFontResources();
            Rml::Shutdown();
        }
    }
};

State &S()
{
    static State s;
    return s;
}

std::string esc(const char *s)
{
    std::string o;
    for (; s && *s; s++) {
        switch (*s) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        default: o += *s;
        }
    }
    return o;
}

std::vector<std::string> lines_of(const std::string &path)
{
    std::vector<uint8_t> d;
    std::vector<std::string> out;
    if (!read_file(path, d))
        return out;
    std::string cur;
    for (uint8_t c : d) {
        if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        } else if (c != '\r') {
            cur += (char)c;
        }
    }
    if (!cur.empty())
        out.push_back(cur);
    return out;
}

std::vector<std::string> words(const std::string &l)
{
    std::vector<std::string> w;
    std::string cur;
    for (char c : l) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty())
                w.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty())
        w.push_back(cur);
    return w;
}

/** @brief The rest of line l after its first n words. */
std::string rest(const std::string &l, int n)
{
    size_t i = 0;
    for (int k = 0; k < n; k++) {
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
            i++;
        while (i < l.size() && l[i] != ' ' && l[i] != '\t')
            i++;
    }
    while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
        i++;
    return l.substr(i);
}

/**
 * @brief Reads the theme's menu.txt, one item per line: `tab <page> <title>` (the strip's tabs in order: the settings
 * page each shows; with none, every page), `tab_keys <before> <after>`, `hint <words> = <key> [key] [if value|action]`
 * (the footer; {title} in the words is the focused row's), `version <text>`, `button <setting key> <words>` (a setting
 * drawn as a button that opens its choices), `spin <action key> <choice key>` (an action row drawn as a spinner of the
 * choice setting), `opener <setting key>` (an action row that opens a page, drawn as .row.page with an empty
 * .spin.opener well and its right arrow), `spin_choices` (Left and Right step a choice row's value, and turn a switch
 * off and on), and
 * `enter_label <setting key> <words>` (what Enter does on that row, for a hint's {enter}), `filters <page>` (the page
 * shows one of its sections at a time, from tabs of them over its rows: #filters), `format <key prefix>[=<value>]
 * <words>` (how a row's value reads: the first that matches the key and, when given, the value; the words are a
 * rl_menu_format template: {value}, {value:.2f}, {percent}, {size}), `stepper <key prefix>` (a number row shown as a
 * stepped value with arrows, without its bar), `help_shadow <n>` (n .help-shadow layers before #help in #helpbox, for a soft shadow drawn
 * as layers), `help_fit` (on a tab's page #helpbox is as tall as the tallest help of the settings screen, centred), and
 * `compact_hint` (as hint) and `compact_tabs <words>` (after the page's title) for the compact bar, which a theme with
 * compact hints draws (RL_MENU_COMPACT).
 *
 * Pages of cards: `cards <page> <columns> <gap> <pad> <min> <pitch> <bare pitch>` (see Cards), `cards_note <words>`
 * (over the cards when no value is available), `cards_width <words>` (Enter's button in the strip is as wide as these
 * words), `filters_fit <pad> <gap> <small pad> <small gap> <least font px>` (the section tabs kept on one line: their
 * padding and gap made small, then their text, as far as needed; dp). What Enter does on a number row and how it
 * reads take patterns, `<key>` (that setting), `<prefix_>` or `<prefix>=<value>` (the settings it starts, at that
 * value): `unavailable <pattern>` (no value now: Enter does nothing), `enter_edit <pattern>` (Enter starts an edit
 * step), `enter_toggle <pattern>` (Enter turns it between 0 and 1), `editing_label <words>` (a hint's {enter} in an
 * edit step) and `help_when <pattern> <words>` (the help's words for such a row). `enter_label` takes patterns too.
 *
 * `help_fit_text <room> <title> = <words>`: another help help_fit makes room for (a row the game's look has that
 * relift does not, as its help box shows it): its title, its words (\n ends a line) and room dp tall under them.
 *
 * `logo <picture> <inset> <least> <step> <gap> <words>`: on a tab's page, #logo at the banner's left: the picture (a PNG
 * in the theme's folder, as tall as 1.25 of the words' size) and #logo-name (the words) after a gap, made smaller by
 * step until they fit the room left of the first tab less inset, and not drawn when not even least does (dp).
 */
void configure(State &s)
{
    if (s.configured)
        return;
    s.configured = true;
    for (const std::string &l : lines_of(s.theme + "/menu.txt")) {
        std::vector<std::string> w = words(l);
        if (w.empty() || w[0][0] == '#')
            continue;
        if (w[0] == "tab" && w.size() >= 3)
            s.tabs.push_back({ rest(l, 2), w[1] });
        else if (w[0] == "tab_keys")
            s.tab_keys.assign(w.begin() + 1, w.end());
        else if (w[0] == "version")
            s.version = rest(l, 1);
        else if (w[0] == "button" && w.size() >= 3)
            s.buttons.push_back({ w[1], rest(l, 2) });
        else if (w[0] == "opener" && w.size() >= 2)
            s.openers.push_back(w[1]);
        else if (w[0] == "spin" && w.size() >= 3)
            s.spinners.push_back({ w[1], w[2] });
        else if (w[0] == "spin_choices")
            s.spins = true;
        else if (w[0] == "enter_label" && w.size() >= 3)
            s.enter_labels.push_back({ w[1], rest(l, 2) });
        else if (w[0] == "help_fit")
            s.help_fit = true;
        else if (w[0] == "live_backdrop" && w.size() == 1)
            s.live_backdrop = true;
        else if (w[0] == "help_shadow" && w.size() >= 2)
            s.help_shadow = std::clamp(std::atoi(w[1].c_str()), 0, 32);
        else if (w[0] == "format" && w.size() >= 3)
            s.formats.push_back({ w[1], rest(l, 2) });
        else if (w[0] == "stepper" && w.size() >= 2)
            s.steppers.push_back(w[1]);
        else if (w[0] == "filters" && w.size() >= 2)
            s.filter_pages.push_back(rest(l, 1));
        else if (w[0] == "compact_tabs")
            s.compact_tabs = rest(l, 1);
        else if (w[0] == "cards" && w.size() >= 8)
            s.cards.push_back({ w[1], std::atoi(w[2].c_str()), (float)std::atof(w[3].c_str()),
                                (float)std::atof(w[4].c_str()), (float)std::atof(w[5].c_str()),
                                (float)std::atof(w[6].c_str()), (float)std::atof(w[7].c_str()) });
        else if (w[0] == "help_fit_text" && w.size() >= 4) {
            std::string r = rest(l, 2);
            size_t eq = r.find(" = ");
            if (eq != std::string::npos)
                s.fit_texts.push_back({ (float)std::atof(w[1].c_str()), r.substr(0, eq), r.substr(eq + 3) });
        } else if (w[0] == "logo" && w.size() >= 7) {
            s.logo_file = w[1];
            s.logo_inset = (float)std::atof(w[2].c_str());
            s.logo_least = (float)std::atof(w[3].c_str());
            s.logo_step = (float)std::atof(w[4].c_str());
            s.logo_gap = (float)std::atof(w[5].c_str());
            s.logo_name = rest(l, 6);
        } else if (w[0] == "cards_note")
            s.cards_note = rest(l, 1);
        else if (w[0] == "cards_width")
            s.cards_width = rest(l, 1);
        else if (w[0] == "editing_label")
            s.editing_label = rest(l, 1);
        else if (w[0] == "filters_fit" && w.size() >= 6) {
            for (int k = 0; k < 4; k++)
                s.filters_fit[k] = (float)std::atof(w[(size_t)k + 1].c_str());
            s.filters_min_px = (float)std::atof(w[5].c_str());
        } else if (w[0] == "unavailable" && w.size() >= 2)
            s.unavailable.push_back({ w[1], "" });
        else if (w[0] == "enter_edit" && w.size() >= 2)
            s.enter_edit.push_back({ w[1], "" });
        else if (w[0] == "enter_toggle" && w.size() >= 2)
            s.enter_toggle.push_back({ w[1], "" });
        else if (w[0] == "help_when" && w.size() >= 3)
            s.help_when.push_back({ w[1], rest(l, 2) });
        else if (w[0] == "hint" || w[0] == "compact_hint") {
            std::string r = rest(l, 1);
            size_t eq = r.find(" = ");
            if (eq == std::string::npos)
                continue;
            Hint h{ r.substr(0, eq), words(r.substr(eq + 3)), "" };
            if (h.keys.size() >= 2 && h.keys[h.keys.size() - 2] == "if") {
                h.when = h.keys.back();
                h.keys.resize(h.keys.size() - 2);
            }
            (w[0] == "hint" ? s.hints : s.compact_hints).push_back(h);
        }
    }
}

const rl_setting_def *compact_key_def();

/** @brief Loads the theme's fonts (fonts.txt) and starts RmlUi; false (once, logged) when it cannot. */
bool start(rl_menu_model *m)
{
    State &s = S();
    if (s.ready || s.failed)
        return s.ready;
    s.failed = true;
    std::vector<uint8_t> probe;
    if (!read_file(s.theme + "/theme.rcss", probe))
        return false; /* no theme: the default presenter draws */
    configure(s);
    Rml::SetSystemInterface(&s.system);
    Rml::SetRenderInterface(&s.canvas);
    Rml::SetFontEngineInterface(&s.fonts);
    Rml::SetFileInterface(&s.files);
    if (!Rml::Initialise())
        return false;
    for (const std::string &l : lines_of(s.theme + "/fonts.txt")) {
        std::vector<std::string> w = words(l);
        if (w.size() < 4 || w[0][0] == '#')
            continue;
        std::string file = rest(l, 3);
        std::string path = file[0] == '/' ? file : s.theme + "/" + file;
        std::vector<uint8_t> d;
        if (!read_file(path, d)) {
            rl_log(RL_LOG_WARN, "menu", "rmlui: no font %s", path.c_str());
            continue;
        }
        s.fonts.LoadFontFace(Rml::Span<const Rml::byte>(d.data(), d.size()), 0, w[0],
                             w[2] == "italic" ? Rml::Style::FontStyle::Italic : Rml::Style::FontStyle::Normal,
                             (Rml::Style::FontWeight)std::atoi(w[1].c_str()), false);
    }
    s.context = Rml::CreateContext("menu", Rml::Vector2i((int)m->w, (int)m->h));
    if (!s.context)
        return false;
    std::string rml = "<rml><head><link type=\"text/rcss\" href=\"theme.rcss\"/></head><body></body></rml>";
    s.doc = s.context->LoadDocumentFromMemory(rml, s.theme + "/menu.rml");
    if (!s.doc)
        return false;
    s.doc->Show();
    s.failed = false;
    s.ready = true;
    if (!s.compact_hints.empty() && !rl_settings_def(compact_key_def()->key))
        rl_settings_declare(compact_key_def(), 1);
    rl_log(RL_LOG_INFO, "menu", "settings screen: RmlUi with the theme in %s", s.theme.c_str());
    return true;
}

const char *kind_class(int kind)
{
    switch (kind) {
    case K_BOOL: return "bool";
    case K_ENUM:
    case K_STRCHOICE: return "choice";
    case K_SLIDER: return "slider";
    case K_EXTRA:
    case K_BUTTON: return "action";
    case K_SUBPAGE:
    case K_PAGE: return "page";
    case K_BIND: return "bind";
    case K_RADIO: return "radio";
    case K_NOTE: return "note";
    case K_BANNER: return "banner";
    default: return "plain";
    }
}

const rl_setting_def *p_spins(const rl_menu_model *m, const rl_menu_row *r);

/** @brief Whether the theme draws row r as a page link (`opener`). */
bool opener_of(const rl_menu_row &r)
{
    for (const std::string &k : S().openers)
        if (r.d && k == r.d->key)
            return true;
    return false;
}

const Button *button_of(const rl_menu_row &r)
{
    for (const Button &b : S().buttons)
        if (r.d && b.key == r.d->key)
            return &b;
    return nullptr;
}

std::string key_markup(const std::string &k)
{
    static const char *const arrows[] = { "Up", "Down", "Left", "Right" };
    for (const char *a : arrows)
        if (k == a)
            return std::string("<span class=\"key arrow-key ") + a + "\"><div class=\"tri\"></div></span>";
    return "<span class=\"key\">" + esc(k.c_str()) + "</span>";
}

/** @brief The model's index of settings page p, -1 for none. */
int page_index(const std::string &p)
{
    const char *names[PAGES_MAX];
    int np = rl_menu_pages(names, PAGES_MAX);
    for (int i = 0; i < np; i++)
        if (p == names[i] || p == rl_menu_page_title(names[i]))
            return i;
    return -1;
}

/**
 * @brief Whether a theme pattern takes setting key at value v: `<key>` that setting, `<prefix_>` the settings it
 * starts, `<prefix>=<value>` those at that value.
 */
bool matches(const std::string &pattern, const char *key, const char *v)
{
    size_t eq = pattern.find('=');
    std::string prefix = pattern.substr(0, eq);
    bool starts = eq != std::string::npos || (!prefix.empty() && prefix.back() == '_');
    if (starts ? strncmp(key, prefix.c_str(), prefix.size()) != 0 : prefix != key)
        return false;
    return eq == std::string::npos || pattern.compare(eq + 1, std::string::npos, v ? v : "") == 0;
}

/** @brief The first of list that takes row r (its setting at its value), or NULL. */
const Button *first_match(const std::vector<Button> &list, const rl_menu_row *r)
{
    if (!r || !r->d)
        return nullptr;
    for (const Button &b : list)
        if (matches(b.key, r->d->key, r->value))
            return &b;
    return nullptr;
}

/** @brief Whether a theme `stepper` line shows the number setting key as a stepped value, without its bar. */
bool stepper(const char *key)
{
    for (const std::string &k : S().steppers)
        if (matches(k, key, nullptr))
            return true;
    return false;
}

/** @brief Whether a theme `format` line takes value v of the setting key. */
bool has_format(const char *key, const char *v)
{
    for (const Button &f : S().formats)
        if (matches(f.key, key, v))
            return true;
    return false;
}

/** @brief How the theme's `format` lines show value v of the setting key (v when none matches). */
std::string formatted(const char *key, const char *v)
{
    for (const Button &f : S().formats) {
        if (!matches(f.key, key, v))
            continue;
        char out[256];
        return rl_menu_format(f.label.c_str(), v, out, sizeof out);
    }
    return v;
}

/** @brief The selection outline's element at the end of a value cell. */
constexpr const char *RING = "<div class=\"ring\"></div>";

/**
 * @brief A row's markup: its .row element with its title and value cell; a number row is also .positive or
 * .negative by its value.
 */
std::string row_markup(const rl_menu_model *m, const rl_menu_row &r, int i, bool focus)
{
    std::string o;
    const Button *b = button_of(r);
    std::string keyclass;
    if (r.d)
        for (const char *k = r.d->key; *k; k++)
            keyclass += *k == '.' ? '-' : *k;
    const char *sign = r.kind != K_SLIDER || !r.value[0] ? ""
                       : std::atof(r.value) > 0       ? " positive"
                       : std::atof(r.value) < 0       ? " negative"
                                                      : "";
    bool opener = opener_of(r);
    o += std::string("<div class=\"row ") + (opener ? "page" : b ? "action" : kind_class(r.kind)) + (focus ? " focus" : "") +
         (r.on ? " on" : "") + sign + (keyclass.empty() ? "" : " key-" + keyclass) + "\" id=\"row-" +
         std::to_string(i) + "\">";
    o += "<span class=\"title\">" + esc(r.title) + "</span>";
    const rl_setting_def *sp = r.d && r.d->type == RL_SETTING_ACTION ? p_spins(m, &r) : nullptr;
    if (opener) {
        o += std::string("<div class=\"spin opener\"><div class=\"arrow right\"></div>") + RING + "</div>";
    } else if (b) {
        o += "<div class=\"button\">" + esc(b->label.c_str()) + RING + "</div>";
    } else if (sp) {
        char v[128];
        rl_setting_text(sp->key, RL_SOURCE_ENV, v, sizeof v);
        o += "<div class=\"spin\"><div class=\"arrow left\"></div><span class=\"value\">" + esc(v) +
             "</span><div class=\"arrow right\"></div><div class=\"ring\"></div></div>";
    } else {
        switch (r.kind) {
        case K_BOOL:
            o += std::string("<div class=\"switch\"><span class=\"opt off") + (r.on ? "" : " selected") +
                 "\">Off</span><span class=\"opt on" + (r.on ? " selected" : "") + "\">On</span>" + RING + "</div>";
            break;
        case K_ENUM:
        case K_STRCHOICE: {
            char v[256] = "";
            if (r.d)
                rl_setting_text(r.d->key, RL_SOURCE_ENV, v, sizeof v);
            std::string shown = r.d && has_format(r.d->key, v) ? formatted(r.d->key, v) : std::string(r.sub);
            o += "<div class=\"spin\"><div class=\"arrow left\"></div><span class=\"value\">" + esc(shown.c_str()) +
                 "</span><div class=\"arrow right\"></div><div class=\"ring\"></div></div>";
            break;
        }
        case K_SLIDER: {
            if (r.d && stepper(r.d->key)) {
                o += "<div class=\"spin\"><div class=\"arrow left\"></div><span class=\"value\">" +
                     esc(formatted(r.d->key, r.value).c_str()) +
                     "</span><div class=\"arrow right\"></div><div class=\"ring\"></div></div>";
                break;
            }
            float at = r.frac < 0 ? 0 : r.frac > 1 ? 100 : r.frac * 100;
            std::string pct = Rml::ToString(at) + "%";
            o += "<div class=\"spin\"><div class=\"arrow left\"></div><span class=\"value\">" +
                 esc(r.d ? formatted(r.d->key, r.value).c_str() : r.value) + "</span><div class=\"track\"><div class=\"fill\" style=\"width: " +
                 pct + ";\"></div><div class=\"knob\" style=\"left: " + pct +
                 ";\"></div></div><div class=\"arrow right\"></div><div class=\"ring\"></div></div>";
            break;
        }
        case K_EXTRA:
        case K_BUTTON:
            o += "<div class=\"button\">" + esc(r.kind == K_BUTTON ? r.title : r.sub) + RING + "</div>";
            break;
        default:
            if (r.d && has_format(r.d->key, r.value))
                o += "<span class=\"value\">" + esc(formatted(r.d->key, r.value).c_str()) + "</span>";
            else if (r.value[0])
                o += "<span class=\"value\">" + esc(r.value) + "</span>";
            else if (r.sub[0])
                o += "<span class=\"value\">" + esc(r.sub) + "</span>";
            break;
        }
    }
    o += "</div>";
    return o;
}

/** @brief Whether the focused row r changes with Left and Right (a hint's "value") rather than with Enter. */
int p_enter_does(const rl_menu_model *m, const rl_menu_row *r);

bool changes_in_place(const rl_menu_model *m, const rl_menu_row *r)
{
    if (!r || button_of(*r))
        return false;
    if (r->d && r->d->type == RL_SETTING_ACTION)
        return p_spins(m, r) != nullptr;
    return r->kind == K_BOOL || r->kind == K_ENUM || r->kind == K_STRCHOICE || r->kind == K_SLIDER;
}

/** @brief The hints that show for focused row r, as markup. */
std::string hints_markup(const rl_menu_model *m, const std::vector<Hint> &hints, const rl_menu_row *r)
{
    std::string o;
    bool value = changes_in_place(m, r);
    const char *enter = nullptr;
    if (const Button *e = first_match(S().enter_labels, r))
        enter = e->label.c_str();
    if (m->editing && !S().editing_label.empty())
        enter = S().editing_label.c_str();
    bool cards = m->grid_cols > 0 && *m->sub, available = r && p_enter_does(m, r) != RL_MENU_ENTER_NONE;
    for (const Hint &h : hints) {
        bool shows = h.when.empty();
        for (size_t at = 0; !shows && at <= h.when.size();) {
            size_t bar = h.when.find('|', at);
            std::string any = h.when.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
            bool all = true;
            for (size_t k = 0; all && k <= any.size();) {
                size_t amp = any.find('&', k);
                std::string c = any.substr(k, amp == std::string::npos ? std::string::npos : amp - k);
                bool no = !c.empty() && c[0] == '!';
                if (no)
                    c.erase(0, 1);
                bool holds = (c == "value" && value) || (c == "value-only" && value && !enter) ||
                             (c == "action" && r && !value) || (c == "enter" && enter) || (c == "sub" && *m->sub) ||
                             (c == "top" && !*m->sub) || (c == "cards" && cards) || (c == "editing" && m->editing) ||
                             (c == "available" && available);
                all = holds != no;
                k = amp == std::string::npos ? any.size() + 1 : amp + 1;
            }
            shows = all;
            at = bar == std::string::npos ? h.when.size() + 1 : bar + 1;
        }
        if (!shows)
            continue;
        std::string label = h.label;
        size_t t = label.find("{title}");
        if (t != std::string::npos)
            label.replace(t, 7, r ? r->title : "");
        t = label.find("{enter}");
        if (t != std::string::npos)
            label.replace(t, 7, enter ? enter : "Open");
        o += "<span class=\"hint\">" + esc(label.c_str()) + "</span>";
        for (const std::string &k : h.keys)
            o += key_markup(k);
    }
    return o;
}

/** @brief The compact bar's markup: the page's title, the focused row, and the compact hints. */
std::string compact_markup(const rl_menu_model *m, const rl_menu_row *rows, int n, const char *title)
{
    State &s = S();
    const rl_menu_row *r = m->focus >= 0 && m->focus < n ? &rows[m->focus] : nullptr;
    std::string page = title;
    const char *names[PAGES_MAX];
    int np = rl_menu_pages(names, PAGES_MAX);
    if (m->page >= 0 && m->page < np)
        page = rl_menu_page_title(names[m->page]);
    std::string o = "<div id=\"frame\"><div id=\"compact\"><div id=\"compact-head\"><span class=\"compact-title\">" +
                    esc(page.c_str()) + "</span><span class=\"compact-tabs\">" + esc(s.compact_tabs.c_str()) +
                    "</span></div>";
    if (r)
        o += row_markup(m, *r, m->focus, true);
    o += "<div id=\"compact-hints\">" + hints_markup(m, s.compact_hints, r) + "</div></div></div>";
    return o;
}

/** @brief The help of row r (none: the view's title alone): its .help-title and .help-body. */
std::string help_markup(const rl_menu_row *r, const char *title)
{
    if (!r)
        return "<div class=\"help-title\">" + esc(title) + "</div>";
    const char *body = r->d && r->d->description ? r->d->description : r->sub2;
    if (const Button *h = first_match(S().help_when, r))
        body = h->label.c_str();
    return "<div class=\"help-title\">" + esc(r->title) + "</div><div class=\"help-body\">" + esc(body) + "</div>";
}

/** @brief The theme's cards of page title, or NULL. */
const Cards *cards_of(const char *title)
{
    for (const Cards &c : S().cards)
        if (title && c.page == title)
            return &c;
    return nullptr;
}

/** @brief Whether any row of the view has a value now (none matches `unavailable`). */
bool any_available(const rl_menu_row *rows, int n)
{
    if (S().unavailable.empty())
        return true;
    for (int i = 0; i < n; i++)
        if (rows[i].kind != K_LABEL && rows[i].d && !first_match(S().unavailable, &rows[i]))
            return true;
    return false;
}

std::string px(float v) { return Rml::ToString(v) + "px"; }

/**
 * @brief A page of cards in #column (after #filters): #cards-note when no value is available, #cards holding the
 * focused card's page of them (each .row.card at its place, .owned above 0, .unavailable, .focus, .editing; its
 * .card-bar, .title, .amount with .tri arrows in an edit step, .ring and .glow), and #cards-strip under them
 * (#cards-line, the .page-arrow and #cards-page when there are pages, #cards-range, Enter's #cards-enter with its
 * .frame, and in an edit step #cards-amount in it). Without g (the layout's first pass) #cards is empty and
 * #card-names holds every title of the page for the longest.
 */
std::string cards_markup(const rl_menu_model *m, const rl_menu_row *rows, int n, const char *page, const Grid *g,
                         bool loaded)
{
    State &s = S();
    std::string o;
    if (!loaded && !s.cards_note.empty())
        o += "<div id=\"cards-note\"><div class=\"diamond\"></div>" + esc(s.cards_note.c_str()) + "</div>";
    o += std::string("<div id=\"cards\"") + (loaded ? "" : " class=\"bare\"") + ">";
    std::vector<int> items;
    for (int i = 0; i < n; i++)
        if (rows[i].kind != K_LABEL)
            items.push_back(i);
    int at = 0;
    for (size_t k = 0; k < items.size(); k++)
        if (items[k] == m->focus)
            at = (int)k;
    const rl_menu_row *focused = nullptr;
    int first = 0, pages = 1, count = (int)items.size();
    if (!g) {
        o += "</div><div id=\"card-names\">";
        for (size_t i = 0, c = rl_settings_count(); i < c; i++) {
            const rl_setting_def *d = rl_settings_def_at(i);
            if (d && d->page && !strcmp(d->page, page) && d->label)
                o += "<span class=\"card-name\">" + esc(d->label) + "</span>";
        }
        o += "</div>";
    } else {
        int per = std::max(1, g->per);
        pages = std::max(1, (count + per - 1) / per);
        first = std::min(at / per, pages - 1) * per;
        for (int k = first; k < std::min(count, first + per); k++) {
            const rl_menu_row &r = rows[items[(size_t)k]];
            int cell = k - first;
            bool focus = items[(size_t)k] == m->focus && !m->dialog, off = r.d && first_match(s.unavailable, &r),
                 editing = focus && m->editing;
            if (focus)
                focused = &r;
            std::string value = loaded || !off ? (r.d ? formatted(r.d->key, r.value) : r.value) : "";
            o += std::string("<div class=\"row card") + (std::atof(r.value) > 0 ? " owned" : "") +
                 (off ? " unavailable" : "") + (focus ? " focus" : "") + (editing ? " editing" : "") +
                 "\" id=\"row-" + std::to_string(items[(size_t)k]) + "\" style=\"left: " +
                 px((float)(cell % g->cols) * g->across) + "; top: " + px((float)(cell / g->cols) * g->down) +
                 "; width: " + px(g->across - g->gap) + "; height: " + px(g->down - g->gap) + ";\">";
            o += "<div class=\"card-bar\"></div><span class=\"title\">" + esc(r.title) + "</span>";
            o += "<div class=\"amount\">" + std::string(editing ? "<div class=\"tri left\"></div>" : "") +
                 "<span class=\"amount-text\">" + esc(value.c_str()) + "</span>" +
                 (editing ? "<div class=\"tri right\"></div>" : "") + "</div>" + RING + "<div class=\"glow\"></div></div>";
        }
        o += "</div>";
    }
    o += "<div id=\"cards-strip\"><div id=\"cards-line\"></div>";
    if (pages > 1) {
        int page_at = first / std::max(1, g ? g->per : 1);
        o += std::string("<div class=\"page-arrow prev") + (page_at > 0 ? "" : " off") +
             "\"><div class=\"tri\"></div></div><span id=\"cards-page\">Page " + std::to_string(page_at + 1) +
             " of " + std::to_string(pages) + "</span><div class=\"page-arrow next" +
             (page_at + 1 < pages ? "" : " off") + "\"><div class=\"tri\"></div></div>";
    }
    int last = g ? std::min(count, first + std::max(1, g->per)) : count;
    o += "<span id=\"cards-range\">" + std::to_string(count ? first + 1 : 0) + "\u2013" + std::to_string(last) +
         " of " + std::to_string(count) + "</span>";
    if (focused && p_enter_does(m, focused) != RL_MENU_ENTER_NONE) {
        const char *label = "Open";
        if (const Button *e = first_match(s.enter_labels, focused))
            label = e->label.c_str();
        if (m->editing && !s.editing_label.empty())
            label = s.editing_label.c_str();
        o += "<div id=\"cards-enter\"><div class=\"frame\"></div><span class=\"cards-width\">" +
             esc(s.cards_width.c_str()) + "</span><span class=\"cards-label\">" + esc(label) + "</span>";
        if (m->editing)
            o += "<div id=\"cards-amount\"><div class=\"arrow left\"></div><span class=\"value\">" +
                 esc(focused->value) + "</span><div class=\"arrow right\"></div>" + RING + "</div>";
        o += "</div>";
    }
    o += "</div>";
    return o;
}

/**
 * @brief With the theme's help_fit: #helpbox as tall as the tallest help of any setting on a page (each laid out
 * hidden in #help-measure), at most #helpwrap's height, and centred in it, so the box keeps its size everywhere.
 */
void fit_help()
{
    State &s = S();
    Rml::Element *wrap = s.doc->GetElementById("helpwrap"), *box = s.doc->GetElementById("helpbox"),
                 *measure = s.doc->GetElementById("help-measure");
    if (!wrap || !box || !measure)
        return;
    float tall = 0;
    for (int i = 0; i < measure->GetNumChildren(); i++)
        tall = std::max(tall, measure->GetChild(i)->GetBox().GetSize(Rml::BoxArea::Border).y);
    float room = wrap->GetClientHeight();
    tall = std::min(tall, room);
    box->SetProperty("top", Rml::ToString(std::floor((room - tall) * 0.5f)) + "px");
    box->SetProperty("height", Rml::ToString(tall) + "px");
}

/**
 * @brief The view as markup: in #frame (a theme sizes and centres it), the page tabs (#top, each .tab with its
 * .tab-line; on a page a row opened, #top.titled with its #banner-title and #banner-count instead), #main holding
 * the rows' column (#colwrap > #column with #scroll and #rows, each section's heading and rows in a
 * .group.group-<title>; each value cell ends with a .ring for a selection outline drawn over it) and the focused
 * row's #help in #helpwrap > #helpbox (with #help-measure beside it for help_fit), and the hints (#hints, its
 * #hints-fade first); #top starts with a #top-line.
 */
std::string markup(const rl_menu_model *m, const rl_menu_row *rows, int n, const char *title, const Grid *grid)
{
    State &s = S();
    const Cards *cards = *m->sub ? cards_of(m->sub) : nullptr;
    std::string o;
    o += "<div id=\"frame\"><div id=\"top\"" + std::string(*m->sub ? " class=\"titled\"" : "") + ">";
    o += "<div id=\"top-line\"></div>";
    if (*m->sub) {
        int items = 0;
        for (int i = 0; i < n; i++)
            items += rows[i].kind != K_LABEL;
        o += "<div id=\"banner-title\">" + esc(title) + "</div><div id=\"banner-count\">" + std::to_string(items) +
             " items</div></div>";
    } else {
        if (!s.logo_name.empty())
            o += "<div id=\"logo\"><img id=\"logo-img\" src=\"" + esc(s.logo_file.c_str()) +
                 "\"/><span id=\"logo-name\">" + esc(s.logo_name.c_str()) + "</span></div>";
        if (m->keyboard && !s.tab_keys.empty())
            o += "<div class=\"key tabkey\">" + esc(s.tab_keys[0].c_str()) + "</div>";
        std::vector<Tab> tabs = s.tabs;
        if (tabs.empty()) {
            const char *names[PAGES_MAX];
            int np = rl_menu_pages(names, PAGES_MAX);
            for (int i = 0; i < np; i++)
                tabs.push_back({ rl_menu_page_title(names[i]), names[i] });
        }
        for (size_t i = 0; i < tabs.size(); i++) {
            int at = page_index(tabs[i].page);
            o += "<div class=\"tab";
            if (at >= 0 && at == m->page)
                o += " current";
            o += "\" id=\"tab-" + std::to_string(i) + "\" page=\"" + std::to_string(at) + "\">" +
                 esc(tabs[i].title.c_str()) + "<div class=\"tab-line\"></div></div>";
        }
        if (m->keyboard && s.tab_keys.size() > 1)
            o += "<div class=\"key tabkey\">" + esc(s.tab_keys[1].c_str()) + "</div>";
        o += "<div id=\"version\">" + esc(s.version.c_str()) + "</div></div>";
    }
    std::string slug;
    for (const char *c = title; c && *c; c++)
        slug += std::isalnum((unsigned char)*c) ? (char)std::tolower((unsigned char)*c) : '-';
    o += "<div id=\"main\" class=\"page-" + slug + "\"><div id=\"colwrap\"><div id=\"column\">";
    if (m->nfilters) {
        o += "<div id=\"filters\">";
        for (int f = 0; f <= m->nfilters; f++)
            o += std::string("<div class=\"filter") + (f == m->filter ? " current" : "") + "\" id=\"filter-" +
                 std::to_string(f) + "\">" + esc(f ? m->filters[f - 1] : "All") + "</div>";
        o += "</div>";
        if (s.filters_fit[0] > 0) {
            o += "<div id=\"filters-measure\">";
            for (int f = 0; f <= m->nfilters; f++)
                o += std::string("<span class=\"filter\">") + esc(f ? m->filters[f - 1] : "All") + "</span>";
            o += "</div>";
        }
    }
    const rl_menu_row *focused = nullptr;
    if (cards) {
        if (m->focus >= 0 && m->focus < n && !m->dialog)
            focused = &rows[m->focus];
        o += cards_markup(m, rows, n, m->sub, grid, any_available(rows, n));
    } else {
        o += "<div id=\"scroll\"><div id=\"thumb\"></div></div><div id=\"rows\">";
    }
    bool in_section = false;
    for (int i = 0; i < n && !cards; i++) {
        const rl_menu_row &r = rows[i];
        bool focus = !m->sidebar && !m->dialog && i == m->focus;
        if (focus)
            focused = &r;
        if (r.kind == K_LABEL) {
            std::string group;
            for (const char *c = r.title; *c; c++)
                group += std::isalnum((unsigned char)*c) ? (char)std::tolower((unsigned char)*c) : '-';
            /* "after": a heading that follows another section's rows */
            o += std::string(in_section ? "</div>" : "") + "<div class=\"group group-" + group +
                 "\"><div class=\"section" + (in_section ? " after" : "") + "\"><span class=\"section-title\">" +
                 esc(r.title) + "</span><div class=\"section-rule\"></div></div>";
            in_section = true;
            continue;
        }
        o += row_markup(m, r, i, focus);
    }
    o += std::string(in_section ? "</div>" : "") + (cards ? "" : "</div>") +
         "</div></div><div id=\"helpwrap\"><div id=\"helpbox\">";
    for (int k = 1; k <= s.help_shadow; k++)
        o += "<div class=\"help-shadow s" + std::to_string(k) + "\"></div>";
    o += "<div id=\"help\">" + help_markup(focused, title) + "</div></div>";
    if (s.help_fit && !*m->sub) {
        o += "<div id=\"help-measure\">";
        for (size_t i = 0, c = rl_settings_count(); i < c; i++) {
            const rl_setting_def *d = rl_settings_def_at(i);
            if (d && d->page && d->audience != RL_AUDIENCE_DEBUG && d->description && *d->description)
                o += "<div class=\"help-m\"><div class=\"help-title\">" + esc(d->label) +
                     "</div><div class=\"help-body\">" + esc(d->description) + "</div></div>";
        }
        for (const State::FitText &f : s.fit_texts) {
            std::string words = esc(f.words.c_str());
            for (size_t at; (at = words.find("\\n")) != std::string::npos;)
                words.replace(at, 2, "<br/>");
            o += "<div class=\"help-m\"><div class=\"help-title\">" + esc(f.title.c_str()) +
                 "</div><div class=\"help-body\">" + words + "</div><div style=\"height: " + Rml::ToString(f.extra) +
                 "dp;\"></div></div>";
        }
        o += "</div>";
    }
    o += "</div></div><div id=\"hints\"><div id=\"hints-fade\"></div>";
    std::vector<Hint> hints = s.hints;
    if (hints.empty())
        hints = { { "Choose", { "Up", "Down" }, "" }, { "Pages", { "Tab" }, "" }, { "Back", { "Esc" }, "" } };
    o += hints_markup(m, hints, focused);
    o += "</div></div>";
    return o;
}

void collect_hits(rl_menu_model *m, int n)
{
    State &s = S();
    s.hits.clear();
    auto add = [&](Rml::Element *e, int kind, int index) {
        if (!e)
            return;
        Rml::Vector2f p = e->GetAbsoluteOffset(Rml::BoxArea::Border);
        Rml::Vector2f z = e->GetBox().GetSize(Rml::BoxArea::Border);
        s.hits.push_back({ p.x, p.y, p.x + z.x, p.y + z.y, kind, index });
    };
    for (int i = 0;; i++) {
        Rml::Element *t = s.doc->GetElementById("tab-" + std::to_string(i));
        if (!t)
            break;
        int at = std::atoi(t->GetAttribute<Rml::String>("page", "-1").c_str());
        if (at >= 0)
            add(t, H_PAGE, at);
    }
    /* rows only where the list shows them */
    Rml::Element *list = s.doc->GetElementById("rows");
    float top = list ? list->GetAbsoluteOffset(Rml::BoxArea::Padding).y : 0;
    float bottom = list ? top + list->GetClientHeight() : 1e9f;
    for (int i = 0; i < n; i++) {
        Rml::Element *e = s.doc->GetElementById("row-" + std::to_string(i));
        if (!e)
            continue;
        size_t before = s.hits.size();
        add(e, H_ROW, i);
        if (s.hits.size() > before) {
            Hit &h = s.hits.back();
            h.y0 = std::max(h.y0, top);
            h.y1 = std::min(h.y1, bottom);
            if (h.y1 <= h.y0)
                s.hits.pop_back();
        }
    }
    (void)m;
}

/**
 * @brief After a first pass of a page of cards: its Grid from #cards' room and the longest title in #card-names (the
 * theme's Cards lengths in dp at this window's dp of dp pixels).
 */
Grid layout_cards(const Cards &c, bool loaded, float dp)
{
    State &s = S();
    Grid g;
    Rml::Element *box = s.doc->GetElementById("cards"), *names = s.doc->GetElementById("card-names");
    if (!box)
        return g;
    float w = box->GetClientWidth(), h = box->GetClientHeight(), name_w = 0;
    for (int i = 0; names && i < names->GetNumChildren(); i++)
        name_w = std::max(name_w, names->GetChild(i)->GetBox().GetSize(Rml::BoxArea::Content).x);
    g.gap = c.gap * dp;
    float need = std::max(name_w + c.pad * dp + g.gap, c.min * dp);
    g.cols = std::clamp((int)((w + g.gap) / std::max(1.0f, need)), 1, std::max(1, c.cols));
    g.down = (loaded ? c.pitch : c.pitch_bare) * dp;
    g.per = g.cols * std::max(1, (int)((h + g.gap) / std::max(1.0f, g.down)));
    g.across = (w + g.gap) / (float)g.cols;
    return g;
}

/**
 * @brief With the theme's filters_fit: the section tabs (#filters) on one line, from their words' widths in
 * #filters-measure: their padding and gap made small when they do not fit, then their text, to the least size.
 */
void fit_filters(float dp)
{
    State &s = S();
    Rml::Element *bar = s.doc->GetElementById("filters"), *measure = s.doc->GetElementById("filters-measure");
    if (!bar || !measure || s.filters_fit[0] <= 0 || !measure->GetNumChildren())
        return;
    std::vector<float> text;
    float words = 0;
    for (int i = 0; i < measure->GetNumChildren(); i++) {
        text.push_back(measure->GetChild(i)->GetBox().GetSize(Rml::BoxArea::Content).x);
        words += text.back();
    }
    float room = bar->GetClientWidth(), pad = s.filters_fit[0] * dp, gap = s.filters_fit[1] * dp;
    auto total = [&] { return words + (float)text.size() * pad + (float)(text.size() - 1) * gap; };
    if (total() > room) {
        pad = s.filters_fit[2] * dp;
        gap = s.filters_fit[3] * dp;
    }
    float font = measure->GetChild(0)->GetComputedValues().font_size(), size = font;
    if (total() > room && words > 0)
        size = std::max(s.filters_min_px * dp * FONT_STEPS, font * (room - (total() - words)) / words);
    for (int i = 0; i < bar->GetNumChildren(); i++) {
        /* the padding is the room beside the words to the tab's outer edge: its border is inside it */
        Rml::Element *e = bar->GetChild(i);
        const Rml::Box &box = e->GetBox();
        float l = box.GetEdge(Rml::BoxArea::Border, Rml::BoxEdge::Left),
              r = box.GetEdge(Rml::BoxArea::Border, Rml::BoxEdge::Right);
        e->SetProperty("padding-left", px(std::max(0.0f, pad * 0.5f - l)));
        e->SetProperty("padding-right", px(std::max(0.0f, pad * 0.5f - r)));
        e->SetProperty("margin-right", px(i + 1 < bar->GetNumChildren() ? gap : 0));
        if (size < font)
            e->SetProperty("font-size", px(size));
    }
}

/**
 * @brief The theme's logo (#logo: #logo-img and #logo-name) at the largest size from its CSS font size down by its
 * step that fits left of the first tab (its inset kept), hidden when the least does not; the picture 1.25 of the size
 * tall, both centred on #logo's middle.
 */
void fit_logo(float dp)
{
    State &s = S();
    Rml::Element *logo = s.doc->GetElementById("logo"), *img = s.doc->GetElementById("logo-img"),
                 *name = s.doc->GetElementById("logo-name"), *tab = s.doc->GetElementById("tab-0");
    if (!logo || !img || !name || !tab)
        return;
    if (logo->GetLocalProperty("display") || name->GetLocalProperty("font-size")) {
        logo->RemoveProperty("display");
        name->RemoveProperty("font-size");
        s.context->Update();
    }
    Rml::Vector2f natural;
    float ratio = 1;
    float aspect = img->GetIntrinsicDimensions(natural, ratio) && natural.y > 0 ? natural.x / natural.y : 1;
    float room = tab->GetAbsoluteOffset(Rml::BoxArea::Border).x - logo->GetAbsoluteOffset(Rml::BoxArea::Border).x -
                 s.logo_inset * dp;
    float font = name->GetComputedValues().font_size(), size = font / FONT_STEPS;
    float words = name->GetBox().GetSize(Rml::BoxArea::Content).x, gap = s.logo_gap * dp;
    auto width = [&](float p) { return p * 1.25f * aspect + gap + words * p / size; };
    float p = size;
    while (p >= s.logo_least * dp && width(p) > room)
        p -= std::max(0.01f, s.logo_step * dp);
    if (p < s.logo_least * dp) {
        logo->SetProperty("display", "none");
        return;
    }
    float tall = p * 1.25f, middle = logo->GetClientHeight() * 0.5f;
    img->SetProperty("width", px(tall * aspect));
    img->SetProperty("height", px(tall));
    img->SetProperty("top", px(middle - tall * 0.5f));
    name->SetProperty("left", px(tall * aspect + gap));
    if (p < size)
        name->SetProperty("font-size", px(p * FONT_STEPS));
}

/** @brief Places the theme's scroll thumb (#thumb in #scroll, its track) from the list's scroll. */
void place_thumb()
{
    State &s = S();
    Rml::Element *list = s.doc->GetElementById("rows"), *thumb = s.doc->GetElementById("thumb");
    if (!list || !thumb)
        return;
    float view = list->GetClientHeight(), all = list->GetScrollHeight(), at = list->GetScrollTop();
    if (all <= view + 0.5f) {
        thumb->SetProperty("height", "0px");
        return;
    }
    Rml::Element *track = thumb->GetParentNode();
    float span = track ? track->GetClientHeight() : view;
    thumb->SetProperty("top", Rml::ToString(at / all * span) + "px");
    thumb->SetProperty("height", Rml::ToString(view / all * span) + "px");
}

/** @brief With RELIFT_MENU_RMLUI_BOXES=1: logs each element's border box (a theme author's check). */
void log_boxes(Rml::Element *e, int depth)
{
    if (depth > 12)
        return;
    Rml::Vector2f p = e->GetAbsoluteOffset(Rml::BoxArea::Border);
    Rml::Vector2f z = e->GetBox().GetSize(Rml::BoxArea::Border);
    rl_log(RL_LOG_INFO, "menu", "rmlui box %*s%s#%s.%s %.0f,%.0f %.0fx%.0f", depth * 2, "", e->GetTagName().c_str(),
           e->GetId().c_str(), e->GetClassNames().c_str(), p.x, p.y, z.x, z.y);
    for (int i = 0; i < e->GetNumChildren(); i++)
        log_boxes(e->GetChild(i), depth + 1);
}

bool p_portrait(const rl_menu_model *m) { return rl_menu_default_presenter.portrait(m); }

void p_draw_pause(rl_menu_model *m)
{
    S().drew_default = true;
    rl_menu_default_presenter.draw_pause(m);
}

void p_draw_settings(rl_menu_model *m, rl_menu_row *rows, int n, const char *title, bool two_ok)
{
    State &s = S();
    if (!start(m)) {
        s.drew_default = true;
        rl_menu_default_presenter.draw_settings(m, rows, n, title, two_ok);
        return;
    }
    s.drew_default = false;
    s.canvas.cv = &m->cv;
    Rml::Vector2i dims((int)m->w, (int)m->h);
    if (s.context->GetDimensions() != dims)
        s.context->SetDimensions(dims);
    s.context->SetDensityIndependentPixelRatio((float)m->h / 1080.0f);
    bool compact = m->compact && !s.compact_hints.empty();
    const Cards *cards = !compact && *m->sub ? cards_of(m->sub) : nullptr;
    float dp = (float)m->h / 1080.0f;
    m->grid_cols = m->grid_per_page = 0;
    Grid grid;
    if (cards) {
        /* a first pass lays out the room for the cards and measures their titles */
        std::string first = markup(m, rows, n, title, nullptr);
        s.body = first;
        s.doc->SetInnerRML(first);
        s.context->Update();
        grid = layout_cards(*cards, any_available(rows, n), dp);
        m->grid_cols = grid.cols;
        m->grid_per_page = grid.per;
    }
    std::string body = compact ? compact_markup(m, rows, n, title) : markup(m, rows, n, title, cards ? &grid : nullptr);
    if (body != s.body) {
        s.body = body;
        s.doc->SetInnerRML(body);
    }
    s.context->Update();
    fit_filters(dp);
    fit_logo(dp);
    s.doc->SetClass("compact", compact);
    s.doc->SetClass("dark", m->dark);
    s.doc->SetClass("light", !m->dark);
    s.context->Update();
    if (m->focus >= 0)
        if (Rml::Element *e = s.doc->GetElementById("row-" + std::to_string(m->focus)))
            e->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
    s.context->Update();
    place_thumb();
    fit_help();
    s.context->Update();
    std::memset(m->cv.px, 0, (size_t)m->cv.w * m->cv.h * 4);
    s.context->Render();
    collect_hits(m, n);
    if (const char *e = std::getenv("RELIFT_MENU_RMLUI_BOXES"); e && *e == '1')
        log_boxes(s.doc, 0);
}

int p_enter_does(const rl_menu_model *m, const rl_menu_row *r)
{
    (void)m;
    State &s = S();
    if (s.drew_default || !r || !r->d)
        return RL_MENU_ENTER_DEFAULT;
    if (first_match(s.unavailable, r))
        return RL_MENU_ENTER_NONE;
    if (first_match(s.enter_edit, r))
        return RL_MENU_ENTER_EDIT;
    if (first_match(s.enter_toggle, r))
        return RL_MENU_ENTER_TOGGLE;
    return RL_MENU_ENTER_DEFAULT;
}

int p_hit(const rl_menu_model *m, float x, float y, int *index)
{
    State &s = S();
    if (s.drew_default)
        return rl_menu_default_presenter.hit(m, x, y, index);
    for (auto it = s.hits.rbegin(); it != s.hits.rend(); ++it)
        if (x >= it->x0 && x < it->x1 && y >= it->y0 && y < it->y1) {
            *index = it->index;
            return it->kind;
        }
    return -1;
}

float p_slider_at(const rl_menu_model *m, const rl_menu_row *r, float x)
{
    (void)m;
    (void)r;
    (void)x;
    return 0;
}

int p_pause_hint_lines(const rl_menu_model *m) { return rl_menu_default_presenter.pause_hint_lines(m); }

void p_reset(void)
{
    S().hits.clear();
    rl_menu_default_presenter.reset();
}

const rl_setting_def *p_spins(const rl_menu_model *m, const rl_menu_row *r)
{
    (void)m;
    State &s = S();
    if (s.drew_default || !r->d)
        return nullptr;
    for (const Spin &p : s.spinners)
        if (p.key == r->d->key)
            return rl_settings_def(p.shows.c_str());
    if (s.spins && !button_of(*r) && (r->kind == K_ENUM || r->kind == K_BOOL))
        return r->d;
    return nullptr;
}

/** @brief Whether the theme shows page one section at a time (`filters <page>`). */
bool p_filters(const rl_menu_model *m, const char *page)
{
    (void)m;
    for (const std::string &p : S().filter_pages)
        if (p == page)
            return true;
    return false;
}

/** @brief The page of the theme's tab before or after the current one (round the ends); -1 with no tabs. */
int p_next_page(const rl_menu_model *m, int dir)
{
    State &s = S();
    std::vector<int> pages;
    for (const Tab &t : s.tabs) {
        int at = page_index(t.page);
        if (at >= 0)
            pages.push_back(at);
    }
    if (s.drew_default || pages.empty())
        return -1;
    size_t i = 0;
    while (i < pages.size() && pages[i] != m->page)
        i++;
    if (i == pages.size())
        return pages[0];
    return pages[(i + pages.size() + (dir > 0 ? 1 : pages.size() - 1)) % pages.size()];
}

bool p_live_backdrop() { return S().ready && S().live_backdrop; }

const rl_menu_presenter k_rmlui = {
    "rmlui", p_portrait, p_draw_pause, p_draw_settings, p_hit, p_slider_at, p_pause_hint_lines, p_reset, p_spins,
    p_next_page, p_filters, true, p_enter_does, true, nullptr, p_live_backdrop,
};

const char *const k_compact_keys[] = { "rshift", "rctrl" };
const char *const k_compact_key_labels[] = { "Right Shift", "Right Ctrl" };

/** @brief The setting of the key a host turns the compact bar on and off with (a theme with a compact bar has it). */
const rl_setting_def *compact_key_def()
{
    static rl_setting_def d = [] {
        rl_setting_def k{};
        k.key = "menu.compact_key";
        k.type = RL_SETTING_ENUM;
        k.label = "Compact menu key";
        k.description = "Which key switches the settings screen between the whole screen and the compact bar (the "
                        "focused row alone, over the game) when it is let go alone. A controller's X does the same";
        k.env = "RELIFT_MENU_COMPACT_KEY";
        k.choices = k_compact_keys;
        k.nchoices = 2;
        k.page = "Controls";
        k.order = 120;
        k.hosts = RL_HOST_DESKTOP;
        k.help = "The key for the compact bar";
        k.choice_labels = k_compact_key_labels;
        return k;
    }();
    return &d;
}

/** @brief A program built with this presenter draws its settings screen with it when it ships a theme (menu/). */
struct Install {
    Install() { rl_menu_set_presenter(&k_rmlui); }
} g_install;

} // namespace

/** @brief Draws the settings screen with RmlUi in the theme of folder dir from now on (a tool or test). */
extern "C" void rl_menu_use_rmlui(const char *dir)
{
    S().theme = dir;
    rl_menu_set_presenter(&k_rmlui);
}