#version 450
layout(location = 0) out vec3 vColor;
void main() {
  const vec2 pos[3] = vec2[](vec2(0.0, -0.6), vec2(0.6, 0.6), vec2(-0.6, 0.6));
  // HDR vertex colours (>1.0) so the tonemap pass has real work to do.
  const vec3 col[3] = vec3[](vec3(4.0, 0.4, 0.2), vec3(0.2, 3.0, 0.4), vec3(0.3, 0.4, 5.0));
  gl_Position = vec4(pos[gl_VertexIndex], 0.0, 1.0);
  vColor = col[gl_VertexIndex];
}
