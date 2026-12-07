#version 450
layout(set = 0, binding = 0) readonly buffer Particles { vec4 pos[]; };
layout(location = 0) out vec3 vColor;
void main() {
  vec4 p = pos[gl_VertexIndex];
  gl_Position = vec4(p.xy, 0.0, 1.0);
  gl_PointSize = 3.0;
  vColor = mix(vec3(0.2, 0.6, 2.0), vec3(2.0, 1.2, 0.3), p.w) * 0.6;
}
