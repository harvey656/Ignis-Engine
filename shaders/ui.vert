#version 450
// Runtime UI quads (engine/ui/draw.h UiVertex): device-pixel positions -> clip space. The box / mode data is flat across the quad.
layout(location = 0) in vec4 aPosUV;    // x, y (device px), u, v
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec4 aBox;      // centre x, y, half extents
layout(location = 3) in vec4 aParams;   // radius, border, mode, pad
layout(location = 4) in vec4 aProj;     // projected screen x, y (device px), clip w; w == 0: not projected (world-space panels)
layout(push_constant) uniform PC {
  vec2 screen;
  uint tex;       // bindless slot of the batch's texture (glyph batches: the atlas)
  uint flags;     // bit 0: the target is sRGB (colours are authored in sRGB and converted)
} pc;
layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec2 vPos;
layout(location = 3) flat out vec4 vBox;
layout(location = 4) flat out vec4 vParams;
void main() {
  vUV = aPosUV.zw;
  vColor = aColor;
  vPos = aPosUV.xy;
  vBox = aBox;
  vParams = aParams;
  if (aProj.z > 0.0)
    gl_Position = vec4((aProj.xy / pc.screen * 2.0 - 1.0) * aProj.z, 0.0, aProj.z);   // perspective-correct varyings follow from w
  else
    gl_Position = vec4(aPosUV.xy / pc.screen * 2.0 - 1.0, 0.0, 1.0);
}
