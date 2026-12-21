#version 450
// spinning triangle: positions from the vertex index, rotation angle and aspect in push constants
layout(push_constant) uniform PC { float angle; float aspect; } pc;
layout(location = 0) out vec3 color;
const vec2 pos[3] = vec2[](vec2(0.0, -0.7), vec2(0.62, 0.45), vec2(-0.62, 0.45));
const vec3 col[3] = vec3[](vec3(1.0, 0.2, 0.2), vec3(0.2, 1.0, 0.2), vec3(0.2, 0.4, 1.0));
void main() {
    float c = cos(pc.angle), s = sin(pc.angle);
    vec2 p = vec2(c * pos[gl_VertexIndex].x - s * pos[gl_VertexIndex].y, s * pos[gl_VertexIndex].x + c * pos[gl_VertexIndex].y);
    gl_Position = vec4(p.x / max(pc.aspect, 1.0), p.y * min(pc.aspect, 1.0), 0.0, 1.0);
    color = col[gl_VertexIndex];
}
