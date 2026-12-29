#version 450
layout(triangles) in;
layout(triangle_strip, max_vertices=4) out;
in gl_PerVertex { vec4 gl_Position; } gl_in[];
out gl_PerVertex { vec4 gl_Position; };
layout(location=0) in vec4 param[];
layout(location=0) out vec4 result;
#ifdef DUAL
layout(location=1) in vec2 uv[];
layout(location=1) out vec2 texcoord;
#endif
layout(set=0, binding=0, std430) buffer Status { layout(offset=132) uint fault; };

bool aligned(float a, float b) {
    uint x = floatBitsToUint(a), y = floatBitsToUint(b);
    return a == b || max(x, y) - min(x, y) == 1u;
}

bool side(vec4 p, vec4 q, bool horizontal) {
    precise vec2 a = p.xy * q.w;
    precise vec2 b = q.xy * p.w;
    if (any(isinf(a)) || any(isinf(b))) return false;
    return aligned(a.x, b.x) == !horizontal && aligned(a.y, b.y) == horizontal;
}

void main() {
    for (int i = 0; i < 3; ++i) {
        vec4 p = gl_in[i].gl_Position;
        if (!(p.w > 0) || any(isnan(p)) || any(isinf(p))) {
            atomicOr(fault, 0x01000000u);
            return;
        }
    }
    for (int i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        vec4 a = gl_in[i].gl_Position, b = gl_in[j].gl_Position, c = gl_in[k].gl_Position;
        bool horizontal = side(a, b, true);
        if ((!horizontal && !side(a, b, false)) || !side(a, c, !horizontal)) continue;
        precise float r = 1.0/b.w + 1.0/c.w - 1.0/a.w;
        precise vec3 ndc = b.xyz/b.w + c.xyz/c.w - a.xyz/a.w;
        precise vec4 d = vec4(ndc, 1.0)/r;
        if (!(r > 0) || !(d.w > 0) || any(isinf(d)) || any(isnan(d))) {
            atomicOr(fault, 0x02000000u);
            return;
        }
        precise vec4 numerator = param[j]/b.w + param[k]/c.w - param[i]/a.w;
#ifdef DUAL
        precise vec2 uv_numerator = uv[j]/b.w + uv[k]/c.w - uv[i]/a.w;
        texcoord = uv[i];
#endif
        gl_Position = a; result = param[i]; EmitVertex();
#ifdef DUAL
        texcoord = uv[j];
#endif
        gl_Position = b; result = param[j]; EmitVertex();
#ifdef DUAL
        texcoord = uv[k];
#endif
        gl_Position = c; result = param[k]; EmitVertex();
#ifdef DUAL
        texcoord = uv_numerator/r;
#endif
        gl_Position = d; result = numerator/r; EmitVertex();
        EndPrimitive();
        return;
    }
    atomicOr(fault, 0x04000000u);
}
