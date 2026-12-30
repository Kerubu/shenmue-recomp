#version 450
// The light worked out by soft_light.comp, as the window takes it (dreamcomp, 2026-12-29).
layout(std430, set = 0, binding = 1) readonly buffer Light { uvec2 light[]; };
layout(push_constant) uniform Push { uint width, height, afresh; float most; } pc;
layout(location = 0) out vec4 colour;

void main() {
    const uvec2 at = min(uvec2(gl_FragCoord.xy), uvec2(pc.width - 1u, pc.height - 1u));
    const uvec2 l = light[at.y * pc.width + at.x];
    const vec3 c = clamp(vec3(unpackHalf2x16(l.x), unpackHalf2x16(l.y).x), 0.0, 1.0);
    colour = vec4(mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThanEqual(c, vec3(0.0031308))), 1.0);
}
