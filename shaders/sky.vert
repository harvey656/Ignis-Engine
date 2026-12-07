#version 450
// Background: one fullscreen triangle at the far plane; the fragment stage turns the pixel into a world-space view ray.
layout(location = 0) out vec2 vNdc;
void main() {
  vec2 ndc = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2)) * 2.0 - 1.0;
  vNdc = ndc;
  gl_Position = vec4(ndc, 1.0, 1.0);
}
