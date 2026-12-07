// Buffers + async compute on a real device (software Vulkan in CI): data correctness through a
// compute chain with transient-buffer aliasing, cross-queue semaphores, and validation cleanliness.
// Exit 77 = SKIP.
#include <cstdio>
#include <cstring>
#include <vector>

#include "check.h"
#include "compute_ops.h"
#include "demo_renderer.h"
using namespace ignis;

static const uint32_t N = 4096;

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 128;
  desc.height = 128;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) {
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  const char* modes[] = {"dedicated", "separate-queue", "shared"};
  std::printf("device: %s, compute mode: %s, validation: %s\n", be->device_name(), modes[int(be->compute_mode())],
              be->validation_active() ? "active" : "NOT active");

  // ---------------------------------------------------------------------------------------------------------
  // 1. Compute chain on the async queue with a graphics pass copying the result to the host.
  //    A = gen, B = A*2, C = B+1 ; A and C alias (same queue, A dead before C starts).
  // ---------------------------------------------------------------------------------------------------------
  ComputeOps ops(*be);
  HostBuffer host = be->create_host_buffer(N * 4);

  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  auto A = g.create_buffer("A", N * 4), B = g.create_buffer("B", N * 4), C = g.create_buffer("C", N * 4);
  auto hdr = g.create_image("hdr", {128, 128, Format::RGBA16_FLOAT});
  g.add_pass("gen", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(A, Usage::StorageWrite); },
             [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 0, v.buffer(A), v.buffer(A), N); });
  g.add_pass("dbl", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(A, Usage::StorageRead); b.write(B, Usage::StorageWrite); },
             [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 1, v.buffer(A), v.buffer(B), N); });
  g.add_pass("inc", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(B, Usage::StorageRead); b.write(C, Usage::StorageWrite); },
             [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 2, v.buffer(B), v.buffer(C), N); });
  // independent graphics work that may overlap the compute chain
  g.add_pass("gfx_clear", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); },
             [&](PassContext& c) {
               auto& v = static_cast<VulkanBackend&>(c.backend);
               ImageRef img = v.image(hdr);
               VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
               att.imageView = img.view;
               att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
               att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
               att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
               att.clearValue.color = {{0.5f, 0.5f, 0.5f, 1.0f}};
               VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
               ri.renderArea = {{0, 0}, {img.width, img.height}};
               ri.layerCount = 1;
               ri.colorAttachmentCount = 1;
               ri.pColorAttachments = &att;
               vkCmdBeginRendering(v.cmd(), &ri);
               vkCmdEndRendering(v.cmd());
             });
  g.add_pass("readback", QueueType::Graphics, [&](PassBuilder& b) { b.read(C, Usage::TransferSrc); b.read(hdr); b.write(bb, Usage::ColorTarget); b.side_effect(); },
             [&](PassContext& c) {
               auto& v = static_cast<VulkanBackend&>(c.backend);
               VkBufferCopy r{0, 0, N * 4};
               vkCmdCopyBuffer(v.cmd(), v.buffer(C).buffer, host.buffer, 1, &r);
               VkBufferMemoryBarrier2 hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
               hb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
               hb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
               hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
               hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
               hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
               hb.buffer = host.buffer;
               hb.size = VK_WHOLE_SIZE;
               VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
               di.bufferMemoryBarrierCount = 1;
               di.pBufferMemoryBarriers = &hb;
               vkCmdPipelineBarrier2(v.cmd(), &di);
               // the backbuffer must also be written: clear it (pass declared ColorTarget on bb)
               ImageRef bbi = v.image(bb);
               VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
               att.imageView = bbi.view;
               att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
               att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
               att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
               VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
               ri.renderArea = {{0, 0}, {bbi.width, bbi.height}};
               ri.layerCount = 1;
               ri.colorAttachmentCount = 1;
               ri.pColorAttachments = &att;
               vkCmdBeginRendering(v.cmd(), &ri);
               vkCmdEndRendering(v.cmd());
             });

  auto plan = g.compile();
  CHECK(plan.resource_slot[A.id] == plan.resource_slot[C.id]);   // aliased: same queue, A dead before C
  CHECK(plan.resource_slot[A.id] != plan.resource_slot[B.id]);   // A and B overlap in "dbl"
  CHECK(plan.aliased_bytes < plan.naive_bytes);
  CHECK(!plan.async_overlap.empty());                            // gfx_clear can overlap the compute chain
  CHECK(plan.resource_queues[C.id] == 3);                        // written on compute, read on graphics

  for (int i = 0; i < 6; ++i) {  // several frames: frame-slot cycling, timeline reuse
    CHECK(be->acquire());
    be->bind_backbuffer(bb);
    std::memset(host.ptr, 0, host.size);
    g.execute(plan, *be);
    be->wait_idle();
    const uint32_t* out = static_cast<const uint32_t*>(host.ptr);
    for (uint32_t k = 0; k < N; ++k) {
      if (out[k] != (k * 3 + 7) * 2 + 1) {
        std::fprintf(stderr, "frame %d: out[%u] = %u, expected %u\n", i, k, out[k], (k * 3 + 7) * 2 + 1);
        return 1;
      }
    }
  }
  auto st = be->stats();
  std::printf("submissions: %u, cross-queue waits: %u\n", st.submissions, st.cross_queue_waits);
  CHECK(st.submissions >= 6 * 3);       // compute batch + >=2 graphics batches per frame
  CHECK(st.cross_queue_waits >= 6);     // graphics waits on compute every frame
  CHECK(be->validation_messages() == 0);

  // ---------------------------------------------------------------------------------------------------------
  // 2. Demo renderer with GPU particles: sim on async compute, drawn as additive points. Render both ways
  //    (async queue / forced onto graphics) and verify the images match exactly.
  // ---------------------------------------------------------------------------------------------------------
  auto render_demo = [&](bool async) {
    DemoRenderer demo(*be, DemoOptions{true, async});
    std::vector<uint8_t> px;
    for (int i = 0; i < 4; ++i) {
      CHECK(be->acquire());
      if (i == 3) be->request_readback();
      demo.render(*be, 7);  // same animation time both runs
    }
    uint32_t w, h;
    CHECK(be->read_back(px, w, h));
    return px;
  };
  auto img_async = render_demo(true);
  auto img_gfx = render_demo(false);
  CHECK(img_async.size() == img_gfx.size());
  CHECK(std::memcmp(img_async.data(), img_gfx.data(), img_async.size()) == 0);
  // particles actually drew something besides the triangle: count distinct non-background pixels
  size_t lit = 0;
  for (size_t i = 0; i < img_async.size(); i += 4) lit += (img_async[i] + img_async[i + 1] + img_async[i + 2]) > 90;
  CHECK(lit > 300);
  CHECK(be->validation_messages() == 0);
  std::puts("vulkan_async OK");
}
