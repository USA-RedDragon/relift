#version 450
layout(triangles, invocations=32) in;
#ifdef AFFINE
layout(triangle_strip, max_vertices=128) out;
layout(location=0) in vec4 attr[];
layout(location=0) out vec4 varying0;
#else
layout(triangle_strip, max_vertices=256) out;
#endif
out gl_PerVertex { vec4 gl_Position; };
layout(push_constant) uniform Raster { layout(offset=32) vec4 viewport; } p;
layout(constant_id=0) const int xbits = 0;
layout(constant_id=1) const int ybits = 0;
layout(constant_id=2) const int quarters = 0;
layout(constant_id=3) const int negative = 0;
const int pixel = 65536;
const int dilate = quarters * 16384;

float distanceToPlane(vec4 v, int plane) {
    if (plane == 4 && negative == 0) return v.z;
    return v.w + ((plane & 1) == 0 ? v[plane >> 1] : -v[plane >> 1]);
}

int turn(ivec2 d, ivec2 v) {
    int hi, lo, rh, rl;
    imulExtended(d.x, v.y, hi, lo);
    imulExtended(d.y, v.x, rh, rl);
    if (hi != rh) return hi > rh ? 1 : -1;
    return lo == rl ? 0 : uint(lo) > uint(rl) ? 1 : -1;
}

void main() {
    vec4 poly[9], clipped[9];
    int n = 3;
    for (int i = 0; i < n; ++i) poly[i] = gl_in[i].gl_Position;
    for (int plane = 0; plane < 6; ++plane) {
        int count = 0;
        vec4 a = poly[n - 1];
        float da = distanceToPlane(a, plane);
        for (int i = 0; i < n; ++i) {
            vec4 b = poly[i];
            float db = distanceToPlane(b, plane);
            if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
                float t = da / (da - db);
                clipped[count++] = mix(a, b, t);
            }
            if (db >= 0) clipped[count++] = b;
            da = db;
            a = b;
        }
        if (count < 3) return;
        n = count;
        for (int i = 0; i < n; ++i) poly[i] = clipped[i];
    }
    ivec2 extent = ivec2(abs(p.viewport.zw));
    vec2 scale = vec2(256 << xbits, 256 << ybits);
    ivec2 xy[9], low = extent * pixel, high = ivec2(0);
    int m = 0;
    for (int i = 0; i < n; ++i) {
        if (poly[i].w <= 0) continue;
        vec2 ndc = clamp(poly[i].xy / poly[i].w, -1.0, 1.0);
        vec2 window = p.viewport.xy + (ndc + 1.0) * (0.5 * p.viewport.zw);
        ivec2 pt = ivec2(roundEven(window * scale) * (float(pixel) / scale));
        low = min(low, pt);
        high = max(high, pt);
        xy[m++] = pt;
    }
    if (m < 3) return;
    int winding = 0;
    for (int i = 1; i + 1 < m && winding == 0; ++i)
        winding = turn(xy[i] - xy[0], xy[i+1] - xy[0]);
    if (winding == 0) return;
    ivec2 lo = max(ivec2(0), (low - dilate - 1) >> 16);
    ivec2 hi = min(extent, ((high + dilate) >> 16) + 1);
    for (int y = lo.y + gl_InvocationID; y < hi.y; y += 32) {
        int left = lo.x, right = hi.x;
        for (int i = 0; i < m && left < right; ++i) {
            ivec2 a = xy[i];
            ivec2 d = winding * (xy[(i + 1) % m] - a);
            int dy = y * pixel + (d.x > 0 ? pixel + dilate : -dilate) - a.y;
            int offset = (d.y < 0 ? pixel + dilate : -dilate) - a.x;
            int l = left, h = right;
            while (l < h) {
                int mid = (l + h) >> 1;
                bool inside = turn(d, ivec2(mid * pixel + offset, dy)) >= 0;
                if (inside == (d.y >= 0)) l = mid + 1;
                else h = mid;
            }
            if (d.y < 0) left = l;
            else right = l;
        }
        if (left >= right) continue;
        for (int j = 0; j < 4; ++j) {
            vec2 pt = vec2(((j & 1) != 0) == (winding > 0) ? right : left, y + (j >> 1));
#ifdef AFFINE
            vec2 ndc = (pt - p.viewport.xy) * 2.0 / p.viewport.zw - 1.0;
            vec2 a = gl_in[0].gl_Position.xy;
            vec2 b = gl_in[1].gl_Position.xy - a, c = gl_in[2].gl_Position.xy - a;
            vec2 delta = ndc - a;
            float det = b.x * c.y - b.y * c.x;
            vec2 uv = vec2(delta.x * c.y - delta.y * c.x, b.x * delta.y - b.y * delta.x) / det;
            varying0 = attr[0] + uv.x * (attr[1] - attr[0]) + uv.y * (attr[2] - attr[0]);
            gl_Position = vec4(ndc, 0.0, 1.0);
#else
            gl_Position = vec4((pt - p.viewport.xy) * 2.0 / p.viewport.zw - 1.0, 0.5, 1.0);
#endif
            EmitVertex();
        }
        EndPrimitive();
    }
}
