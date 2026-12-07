// Renders the demo graph offscreen and checks pixels + validation cleanliness.
// Exit code 77 = SKIP (no Vulkan 1.3 device available).
#include <cstdio>
#include <vector>

#include "check.h"
#include "demo_renderer.h"
using namespace ignis;

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 256;
  desc.height = 256;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) {
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  std::printf("device: %s, validation layer: %s\n", be->device_name(), be->validation_active() ? "active" : "NOT active");
  DemoRenderer renderer(*be);

  // Several frames exercise frame-in-flight cycling, realize() caching and barrier state across frames.
  for (int i = 0; i < 5; ++i) {
    CHECK(be->acquire());
    if (i == 4) be->request_readback();
    renderer.render(*be);
  }
  std::vector<uint8_t> px;
  uint32_t w = 0, h = 0;
  CHECK(be->read_back(px, w, h));
  CHECK(w == 256 && h == 256 && px.size() == size_t(w) * h * 4);

  auto at = [&](uint32_t x, uint32_t y) { return &px[(size_t(y) * w + x) * 4]; };
  // corner: clear colour (0.02,0.02,0.04) through ACES + sRGB => dark, nonzero
  const uint8_t* c = at(2, 2);
  CHECK(c[0] < 60 && c[1] < 60 && c[2] < 80);
  CHECK(c[3] == 255);
  // triangle centre (0,0 NDC => pixel 128,128): blend of the three HDR vertex colours => clearly brighter than clear
  const uint8_t* t = at(128, 140);
  CHECK(t[0] + t[1] + t[2] > 150);
  // near the red (top) vertex red dominates; near the blue (bottom-left) vertex blue dominates
  const uint8_t* top = at(128, 70);
  CHECK(top[0] > top[1] && top[0] > top[2]);
  const uint8_t* bl = at(60, 200);
  CHECK(bl[2] > bl[0] && bl[2] > bl[1]);

  // graph facts
  const auto& plan = renderer.last_plan();
  CHECK(plan.order.size() == 2);
  CHECK(plan.transitions.size() == 4);  // hdr: U->Color, Color->Read; backbuffer: U->Color, Color->Present

  CHECK(be->validation_messages() == 0);

  // ---- transient aliasing on a real device: t1 and t3 must share memory ----
  {
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    const ImageDesc d{256, 256, Format::RGBA16_FLOAT};
    auto t1 = g.create_image("t1", d), t2 = g.create_image("t2", d), t3 = g.create_image("t3", d);
    auto clear = [&](ResourceHandle r, float v) {
      return [&g, r, v](PassContext& c) {
        auto& vb = static_cast<VulkanBackend&>(c.backend);
        ImageRef img = vb.image(r);
        VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = img.view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.clearValue.color = {{v, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {img.width, img.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        vkCmdBeginRendering(vb.cmd(), &ri);
        vkCmdEndRendering(vb.cmd());
      };
    };
    g.add_pass("p1", QueueType::Graphics, [&](PassBuilder& b) { b.write(t1, Usage::ColorTarget); }, clear(t1, 0.1f));
    g.add_pass("p2", QueueType::Graphics, [&](PassBuilder& b) { b.read(t1); b.write(t2, Usage::ColorTarget); }, clear(t2, 0.2f));
    g.add_pass("p3", QueueType::Graphics, [&](PassBuilder& b) { b.read(t2); b.write(t3, Usage::ColorTarget); }, clear(t3, 0.3f));
    g.add_pass("p4", QueueType::Graphics, [&](PassBuilder& b) { b.read(t3); b.write(bb, Usage::ColorTarget); }, clear(bb, 1.0f));
    auto plan = g.compile();
    CHECK(plan.slots.size() == 2);
    CHECK(plan.aliased_bytes < plan.naive_bytes);
    CHECK(plan.resource_slot[t1.id] == plan.resource_slot[t3.id]);
    for (int i = 0; i < 3; ++i) {
      CHECK(be->acquire());
      be->request_readback();
      be->bind_backbuffer(bb);
      g.execute(plan, *be);
    }
    CHECK(be->read_back(px, w, h));
    CHECK(at(10, 10)[0] == 255 && at(10, 10)[1] == 0 && at(10, 10)[2] == 0);  // p4 clear: pure red
    CHECK(be->validation_messages() == 0);
  }
  std::puts("vulkan_headless OK");
}
