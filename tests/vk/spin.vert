#version 450
layout(push_constant) uniform P { float a; float sc; } pc;
layout(location = 0) out vec3 col;
void main()
{
    vec2 p[3] = vec2[3](vec2(0.0, -0.8), vec2(0.7, 0.5), vec2(-0.7, 0.5));
    vec3 c[3] = vec3[3](vec3(1.0, 0.1, 0.1), vec3(0.1, 1.0, 0.1), vec3(0.1, 0.3, 1.0));
    float s = sin(pc.a), co = cos(pc.a);
    vec2 v = p[gl_VertexIndex] * pc.sc;
    gl_Position = vec4(v.x * co - v.y * s, v.x * s + v.y * co, 0.0, 1.0);
    col = c[gl_VertexIndex];
}
