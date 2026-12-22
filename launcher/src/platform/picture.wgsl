// The egui callback viewport covers only the snapped game picture. The
// fragment position is absolute in the render target, not relative to it.
@group(0) @binding(0) var game: texture_2d<f32>;
@group(0) @binding(1) var<uniform> picture: vec4<i32>;

@vertex
fn vertex(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    let corners = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
    return vec4f(corners[i], 0, 1);
}

@fragment
fn fragment(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let pixel = vec2u(vec2i(pos.xy) - picture.xy);
    let size = vec2u(picture.zw);
    let texel = ((2u * pixel + vec2u(1u)) * textureDimensions(game, 0)) / (2u * size);
    return textureLoad(game, vec2i(texel), 0);
}
