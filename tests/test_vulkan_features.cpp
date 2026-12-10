// Imported (persistent) buffers, the persistent pipeline cache, and bindless descriptor tables on a real device.
// Exit 77 = SKIP.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "bindless.comp.spv.h"
#include "check.h"
#include "compute_ops.h"
using namespace ignis;

static const uint32_t N = 1024;

static std::unique_ptr<VulkanBackend> make(const std::string& cache = {}) {
  VulkanBackendDesc d;
  d.validation = true;
  d.width = d.height = 64;
  d.pipeline_cache_path = cache;
  std::string err;
  auto be = VulkanBackend::create(d, &err);
  if (!be) std::printf("SKIP: %s\n", err.c_str());
  return be;
}

static void run_frame(VulkanBackend& be, RenderGraph& g, const CompiledGraph& plan, const std::function<void()>& bind) {
  CHECK(be.acquire());
  bind();
  g.execute(plan, be);
}

// A persistent buffer is seeded by one graph, then bumped by an async-compute pass in a second graph every frame
// (so its final transition runs on the compute queue), and read back by a third. State must carry across frames.
static void test_imported(VulkanBackend& be) {
  ComputeOps ops(be);
  BufferRef X = be.create_device_buffer(N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
  HostBuffer host = be.create_host_buffer(N * 4);

  RenderGraph init;
  auto xi = init.import_buffer("X", N * 4, Usage::StorageRead, Usage::StorageRead);
  init.add_pass("seed", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(xi, Usage::StorageWrite); },
                [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 0, v.buffer(xi), v.buffer(xi), N); });
  RenderGraph bump;
  auto xb = bump.import_buffer("X", N * 4, Usage::StorageRead, Usage::StorageRead);
  bump.add_pass("bump", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(xb, Usage::StorageWrite); },
                [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 2, v.buffer(xb), v.buffer(xb), N); });
  RenderGraph rd;
  auto xr = rd.import_buffer("X", N * 4, Usage::StorageRead, Usage::StorageRead);
  rd.add_pass("copy", QueueType::Graphics, [&](PassBuilder& b) { b.read(xr, Usage::TransferSrc); b.side_effect(); },
              [&](PassContext& c) {
                auto& v = static_cast<VulkanBackend&>(c.backend);
                VkBufferCopy r{0, 0, N * 4};
                vkCmdCopyBuffer(v.cmd(), v.buffer(xr).buffer, host.buffer, 1, &r);
              });
  auto pi = init.compile(), pb = bump.compile(), pr = rd.compile();
  // the compute-queue final transition must be planned for the bump graph, a graphics one for the reader
  bool compute_final = false;
  for (auto& t : pb.transitions) compute_final |= t.pass == kFinalPass && t.queue == QueueType::AsyncCompute;
  CHECK(compute_final);
  for (auto& t : pr.transitions) CHECK(!(t.pass == kFinalPass && t.queue == QueueType::AsyncCompute));

  run_frame(be, init, pi, [&] { be.bind_buffer(xi, X); });
  for (uint32_t f = 1; f <= 8; ++f) {
    run_frame(be, bump, pb, [&] { be.bind_buffer(xb, X); });
    run_frame(be, rd, pr, [&] { be.bind_buffer(xr, X); });
    be.wait_idle();
    const uint32_t* out = static_cast<const uint32_t*>(host.ptr);
    for (uint32_t k = 0; k < N; ++k)
      if (out[k] != k * 3 + 7 + f) {
        std::fprintf(stderr, "frame %u: X[%u] = %u, expected %u\n", f, k, out[k], k * 3 + 7 + f);
        std::exit(1);
      }
  }
  // explicit lifetime: freed buffers are gone, double free is an error, and a replacement works in the same graph
  {
    BufferRef tmp = be.create_device_buffer(N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    be.destroy_device_buffer(tmp);
    bool threw_free = false;
    try { be.destroy_device_buffer(tmp); } catch (const std::runtime_error&) { threw_free = true; }
    CHECK(threw_free);
    BufferRef X2 = be.create_device_buffer(N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    run_frame(be, init, pi, [&] { be.bind_buffer(xi, X2); });
    run_frame(be, bump, pb, [&] { be.bind_buffer(xb, X2); });
    run_frame(be, rd, pr, [&] { be.bind_buffer(xr, X2); });
    be.wait_idle();
    CHECK(static_cast<const uint32_t*>(host.ptr)[5] == 5 * 3 + 7 + 1);
    be.destroy_device_buffer(X2);
  }
  // retire_device_buffer: gone for the caller at once, freed after the frames in flight (no GPU idle); double retire is an error; frames keep working
  {
    BufferRef tmp = be.create_device_buffer(N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    be.retire_device_buffer(tmp);
    bool threw_retire = false;
    try { be.retire_device_buffer(tmp); } catch (const std::runtime_error&) { threw_retire = true; }
    CHECK(threw_retire);
    for (int i = 0; i < 4; ++i) { run_frame(be, rd, pr, [&] { be.bind_buffer(xr, X); }); be.wait_idle(); }   // X is still live: the frames go by and retire the temp
  }
  // an async pass may use imported buffers but still not imported images
  RenderGraph bad;
  auto img = bad.import_resource("img", Usage::Undefined, Usage::Present);
  bad.add_pass("c", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(img, Usage::StorageWrite); }, {});
  bool threw = false;
  try { bad.compile(); } catch (const std::runtime_error&) { threw = true; }
  CHECK(threw);
  CHECK(be.validation_messages() == 0);
  std::puts("imported buffers OK");
}

static void test_pipeline_cache() {
  const std::string path = "ignis_test_pipeline.cache";
  std::remove(path.c_str());
  size_t saved = 0;
  {
    auto be = make(path);
    if (!be) return;
    CHECK(be->pipeline_cache_loaded_bytes() == 0);  // no file yet
    ComputeOps ops(*be);                            // compiles a pipeline into the cache
    saved = be->pipeline_cache_size();
    CHECK(saved > 0);
  }  // shutdown writes the file
  std::vector<char> blob;
  {
    std::ifstream f(path, std::ios::binary);
    CHECK(bool(f));
    blob.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  CHECK(blob.size() == saved);
  {
    auto be = make(path);
    CHECK(be->pipeline_cache_loaded_bytes() == blob.size());  // accepted
    ComputeOps ops(*be);                                      // works against the warm cache
  }
  auto write = [&](const std::vector<char>& d) { std::ofstream f(path, std::ios::binary | std::ios::trunc); f.write(d.data(), std::streamsize(d.size())); };
  {  // garbage
    write(std::vector<char>(200, 'x'));
    auto be = make(path);
    CHECK(be->pipeline_cache_loaded_bytes() == 0);
    ComputeOps ops(*be);
  }
  {  // valid-looking header from a different device
    std::vector<char> d = blob;
    d[8] ^= 0x5a;  // vendorID byte
    write(d);
    auto be = make(path);
    CHECK(be->pipeline_cache_loaded_bytes() == 0);
  }
  {  // truncated
    write(std::vector<char>(blob.begin(), blob.begin() + 10));
    auto be = make(path);
    CHECK(be->pipeline_cache_loaded_bytes() == 0);
  }
  std::remove(path.c_str());
  std::puts("pipeline cache OK");
}

static void test_bindless(VulkanBackend& be) {
  if (!be.bindless_supported()) {
    std::puts("bindless: device lacks descriptor indexing, skipped");
    return;
  }
  VkDevice dev = be.device();
  VkShaderModule cs = be.create_shader_module(spv_bindless_comp, sizeof(spv_bindless_comp));
  VkDescriptorSetLayout set_layout = be.bindless_layout();
  VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
  VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pl.setLayoutCount = 1;
  pl.pSetLayouts = &set_layout;
  pl.pushConstantRangeCount = 1;
  pl.pPushConstantRanges = &pcr;
  VkPipelineLayout layout;
  vk::check(vkCreatePipelineLayout(dev, &pl, nullptr, &layout), "layout");
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
  ci.layout = layout;
  VkPipeline pipe;
  vk::check(vkCreateComputePipelines(dev, be.pipeline_cache(), 1, &ci, nullptr, &pipe), "pipeline");
  be.defer_destroy([=](VkDevice d) { vkDestroyPipeline(d, pipe, nullptr); vkDestroyPipelineLayout(d, layout, nullptr); });

  ComputeOps ops(be);
  const VkBufferUsageFlags su = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  BufferRef A = be.create_device_buffer(N * 4, su), B = be.create_device_buffer(N * 4, su), D = be.create_device_buffer((N + 4) * 4, su);
  HostBuffer host = be.create_host_buffer((N + 4) * 4);
  uint32_t sa = be.bindless_add_buffer(A.buffer), sb = be.bindless_add_buffer(B.buffer), sd = be.bindless_add_buffer(D.buffer);
  CHECK(sa != sb && sb != sd && sa != sd);

  RenderGraph g;
  auto ga = g.import_buffer("A", N * 4, Usage::StorageRead, Usage::StorageRead);
  auto gb = g.import_buffer("B", N * 4, Usage::StorageRead, Usage::StorageRead);
  auto gd = g.import_buffer("D", (N + 4) * 4, Usage::StorageRead, Usage::StorageRead);
  auto hdr = g.create_image("hdr", {16, 16, Format::RGBA16_FLOAT});
  g.add_pass("gen", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(ga, Usage::StorageWrite); },
             [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 0, v.buffer(ga), v.buffer(ga), N); });
  g.add_pass("inc", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(ga, Usage::StorageRead); b.write(gb, Usage::StorageWrite); },
             [&](PassContext& c) { auto& v = static_cast<VulkanBackend&>(c.backend); ops.dispatch(v, 2, v.buffer(ga), v.buffer(gb), N); });
  g.add_pass("clear", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); },
             [&](PassContext& c) {
               auto& v = static_cast<VulkanBackend&>(c.backend);
               ImageRef img = v.image(hdr);
               VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
               att.imageView = img.view;
               att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
               att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
               att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
               att.clearValue.color = {{0.5f, 0.25f, 0.125f, 1.0f}};
               VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
               ri.renderArea = {{0, 0}, {img.width, img.height}};
               ri.layerCount = 1;
               ri.colorAttachmentCount = 1;
               ri.pColorAttachments = &att;
               vkCmdBeginRendering(v.cmd(), &ri);
               vkCmdEndRendering(v.cmd());
             });
  uint32_t tex_slot = ~0u;
  // Reads a, b and the texture purely by index; the graph reads only declare the dependencies.
  g.add_pass("bindless", QueueType::AsyncCompute,
             [&](PassBuilder& b) { b.read(ga, Usage::StorageRead); b.read(gb, Usage::StorageRead); b.read(hdr, Usage::ShaderRead); b.write(gd, Usage::StorageWrite); },
             [&](PassContext& c) {
               auto& v = static_cast<VulkanBackend&>(c.backend);
               VkCommandBuffer cb = v.cmd();
               VkDescriptorSet set = v.bindless_set();
               vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
               vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
               uint32_t pc[5] = {sa, sb, sd, tex_slot, N};
               vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 20, pc);
               vkCmdDispatch(cb, (N + 63) / 64, 1, 1);
             });
  g.add_pass("copy", QueueType::Graphics, [&](PassBuilder& b) { b.read(gd, Usage::TransferSrc); b.side_effect(); },
             [&](PassContext& c) {
               auto& v = static_cast<VulkanBackend&>(c.backend);
               VkBufferCopy r{0, 0, (N + 4) * 4};
               vkCmdCopyBuffer(v.cmd(), v.buffer(gd).buffer, host.buffer, 1, &r);
             });
  auto plan = g.compile();
  be.realize(g, plan);  // the transient image exists from here on; register it (valid until the plan changes)
  tex_slot = be.bindless_add_image(be.image(hdr).view);

  for (int f = 0; f < 4; ++f) {
    run_frame(be, g, plan, [&] { be.bind_buffer(ga, A); be.bind_buffer(gb, B); be.bind_buffer(gd, D); });
    be.wait_idle();
    const uint32_t* out = static_cast<const uint32_t*>(host.ptr);
    for (uint32_t k = 0; k < N; ++k) {
      uint32_t want = (k * 3 + 7) + (k * 3 + 7 + 1);
      if (out[k] != want) {
        std::fprintf(stderr, "frame %d: D[%u] = %u, expected %u\n", f, k, out[k], want);
        std::exit(1);
      }
    }
    float tex[4];
    std::memcpy(tex, out + N, 16);
    CHECK(tex[0] == 0.5f && tex[1] == 0.25f && tex[2] == 0.125f && tex[3] == 1.0f);
  }

  // slot lifetime: a removed slot is not reused until the frames that may still read it have retired
  be.bindless_remove_buffer(sb);
  uint32_t fresh = be.bindless_add_buffer(B.buffer);
  CHECK(fresh != sb);
  for (int f = 0; f < 3; ++f) {
    CHECK(be.acquire());
    RenderGraph empty;
    auto e = empty.compile();
    empty.execute(e, be);
  }
  CHECK(be.bindless_add_buffer(B.buffer) == sb);
  CHECK(be.validation_messages() == 0);
  std::puts("bindless OK");
}

int main() {
  test_pipeline_cache();
  auto be = make();
  if (!be) return 77;
  std::printf("device: %s, validation: %s, bindless: %s\n", be->device_name(), be->validation_active() ? "active" : "NOT active",
              be->bindless_supported() ? "yes" : "no");
  test_imported(*be);
  test_bindless(*be);
  CHECK(be->validation_messages() == 0);
  std::puts("vulkan features OK");
}
