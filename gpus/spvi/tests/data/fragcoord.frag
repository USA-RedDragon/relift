#version 450
// A fragment program reading its built-in FragCoord: tests/graphics.rs.
layout(location = 0) out vec4 o;
void main() { o = vec4(gl_FragCoord.xy * 2.0, gl_FragCoord.zw); }
