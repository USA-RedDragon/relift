/**
 * @file menu_rmlui.cpp
 * @brief A menu presenter (menu_int.h) that draws the model with RmlUi: relift writes the view as plain markup
 * (classes for the kinds of rows, the page tabs, the focused row's help and the hints), and the game's theme (an
 * RCSS file and its fonts) decides how it looks. RmlUi draws through a CPU renderer into the menu's own canvas, so
 * every host shows it as it shows the default presenter. Text uses relift's font reader (ttf.c), so RmlUi needs no
 * font library.
 *
 * Built only when relift's build has RmlUi's source (runtime_link.rs). The theme folder holds theme.rcss and
 * fonts.txt, one font per line: "<family> <weight> <normal|italic> <file>", the file relative to the folder.
 */
extern "C" {
#include "core.h"
#include "menu_int.h"
#include "ttf.h"
}

#include <RmlUi/Core.h>
#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/FontEngineInterface.h>
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/SystemInterface.h>

#include <algorithm>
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
};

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
    Rml::TextureHandle LoadTexture(Rml::Vector2i &dims, const Rml::String &source) override
    {
        rl_log(RL_LOG_WARN, "menu", "rmlui: images are not drawn yet (%s)", source.c_str());
        dims = { 0, 0 };
        return 0;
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

private:
    bool scissor_ = false;
    Rml::Rectanglei clip_;

    static float edge(float ax, float ay, float bx, float by, float px, float py)
    {
        return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    }

    /** @brief Fills a triangle: pixel centres inside it (top-left rule on shared edges), colour and texture
     * interpolated, blended premultiplied over the canvas. */
    void triangle(const Rml::Vertex &a, const Rml::Vertex &b, const Rml::Vertex &c, Rml::Vector2f t,
                  const Texture *tex)
    {
        float ax = a.position.x + t.x, ay = a.position.y + t.y;
        float bx = b.position.x + t.x, by = b.position.y + t.y;
        float cx = c.position.x + t.x, cy = c.position.y + t.y;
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
                    int tx = std::clamp((int)std::floor(u * (float)tex->w), 0, tex->w - 1);
                    int ty = std::clamp((int)std::floor(v * (float)tex->h), 0, tex->h - 1);
                    const uint8_t *s = &tex->px[((size_t)ty * (size_t)tex->w + (size_t)tx) * 4];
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

struct Handle {
    Face *face = nullptr;
    int size = 0;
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
        float asc, desc;
        rl_ttf_metrics(&best->ttf, (float)size, &asc, &desc);
        h->metrics.size = size;
        h->metrics.ascent = asc;
        h->metrics.descent = -desc;
        h->metrics.line_spacing = asc - desc;
        rl_ttf_bitmap b;
        uint32_t xg = rl_ttf_glyph(&best->ttf, 'x');
        h->metrics.x_height = rl_ttf_render(&best->ttf, xg, (float)size, 0, &b) ? (float)b.h : (float)size * 0.5f;
        if (b.px)
            free(b.px);
        h->metrics.underline_position = h->metrics.descent * 0.4f;
        h->metrics.underline_thickness = std::max(1.0f, (float)size / 16.0f);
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
        g.advance = rl_ttf_advance(&h->face->ttf, id, (float)h->size);
        rl_ttf_bitmap b;
        if (rl_ttf_render(&h->face->ttf, id, (float)h->size, 0, &b)) {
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

struct Hit {
    float x0, y0, x1, y1;
    int kind, index;
};

struct State {
    bool ready = false, failed = false;
    std::string theme;
    System system;
    Canvas canvas;
    Fonts fonts;
    Rml::Context *context = nullptr;
    Rml::ElementDocument *doc = nullptr;
    std::string body;
    std::vector<Hit> hits;
    bool drew_default = false;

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

/** @brief Loads the theme's fonts (fonts.txt) and starts RmlUi; false (once, logged) when it cannot. */
bool start(rl_menu_model *m)
{
    State &s = S();
    if (s.ready || s.failed)
        return s.ready;
    s.failed = true;
    Rml::SetSystemInterface(&s.system);
    Rml::SetRenderInterface(&s.canvas);
    Rml::SetFontEngineInterface(&s.fonts);
    if (!Rml::Initialise())
        return false;
    std::string list = s.theme + "/fonts.txt";
    FILE *f = std::fopen(list.c_str(), "r");
    if (f) {
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            char family[128], style[32], file[800];
            int weight;
            if (line[0] == '#' || std::sscanf(line, "%127s %d %31s %799[^\n]", family, &weight, style, file) != 4)
                continue;
            std::string path = file[0] == '/' ? std::string(file) : s.theme + "/" + file;
            s.fonts.load_file(path, family,
                              !std::strcmp(style, "italic") ? Rml::Style::FontStyle::Italic
                                                             : Rml::Style::FontStyle::Normal,
                              (Rml::Style::FontWeight)weight);
        }
        std::fclose(f);
    } else {
        rl_log(RL_LOG_WARN, "menu", "rmlui: no %s", list.c_str());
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

/** @brief The view as markup: the page tabs, the rows, the focused row's help, and the hints. */
std::string markup(const rl_menu_model *m, const rl_menu_row *rows, int n, const char *title)
{
    std::string o;
    o += "<div id=\"top\">";
    if (m->keyboard)
        o += "<div class=\"key tabkey\">Shift+Tab</div>";
    const char *names[PAGES_MAX];
    int np = rl_menu_pages(names, PAGES_MAX);
    for (int i = 0; i < np; i++) {
        o += "<div class=\"tab";
        if (i == m->page)
            o += " current";
        o += "\" id=\"page-" + std::to_string(i) + "\">" + esc(rl_menu_page_title(names[i])) + "</div>";
    }
    if (m->keyboard)
        o += "<div class=\"key tabkey\">Tab</div>";
    o += "<div id=\"version\">relift</div></div>";
    o += "<div id=\"main\"><div id=\"rows\">";
    const rl_menu_row *focused = nullptr;
    for (int i = 0; i < n; i++) {
        const rl_menu_row &r = rows[i];
        bool focus = !m->sidebar && !m->dialog && i == m->focus;
        if (focus)
            focused = &r;
        if (r.kind == K_LABEL) {
            o += "<div class=\"section\"><span class=\"section-title\">" + esc(r.title) +
                 "</span><div class=\"section-rule\"></div></div>";
            continue;
        }
        o += std::string("<div class=\"row ") + kind_class(r.kind) + (focus ? " focus" : "") +
             (r.on ? " on" : "") + "\" id=\"row-" + std::to_string(i) + "\">";
        o += "<span class=\"title\">" + esc(r.title) + "</span>";
        switch (r.kind) {
        case K_BOOL:
            o += std::string("<div class=\"switch\"><span class=\"opt off") + (r.on ? "" : " selected") +
                 "\">Off</span><span class=\"opt on" + (r.on ? " selected" : "") + "\">On</span></div>";
            break;
        case K_ENUM:
        case K_STRCHOICE:
            o += "<div class=\"spin\"><div class=\"arrow left\"></div><span class=\"value\">" + esc(r.sub) +
                 "</span><div class=\"arrow right\"></div></div>";
            break;
        case K_EXTRA:
        case K_BUTTON:
            o += "<div class=\"button\">" + esc(r.kind == K_BUTTON ? r.title : r.sub) + "</div>";
            break;
        default:
            if (r.value[0])
                o += "<span class=\"value\">" + esc(r.value) + "</span>";
            else if (r.sub[0])
                o += "<span class=\"value\">" + esc(r.sub) + "</span>";
            break;
        }
        o += "</div>";
    }
    o += "</div><div id=\"help\">";
    if (focused) {
        o += "<div class=\"help-title\">" + esc(focused->title) + "</div>";
        const char *body = focused->d && focused->d->description ? focused->d->description : focused->sub2;
        o += "<div class=\"help-body\">" + esc(body) + "</div>";
    } else {
        o += "<div class=\"help-title\">" + esc(title) + "</div>";
    }
    o += "</div></div><div id=\"hints\">";
    struct {
        const char *label, *keys[2];
    } h[] = { { "Choose", { "Up", "Down" } },
              { "Change", { "Left", "Right" } },
              { "Pages", { "Shift+Tab", "Tab" } },
              { "Back", { "Esc", nullptr } } };
    for (auto &e : h) {
        o += std::string("<span class=\"hint\">") + e.label + "</span>";
        for (const char *k : e.keys) {
            if (!k)
                continue;
            static const char *const arrows[] = { "Up", "Down", "Left", "Right" };
            const char *arrow = nullptr;
            for (const char *w : arrows)
                if (!std::strcmp(k, w))
                    arrow = w;
            if (arrow)
                o += std::string("<span class=\"key arrow-key ") + arrow + "\"><div class=\"tri\"></div></span>";
            else
                o += std::string("<span class=\"key\">") + k + "</span>";
        }
    }
    o += "</div>";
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
    const char *names[PAGES_MAX];
    int np = rl_menu_pages(names, PAGES_MAX);
    for (int i = 0; i < np; i++)
        add(s.doc->GetElementById("page-" + std::to_string(i)), H_PAGE, i);
    for (int i = 0; i < n; i++)
        add(s.doc->GetElementById("row-" + std::to_string(i)), H_ROW, i);
    (void)m;
}

/** @brief With RELIFT_MENU_RMLUI_BOXES=1: logs each element's border box (a theme author's check). */
void log_boxes(Rml::Element *e, int depth)
{
    if (depth > 6)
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
    std::string body = markup(m, rows, n, title);
    if (body != s.body) {
        s.body = body;
        s.doc->SetInnerRML(body);
    }
    s.doc->SetClass("dark", m->dark);
    s.doc->SetClass("light", !m->dark);
    s.context->Update();
    if (m->focus >= 0)
        if (Rml::Element *e = s.doc->GetElementById("row-" + std::to_string(m->focus)))
            e->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
    s.context->Update();
    std::memset(m->cv.px, 0, (size_t)m->cv.w * m->cv.h * 4);
    s.context->Render();
    collect_hits(m, n);
    if (const char *e = std::getenv("RELIFT_MENU_RMLUI_BOXES"); e && *e == '1')
        log_boxes(s.doc, 0);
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

const rl_menu_presenter k_rmlui = {
    "rmlui", p_portrait, p_draw_pause, p_draw_settings, p_hit, p_slider_at, p_pause_hint_lines, p_reset,
};

} // namespace

/** @brief Draws the settings screen with RmlUi in the theme of folder dir from now on. */
extern "C" void rl_menu_use_rmlui(const char *dir)
{
    S().theme = dir;
    rl_menu_set_presenter(&k_rmlui);
}
