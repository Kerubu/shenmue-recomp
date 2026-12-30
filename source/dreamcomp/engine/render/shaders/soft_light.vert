#version 450
// One triangle over the whole window, for soft_light.frag (dreamcomp, 2026-12-29).
void main() {
    const vec2 at = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);
}
