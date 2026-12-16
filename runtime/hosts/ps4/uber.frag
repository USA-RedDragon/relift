#version 450
// TEV ubershader: gpus/flipper shader::fragment(c, Pe::Ordered) for supported configurations, reading the configuration from
// the register buffer at run time instead of specializing on it. Same bindings as the generated programs (0 register
// buffer + planes, 1-8 maps, 9/10 EFB colour/depth R32UI, location 0 flat triangle number). Every step mirrors
// shader.rs (cited by function); exact integer and float order kept (precise = NoContraction).
// Not covered: indirect texturing (IND_CMD modifying coordinates, bump channels 5/6),
// AA passes (pass != 0), PE feedback counters and bounding box (binding 11 is never read by this host).
layout(set = 0, binding = 0, std430) readonly buffer Regs { uint w[]; } R;
layout(set = 0, binding = 1) uniform sampler2D map0;
layout(set = 0, binding = 2) uniform sampler2D map1;
layout(set = 0, binding = 3) uniform sampler2D map2;
layout(set = 0, binding = 4) uniform sampler2D map3;
layout(set = 0, binding = 5) uniform sampler2D map4;
layout(set = 0, binding = 6) uniform sampler2D map5;
layout(set = 0, binding = 7) uniform sampler2D map6;
layout(set = 0, binding = 8) uniform sampler2D map7;
layout(set = 0, binding = 9, r32ui) uniform uimage2D efbc;
layout(set = 0, binding = 10, r32ui) uniform uimage2D efbz;
layout(location = 0) flat in uint tri_in;

const uint REGS_BP = 0x1100u, REGS_KONST = 0x1200u, REGS_WORDS = 0x1208u;
uint bp(uint n) { return R.w[REGS_BP + n]; }
int ibp(uint n) { return int(R.w[REGS_BP + n]); }

// ---- the triangle's record (Record::read / at) ----
uint rec_base; int rx0, ry0; float rxo, ryo;
float plane_at(uint p, int x, int y)
{
    float f0 = uintBitsToFloat(R.w[rec_base + 4u + 3u * p]);
    float fx = uintBitsToFloat(R.w[rec_base + 5u + 3u * p]);
    float fy = uintBitsToFloat(R.w[rec_base + 6u + 3u * p]);
    precise float dx = rxo + float(x - rx0);
    precise float dy = ryo + float(y - ry0);
    precise float a = fx * dx;
    precise float s = f0 + a;
    precise float b = fy * dy;
    precise float v = s + b;
    return v;
}


// ---- no dynamically indexed local arrays (ACO in PSBC aborts on scratch): selects instead ----
int lane(ivec4 v, int i) { return i == 0 ? v.x : i == 1 ? v.y : i == 2 ? v.z : v.w; }
ivec4 swz(ivec4 v, ivec4 sw) { return ivec4(lane(v, sw.x), lane(v, sw.y), lane(v, sw.z), lane(v, sw.w)); }
ivec4 pick4(ivec4 a, ivec4 b, ivec4 c, ivec4 d, int i) { return i == 0 ? a : i == 1 ? b : i == 2 ? c : d; }
int frac8(int i) { return i < 4 ? 255 - 32 * i : 256 - 32 * i; }
int factor(int code, int own, int sa, int da)
{
    int v = code == 1 ? 255 : code == 2 ? own : code == 3 ? 255 - own : code == 4 ? sa : code == 5 ? 255 - sa : code == 6 ? da : code == 7 ? 255 - da : 0;
    return v + (v >> 7);
}
int logic_op(int lop, int s, int d)
{
    int ns = 255 - s, nd = 255 - d;
    switch (lop) {
    case 0: return 0; case 1: return s & d; case 2: return s & nd; case 3: return s; case 4: return ns & d; case 5: return d;
    case 6: return s ^ d; case 7: return s | d; case 8: return 255 - (s | d); case 9: return 255 - (s ^ d); case 10: return nd;
    case 11: return s | nd; case 12: return ns; case 13: return ns | d; case 14: return 255 - (s & d); default: return 255;
    }
}

// ---- div_rn ----
float div_rn(float a, float b)
{
    precise float q = a / b;
    precise float p = q * b;
    precise float c1 = 4097.0 * q; precise float d1 = c1 - q; precise float qh = c1 - d1; precise float ql = q - qh;
    precise float c2 = 4097.0 * b; precise float d2 = c2 - b; precise float bh = c2 - d2; precise float bl = b - bh;
    precise float hh = qh * bh; precise float t = hh - p;
    precise float hl = qh * bl; t = t + hl;
    precise float lh = ql * bh; t = t + lh;
    precise float ll = ql * bl; precise float err = t + ll;
    precise float r = a - p; r = r - err;
    precise float corr = r / b;
    precise float o = q + corr;
    return (isinf(q) || isnan(q)) ? q : o;
}

// ---- texture lookup (sample_map) ----
ivec4 fetch(uint m, ivec2 co, int lv)
{
    vec4 t;
    switch (m) {
    case 0u: t = texelFetch(map0, co, lv); break;
    case 1u: t = texelFetch(map1, co, lv); break;
    case 2u: t = texelFetch(map2, co, lv); break;
    case 3u: t = texelFetch(map3, co, lv); break;
    case 4u: t = texelFetch(map4, co, lv); break;
    case 5u: t = texelFetch(map5, co, lv); break;
    case 6u: t = texelFetch(map6, co, lv); break;
    default: t = texelFetch(map7, co, lv); break;
    }
    return ivec4(floor(t * 255.0 + 0.5));
}
int wrapc(int x, int size, int mode)
{
    int sm1 = size - 1;
    int clampv = clamp(x, 0, sm1);
    int rep = x & sm1;
    int mx = (x & size) != 0 ? ~x : x;
    int mir = mx & sm1;
    return mode == 1 ? rep : (mode == 2 ? mir : clampv);
}
ivec4 at_level(uint m, int w, int h, int sx, int tx, bool linear, int lv, int wrap_s, int wrap_t)
{
    int wl = max(w >> lv, 1), hl = max(h >> lv, 1);
    int sl = sx >> lv, tl = tx >> lv;
    if (linear) { sl -= 64; tl -= 64; }
    int xs = sl >> 7, ys = tl >> 7;
    int fs = linear ? (sl & 127) : 0, ft = linear ? (tl & 127) : 0;
    int xa = wrapc(xs, wl, wrap_s), xb = wrapc(xs + 1, wl, wrap_s);
    int ya = wrapc(ys, hl, wrap_t), yb = wrapc(ys + 1, hl, wrap_t);
    ivec4 acc = fetch(m, ivec2(xa, ya), lv) * ((128 - fs) * (128 - ft));
    acc += fetch(m, ivec2(xb, ya), lv) * (fs * (128 - ft));
    acc += fetch(m, ivec2(xa, yb), lv) * ((128 - fs) * ft);
    acc += fetch(m, ivec2(xb, yb), lv) * (fs * ft);
    return acc >> 14;
}
ivec4 sample_map(uint m, int sx, int tx, vec4 d)
{
    uint bank = m < 4u ? m : 0x20u + m - 4u;
    int img = ibp(0x88u + bank), m0 = ibp(0x80u + bank), m1 = ibp(0x84u + bank);
    int w = (img & 0x3FF) + 1, h = ((img >> 10) & 0x3FF) + 1;
    float dudx = d.x, dvdx = d.y, dudy = d.z, dvdy = d.w;
    bool diag = (m0 & 0x100) != 0;
    precise float sum_u = dudx + dudy;
    precise float sum_v = dvdx + dvdy;
    float sd = diag ? sum_u : max(dudx, dudy);
    float td = diag ? sum_v : max(dvdx, dvdy);
    float dd = max(sd, td);
    int e = int(floatBitsToUint(dd) >> 19) & 0xFFF;
    int raw = e - 2032;
    int bias = bitfieldExtract(m0, 9, 8) >> 1;
    int lod = raw + bias;
    bool mag_lin = ((m0 >> 4) & 1) != 0, min_lin = ((m0 >> 7) & 1) != 0;
    bool linear = lod > 0 ? min_lin : mag_lin;
    int minl = m1 & 0xFF, maxl = (m1 >> 8) & 0xFF;
    lod = lod > maxl ? maxl : (lod < minl ? minl : lod);
    int mipf = (m0 >> 5) & 3;
    bool mip_on = mipf != 0 && lod > 0;
    int lf = lod & 15, lod_int = lod >> 4;
    int base0 = mip_on ? lod_int : 0;
    bool mip_lin = mip_on && lf != 0 && mipf == 2;
    bool round_up = mip_on && mipf == 1 && lf >= 8;
    int base = base0 + (round_up ? 1 : 0);
    int big = max(w, h);
    int nlev = mipf != 0 ? findMSB(uint(big)) + 1 : 1;
    int last = nlev - 1;
    base = min(base, last);
    int base2 = min(base + 1, last);
    int wrap_s = m0 & 3, wrap_t = (m0 >> 2) & 3;
    ivec4 a = at_level(m, w, h, sx, tx, linear, base, wrap_s, wrap_t);
    if (!mip_lin) return a;
    ivec4 b = at_level(m, w, h, sx, tx, linear, base2, wrap_s, wrap_t);
    return (a * (16 - lf) + b * lf) >> 4;
}

// ---- TEV (combine, compare) ----
int combine(uint v, bool alpha, int a, int b, int c, int d)
{
    int bias_c = int(v >> 16 & 3u), sub = int(v >> 18 & 1u), clampb = int(v >> 19 & 1u), scale = int(v >> 20 & 3u);
    a &= 255; b &= 255; c &= 255;
    c += c >> 7;
    int t = a * (256 - c) + b * c;
    int ls = scale == 1 ? 1 : (scale == 2 ? 2 : 0), rs = scale == 3 ? 1 : 0;
    t <<= ls;
    if (scale != 3) t += sub != 0 ? 127 : 128;
    if (sub != 0 && alpha) { t = -t; t >>= 8; } else { t >>= 8; if (sub != 0) t = -t; }
    int bias = bias_c == 1 ? 128 : (bias_c == 2 ? -128 : 0);
    int r = d + bias;
    r <<= ls;
    r += t;
    r >>= rs;
    return clampb != 0 ? clamp(r, 0, 255) : clamp(r, -1024, 1023);
}
// compare with n lanes (3 for colour, 1 for alpha); inputs a, b, c, d per lane
ivec3 compare(uint v, int lanes, ivec3 a, ivec3 b, ivec3 c, ivec3 d)
{
    bool eq = (v >> 18 & 1u) != 0u, clampb = (v >> 19 & 1u) != 0u;
    int scale = int(v >> 20 & 3u);
    int width = lanes == 1 ? 3 : scale;
    bool have_sh = width != 3;
    bool shv = false;
    if (have_sh) {
        int n = width + 1, va = 0, vb = 0;
        for (int k = 0; k < 3; k++) if (k < n) { va |= (lane(ivec4(a, 0), k) & 255) << (8 * k); vb |= (lane(ivec4(b, 0), k) & 255) << (8 * k); }
        shv = eq ? va == vb : va > vb;
    }
    int lo = clampb ? 0 : -1024, hi = clampb ? 255 : 1023;
    bvec3 cnd = have_sh ? bvec3(shv) : (eq ? equal(a & 255, b & 255) : greaterThan(a & 255, b & 255));
    ivec3 t = ivec3(cnd) * (c & 255);
    ivec3 o = clamp(d + t, ivec3(lo), ivec3(hi));
    return lanes == 1 ? ivec3(o.x, 0, 0) : o;
}
int sext11(uint w, int at) { return bitfieldExtract(int(w), at, 11); }


ivec4 tevreg(uint lo, uint hi) { return ivec4(sext11(lo, 0), sext11(hi, 12), sext11(hi, 0), sext11(lo, 12)); }
ivec4 swaptab(int t)
{
    uint lo = bp(0xF6u + 2u * uint(t)), hi = bp(0xF7u + 2u * uint(t));
    return ivec4(int(lo & 3u), int(lo >> 2 & 3u), int(hi & 3u), int(hi >> 2 & 3u));
}
vec2 texuv(uint tp, int x, int y, float iw)
{
    precise float q = plane_at(tp + 2u, x, y) * iw;
    float proj = q != 0.0 ? div_rn(iw, q) : iw;
    precise float u = plane_at(tp, x, y) * proj;
    precise float v = plane_at(tp + 1u, x, y) * proj;
    return vec2(u, v);
}
ivec3 cin(int sel, ivec4 r0, ivec4 r1, ivec4 r2, ivec4 r3, ivec4 tex, ivec4 ras, ivec4 k)
{
    if (sel < 8) { ivec4 r = pick4(r0, r1, r2, r3, sel >> 1); return (sel & 1) != 0 ? ivec3(r.w) : r.xyz; }
    if (sel == 8) return tex.xyz; if (sel == 9) return ivec3(tex.w);
    if (sel == 10) return ras.xyz; if (sel == 11) return ivec3(ras.w);
    if (sel == 12) return ivec3(255); if (sel == 13) return ivec3(128);
    if (sel == 14) return k.xyz; return ivec3(0);
}
int ain(int sel, ivec4 r0, ivec4 r1, ivec4 r2, ivec4 r3, ivec4 tex, ivec4 ras, ivec4 k)
{
    return sel < 4 ? pick4(r0, r1, r2, r3, sel).w : sel == 4 ? tex.w : sel == 5 ? ras.w : sel == 6 ? k.w : 0;
}
int pe_lane(int s, int d, int sa, int dA, int sfc, int dfc, int lop, bool blend_en, bool logic_en, bool sub)
{
    int blended = min((s * factor(sfc, d, sa, dA) + d * factor(dfc, s, sa, dA)) >> 8, 255);
    int subbed = max(d - s, 0);
    return blend_en ? (sub ? subbed : blended) : (logic_en ? logic_op(lop, s, d) : s);
}

bool alpha_cmp(int op, int a, int r)
{
    switch (op) { case 0: return false; case 1: return a < r; case 2: return a == r; case 3: return a <= r; case 4: return a > r; case 5: return a != r; case 6: return a >= r; default: return true; }
}

// ---- fog and range (fog, range_depth) ----
float range_depth(float ze, int x)
{
    int center = int(bp(0xE8u) & 1023u) - 342;
    float distance = float(x - center);
    float width = uintBitsToFloat(R.w[0x101Au]);
    float offset = distance / width;
    float index = clamp(9.0 - abs(offset) * 9.0, 0.0, 9.0);
    int lo = clamp(int(index), 0, 9);
    int hi = min(lo + 1, 9);
    float ka = float(bitfieldExtract(bp(0xE9u + uint(lo >> 1)), (1 - (lo & 1)) * 12, 12)) * (4.0 / 256.0);
    float kb = float(bitfieldExtract(bp(0xE9u + uint(hi >> 1)), (1 - (hi & 1)) * 12, 12)) * (4.0 / 256.0);
    float t = index - float(lo);
    float k = ka * (1.0 - t) + kb * t;
    float hyp = sqrt(k * k + offset * offset);
    return ze * (hyp / k);
}
ivec3 fog(int kind, bool ortho, bool rangeon, float z24f, int x, ivec3 px)
{
    float a = uintBitsToFloat((bp(0xEEu) & 0xFFFFFu) << 12);
    float c = uintBitsToFloat((bp(0xF1u) & 0xFFFFFu) << 12);
    uint bmag = bp(0xEFu) & 0xFFFFFFu, bshift = bp(0xF0u) & 0x1Fu;
    float ze;
    if (ortho) ze = a * (z24f / 16777215.0);
    else ze = (a * 16777215.0) / (float(bmag) - float(uint(z24f) >> bshift));
    if (rangeon) ze = range_depth(ze, x);
    float f = clamp(ze - c, 0.0, 1.0);
    float fv;
    if (kind == 4) fv = 1.0 - exp2(f * -8.0);
    else if (kind == 5) fv = 1.0 - exp2((f * f) * -8.0);
    else if (kind == 6) fv = exp2((f - 1.0) * 8.0);
    else if (kind == 7) { float r = 1.0 - f; fv = exp2((r * r) * -8.0); }
    else fv = f;
    int fi = int(fv * 256.0);
    int inv = 256 - fi;
    int fw = int(bp(0xF2u));
    ivec3 fc = ivec3((fw >> 16) & 255, (fw >> 8) & 255, fw & 255);
    return (px * inv + fi * fc) >> 8;
}

void main()
{
    uint tri = tri_in & 0xFFFFFFu;
    uint genmode = bp(0u);
    int ntex = int(genmode & 0xFu), nchan_all = int(genmode >> 4 & 7u), nstages = int(genmode >> 10 & 0xFu) + 1;
    int nch = min(nchan_all, 2);
    uint planes = uint(2 + 4 * nch + 3 * ntex);
    rec_base = REGS_WORDS + tri * (4u + 3u * planes);
    rx0 = int(R.w[rec_base]); ry0 = int(R.w[rec_base + 1u]);
    rxo = uintBitsToFloat(R.w[rec_base + 2u]); ryo = uintBitsToFloat(R.w[rec_base + 3u]);
    int px = int(gl_FragCoord.x), py = int(gl_FragCoord.y);
    // depth: z plane clamped and truncated
    int z24i = int(clamp(plane_at(planes - 1u, px, py), 0.0, 16777215.0));
    ivec4 col0 = ivec4(0), col1 = ivec4(0);
    if (nch > 0) col0 = ivec4(clamp(vec4(plane_at(1u, px, py), plane_at(2u, px, py), plane_at(3u, px, py), plane_at(4u, px, py)), 0.0, 255.0));
    if (nch > 1) col1 = ivec4(clamp(vec4(plane_at(5u, px, py), plane_at(6u, px, py), plane_at(7u, px, py), plane_at(8u, px, py)), 0.0, 255.0));
    // TEV registers and konst
    ivec4 rg0 = tevreg(bp(0xE0u), bp(0xE1u)), rg1 = tevreg(bp(0xE2u), bp(0xE3u)), rg2 = tevreg(bp(0xE4u), bp(0xE5u)), rg3 = tevreg(bp(0xE6u), bp(0xE7u));
    ivec4 kn0 = tevreg(R.w[REGS_KONST], R.w[REGS_KONST + 1u]), kn1 = tevreg(R.w[REGS_KONST + 2u], R.w[REGS_KONST + 3u]);
    ivec4 kn2 = tevreg(R.w[REGS_KONST + 4u], R.w[REGS_KONST + 5u]), kn3 = tevreg(R.w[REGS_KONST + 6u], R.w[REGS_KONST + 7u]);
    // 1/w at the pixel and the block's points, computed once (only when a texcoord is used)
    int bx = px & ~1, by = py & ~1;
    float iw0 = 0.0, iw1 = 0.0, iw2 = 0.0, iw3 = 0.0;
    if (ntex > 0) { iw0 = div_rn(1.0, plane_at(0u, px, py)); iw1 = div_rn(1.0, plane_at(0u, bx, by)); iw2 = div_rn(1.0, plane_at(0u, bx + 1, by)); iw3 = div_rn(1.0, plane_at(0u, bx, by + 1)); }
    ivec4 raw_tex = ivec4(0);
    for (int s = 0; s < nstages; s++) {
        uint tref = bp(0x28u + uint(s) / 2u) >> (12u * (uint(s) % 2u)) & 0xFFFu;
        uint cv = bp(0xC0u + 2u * uint(s)), av = bp(0xC1u + 2u * uint(s));
        uint ksel = bp(0xF6u + uint(s) / 2u) >> (10u * (uint(s) % 2u));
        int kcsel = int(ksel >> 4 & 0x1Fu), kasel = int(ksel >> 9 & 0x1Fu);
        int sel_tc = int(tref >> 3 & 7u);
        int texcoord = ntex != 0 ? (sel_tc < ntex ? sel_tc : 0) : 0;
        bool has_map = ntex != 0 && (tref >> 6 & 1u) != 0u;
        uint texmap = tref & 7u;
        int channel = int(tref >> 7 & 7u);
        int ras_swap = int(av & 3u), tex_swap = int(av >> 2 & 3u);
        ivec4 ca = ivec4(int(cv >> 12 & 15u), int(cv >> 8 & 15u), int(cv >> 4 & 15u), int(cv & 15u));
        ivec4 aa = ivec4(int(av >> 13 & 7u), int(av >> 10 & 7u), int(av >> 7 & 7u), int(av >> 4 & 7u));
        // rasterized colour
        ivec4 ras = ivec4(0);
        if (channel <= 1 && channel < nch) ras = swz(channel == 0 ? col0 : col1, swaptab(ras_swap));
        // texture
        ivec4 tex;
        if (has_map) {
            uint tp = uint(1 + 4 * nch + 3 * texcoord);
            vec2 uv0 = texuv(tp, px, py, iw0), uv1 = texuv(tp, bx, by, iw1), uv2 = texuv(tp, bx + 1, by, iw2), uv3 = texuv(tp, bx, by + 1, iw3);
            int sx = int(uv0.x * 128.0), tx = int(uv0.y * 128.0);
            precise float d0 = uv1.x - uv2.x; precise float d1 = uv1.y - uv2.y;
            precise float d2 = uv1.x - uv3.x; precise float d3 = uv1.y - uv3.y;
            raw_tex = sample_map(texmap, sx, tx, vec4(abs(d0), abs(d1), abs(d2), abs(d3)));
            tex = swz(raw_tex, swaptab(tex_swap));
        } else tex = ntex != 0 ? ivec4(255) : ivec4(0);
        // konst
        ivec4 k;
        if (kcsel < 8) k.xyz = ivec3(frac8(kcsel));
        else if (kcsel >= 0x0C && kcsel <= 0x0F) k.xyz = pick4(kn0, kn1, kn2, kn3, kcsel - 0x0C).xyz;
        else if (kcsel >= 0x10) k.xyz = ivec3(lane(pick4(kn0, kn1, kn2, kn3, (kcsel - 0x10) & 3), (kcsel - 0x10) >> 2));
        else k.xyz = ivec3(0);
        k.w = kasel < 8 ? frac8(kasel) : kasel >= 0x10 ? lane(pick4(kn0, kn1, kn2, kn3, (kasel - 0x10) & 3), (kasel - 0x10) >> 2) : 0;
        // inputs
        ivec3 in0 = cin(ca.x, rg0, rg1, rg2, rg3, tex, ras, k), in1 = cin(ca.y, rg0, rg1, rg2, rg3, tex, ras, k);
        ivec3 in2 = cin(ca.z, rg0, rg1, rg2, rg3, tex, ras, k), in3 = cin(ca.w, rg0, rg1, rg2, rg3, tex, ras, k);
        int ia0 = ain(aa.x, rg0, rg1, rg2, rg3, tex, ras, k), ia1 = ain(aa.y, rg0, rg1, rg2, rg3, tex, ras, k);
        int ia2 = ain(aa.z, rg0, rg1, rg2, rg3, tex, ras, k), ia3 = ain(aa.w, rg0, rg1, rg2, rg3, tex, ras, k);
        ivec3 out3;
        if ((cv >> 16 & 3u) == 3u) out3 = compare(cv, 3, in0, in1, in2, in3);
        else out3 = ivec3(combine(cv, false, in0.x, in1.x, in2.x, in3.x), combine(cv, false, in0.y, in1.y, in2.y, in3.y), combine(cv, false, in0.z, in1.z, in2.z, in3.z));
        int oa;
        uint abias = av >> 16 & 3u, ascale = av >> 20 & 3u;
        if (abias == 3u && ascale < 3u) oa = compare(av, 3, in0, in1, ivec3(ia2), ivec3(ia3)).x;
        else if (abias == 3u) oa = compare(av, 1, ivec3(ia0), ivec3(ia1), ivec3(ia2), ivec3(ia3)).x;
        else oa = combine(av, true, ia0, ia1, ia2, ia3);
        int dc = int(cv >> 22 & 3u), da = int(av >> 22 & 3u);
        if (dc == 0) rg0.xyz = out3; else if (dc == 1) rg1.xyz = out3; else if (dc == 2) rg2.xyz = out3; else rg3.xyz = out3;
        if (da == 0) rg0.w = oa; else if (da == 1) rg1.w = oa; else if (da == 2) rg2.w = oa; else rg3.w = oa;
    }
    uint lcv = bp(0xC0u + 2u * uint(nstages - 1)), lav = bp(0xC1u + 2u * uint(nstages - 1));
    ivec4 src = ivec4(pick4(rg0, rg1, rg2, rg3, int(lcv >> 22 & 3u)).xyz, pick4(rg0, rg1, rg2, rg3, int(lav >> 22 & 3u)).w) & 255;
    // alpha test
    uint ac = bp(0xF3u);
    int r0 = int(ac & 255u), r1 = int(ac >> 8 & 255u), op0 = int(ac >> 16 & 7u), op1 = int(ac >> 19 & 7u), logic = int(ac >> 22 & 3u);
    bool p0 = alpha_cmp(op0, src.w, r0), p1 = alpha_cmp(op1, src.w, r1);
    bool alpha_ok = logic == 0 ? (p0 && p1) : logic == 1 ? (p0 || p1) : logic == 2 ? (p0 != p1) : (p0 == p1);
    // z texture
    int late = z24i;
    uint ztm = bp(0xF5u) & 15u;
    if ((ztm >> 2) == 1u || (ztm >> 2) == 2u) {
        uint fmt = ztm & 3u;
        int zt = fmt == 0u ? raw_tex.w : fmt == 1u ? (raw_tex.w << 8 | raw_tex.x) : ((raw_tex.x << 8 | raw_tex.y) << 8 | raw_tex.z);
        int zbias = int(bp(0xF4u) & 0xFFFFFFu);
        zt = (zt + zbias) & 0xFFFFFF;
        late = (ztm >> 2) == 1u ? ((zt + z24i) & 0xFFFFFF) : zt;
    }
    // fog
    uint ft = bp(0xF1u);
    int fogk = int(ft >> 21 & 7u);
    if (fogk == 2 || fogk >= 4) src.xyz = fog(fogk, (ft >> 20 & 1u) != 0u, (bp(0xE8u) >> 10 & 1u) != 0u, float(late), px, src.xyz);

    // ---- pixel engine (pixel_engine), single sample ----
    int zm = ibp(0x40u), cm = ibp(0x41u), dsta = ibp(0x42u), pc = ibp(0x43u);
    bool test = (zm & 1) != 0, upd = ((zm >> 4) & 1) != 0, early = ((pc >> 6) & 1) != 0;
    int func = (zm >> 1) & 7;
    int z = early ? z24i : late;
    int fmt = pc & 7;
    bool rgba6 = fmt == 1, rgb565 = fmt == 2;
    ivec2 co = ivec2(px, py);
    int cold = int(imageLoad(efbc, co).x), zraw = int(imageLoad(efbz, co).x);
    int zold = rgb565 ? (zraw & 65535) : zraw;
    int z16;
    {
        int mode = (pc >> 3) & 7, ones = 0;
        for (int n = 1; n <= 12; n++) if ((z >> (24 - n)) == (1 << n) - 1) ones = n;
        int code = z >> 8;
        for (int kk = 1; kk <= 3; kk++) {
            int limit = kk == 1 ? 3 : kk == 2 ? 7 : 12, bits = kk == 1 ? 14 : kk == 2 ? 13 : 12;
            int ex = min(ones, limit);
            int top = ex == limit ? 24 - bits : 23 - bits;
            int value = z >> (top - ex);
            int packed = (ex << bits) | (value & ((1 << bits) - 1));
            if (mode == kk) code = packed;
        }
        z16 = code;
    }
    z = rgb565 ? z16 : z;
    bool zpass = func == 1 ? z < zold : func == 2 ? z == zold : func == 3 ? z <= zold : func == 4 ? z > zold : func == 5 ? z != zold : func == 6 ? z >= zold : func == 7;
    bool fails = test && !zpass;
    bool alive = !(early && fails) && alpha_ok && !(!early && fails);
    bool zwrite = test && upd && zpass && (early || alpha_ok);
    int zw = rgb565 ? ((zraw & 0xFF0000) | z16) : z;
    int znew = zwrite ? zw : zraw;
    // destination
    ivec4 dst;
    {
        ivec4 d6 = ivec4((cold >> 18) & 63, (cold >> 12) & 63, (cold >> 6) & 63, cold & 63);
        d6 = (d6 << 2) | (d6 >> 4);
        int r5 = (cold >> 11) & 31, g6 = (cold >> 5) & 63, b5 = cold & 31;
        ivec3 d565 = ivec3((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2));
        ivec3 d8 = ivec3((cold >> 16) & 255, (cold >> 8) & 255, cold & 255);
        ivec3 rgb = rgb565 ? d565 : d8;
        dst = rgba6 ? d6 : ivec4(rgb, 255);
    }
    bool blend_en = (cm & 1) != 0, logic_en = ((cm >> 1) & 1) != 0, dither = ((cm >> 2) & 1) != 0;
    bool cupd = ((cm >> 3) & 1) != 0, aupd = ((cm >> 4) & 1) != 0, sub = ((cm >> 11) & 1) != 0;
    int dfc = (cm >> 5) & 7, sfc = (cm >> 8) & 7, lop = (cm >> 12) & 15;
    int sa = src.w, dA = dst.w;
    ivec4 outp = ivec4(pe_lane(src.x, dst.x, sa, dA, sfc, dfc, lop, blend_en, logic_en, sub), pe_lane(src.y, dst.y, sa, dA, sfc, dfc, lop, blend_en, logic_en, sub),
                       pe_lane(src.z, dst.z, sa, dA, sfc, dfc, lop, blend_en, logic_en, sub), pe_lane(src.w, dst.w, sa, dA, sfc, dfc, lop, blend_en, logic_en, sub));
    if (((dsta >> 8) & 1) != 0) outp.w = dsta & 255;
    int dith;
    { bool x1 = (px & 1) == 1, y1 = (py & 1) == 1; dith = y1 ? (x1 ? 1 : 3) : (x1 ? 2 : 0); }
    if (dither && (rgba6 || rgb565)) {
        ivec3 v = outp.xyz;
        ivec3 t = v - (v >> 6) + dith;
        if (rgb565) { t.x = v.x - (v.x >> 5) + (dith << 1); t.z = v.z - (v.z >> 5) + (dith << 1); }
        outp.xyz = t;
    }
    int r = outp.x, g = outp.y, b = outp.z, a = outp.w;
    int rgb8 = (r << 16) | (g << 8) | b;
    int col6 = ((r >> 2) << 18) | ((g >> 2) << 12) | ((b >> 2) << 6);
    int a6 = a >> 2;
    int full6 = col6 | a6;
    int col_only6 = col6 | (cold & 0x3f);
    int a_only6 = (cold & 0xffffc0) | a6;
    int with_c6 = aupd ? full6 : col_only6;
    int packed565 = (cold & 0xff0000) | ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
    int opaque = rgb565 ? packed565 : rgb8;
    int with_c = rgba6 ? with_c6 : opaque;
    int a_only = rgba6 ? a_only6 : cold;
    int stored = aupd ? a_only : cold;
    stored = cupd ? with_c : stored;
    int cnew = alive ? stored : cold;
    imageStore(efbc, co, uvec4(uint(cnew)));
    imageStore(efbz, co, uvec4(uint(znew)));
}
