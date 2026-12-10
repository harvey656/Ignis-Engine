// D3D12 backend: headless render with pixel checks, compute chain with transient-buffer aliasing and async
// compute, graphics->compute image handoff (barrier bounce), and async-vs-sync image equality.
// Exit 77 = SKIP (no D3D12 device).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <vector>

#include "check.h"
#include "demo_d3d12.h"
using namespace ignis;

static const uint32_t N = 4096;

static std::unique_ptr<D3D12Backend> make(const std::string& cache = {}) {
  D3D12BackendDesc d;
  d.validation = true;
  d.width = d.height = 64;
  d.pipeline_cache_path = cache;
  std::string err;
  auto be = D3D12Backend::create(d, &err);
  if (!be) std::printf("SKIP: %s\n", err.c_str());
  return be;
}

static D3D12HostBuffer make_upload(D3D12Backend& be, uint64_t size, ComPtr<ID3D12Resource>& keep) {
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = size;
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  CHECK(SUCCEEDED(be.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&keep))));
  D3D12HostBuffer u;
  u.resource = keep.Get();
  u.size = size;
  CHECK(SUCCEEDED(keep->Map(0, nullptr, &u.ptr)));
  return u;
}

static void run(D3D12Backend& be, RenderGraph& g, const CompiledGraph& plan, const std::function<void()>& bind) {
  CHECK(be.acquire());
  bind();
  g.execute(plan, be);
}

// Shader-free: upload -> X (graphics, imported) -> Y (async compute copy, imported; its final transition runs on the
// compute queue) -> host (graphics). State must carry across frames and queues.
static void test_imported(D3D12Backend& be) {
  const uint32_t K = 256;
  ComPtr<ID3D12Resource> up_keep;
  D3D12HostBuffer up = make_upload(be, K * 4, up_keep);
  D3D12HostBuffer host = be.create_host_buffer(K * 4);
  D3D12BufferRef X = be.create_device_buffer(K * 4), Y = be.create_device_buffer(K * 4);

  RenderGraph g1;
  auto x1 = g1.import_buffer("X", K * 4, Usage::StorageRead, Usage::StorageRead);
  g1.add_pass("upload", QueueType::Graphics, [&](PassBuilder& b) { b.write(x1, Usage::TransferDst); },
              [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); d.cmd()->CopyBufferRegion(d.buffer(x1).resource, 0, up.resource, 0, K * 4); });
  RenderGraph g2;
  auto x2 = g2.import_buffer("X", K * 4, Usage::StorageRead, Usage::StorageRead);
  auto y2 = g2.import_buffer("Y", K * 4, Usage::StorageRead, Usage::StorageRead);
  g2.add_pass("compute_copy", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(x2, Usage::TransferSrc); b.write(y2, Usage::TransferDst); },
              [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); d.cmd()->CopyBufferRegion(d.buffer(y2).resource, 0, d.buffer(x2).resource, 0, K * 4); });
  RenderGraph g3;
  auto y3 = g3.import_buffer("Y", K * 4, Usage::StorageRead, Usage::StorageRead);
  g3.add_pass("readback", QueueType::Graphics, [&](PassBuilder& b) { b.read(y3, Usage::TransferSrc); b.side_effect(); },
              [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); d.cmd()->CopyBufferRegion(host.resource, 0, d.buffer(y3).resource, 0, K * 4); });
  auto p1 = g1.compile(), p2 = g2.compile(), p3 = g3.compile();
  bool compute_final = false;
  for (auto& t : p2.transitions) compute_final |= t.pass == kFinalPass && t.queue == QueueType::AsyncCompute;
  CHECK(compute_final);

  for (uint32_t f = 1; f <= 6; ++f) {
    uint32_t* u = static_cast<uint32_t*>(up.ptr);
    for (uint32_t k = 0; k < K; ++k) u[k] = k * 7 + f;
    run(be, g1, p1, [&] { be.bind_buffer(x1, X); });
    run(be, g2, p2, [&] { be.bind_buffer(x2, X); be.bind_buffer(y2, Y); });
    run(be, g3, p3, [&] { be.bind_buffer(y3, Y); });
    be.wait_idle();
    const uint32_t* out = static_cast<const uint32_t*>(host.ptr);
    for (uint32_t k = 0; k < K; ++k)
      if (out[k] != k * 7 + f) {
        std::fprintf(stderr, "frame %u: Y[%u] = %u, expected %u\n", f, k, out[k], k * 7 + f);
        std::exit(1);
      }
  }
  // explicit lifetime: a freed buffer is gone, double free is an error, and a replacement works in the same graphs
  {
    D3D12BufferRef tmp = be.create_device_buffer(K * 4);
    be.destroy_device_buffer(tmp);
    bool threw_free = false;
    try { be.destroy_device_buffer(tmp); } catch (const std::runtime_error&) { threw_free = true; }
    CHECK(threw_free);
    D3D12BufferRef X2 = be.create_device_buffer(K * 4), Y2 = be.create_device_buffer(K * 4);
    static_cast<uint32_t*>(up.ptr)[3] = 4242;
    run(be, g1, p1, [&] { be.bind_buffer(x1, X2); });
    run(be, g2, p2, [&] { be.bind_buffer(x2, X2); be.bind_buffer(y2, Y2); });
    run(be, g3, p3, [&] { be.bind_buffer(y3, Y2); });
    be.wait_idle();
    CHECK(static_cast<const uint32_t*>(host.ptr)[3] == 4242);
    be.destroy_device_buffer(X2);
    be.destroy_device_buffer(Y2);
  }
  // retire_device_buffer: gone for the caller at once, freed after the frames in flight (no GPU idle); double retire is an error
  {
    D3D12BufferRef tmp = be.create_device_buffer(K * 4);
    be.retire_device_buffer(tmp);
    bool threw_retire = false;
    try { be.retire_device_buffer(tmp); } catch (const std::runtime_error&) { threw_retire = true; }
    CHECK(threw_retire);
    for (int i = 0; i < 4; ++i) { run(be, g3, p3, [&] { be.bind_buffer(y3, Y); }); be.wait_idle(); }
  }
  // async compute may use imported buffers but not imported images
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
  const std::string path = "ignis_test_d3d12_pso.cache";
  bool have_pso = false;
  std::remove(path.c_str());
  {
    auto be = make(path);
    if (!be) return;
    if (!be->pipeline_cache_supported()) {
      std::puts("pipeline cache: ID3D12PipelineLibrary unavailable on this runtime, skipped");
      return;
    }
    CHECK(be->pipeline_cache_loaded_bytes() == 0);
    CHECK(be->pipeline_cache_size() > 0);
    try {  // with an HLSL compiler, store a real PSO so the next run can load it
      auto pso = D3D12Pipelines::compute(*be, L"ops", hlsl::kOps);
      have_pso = true;
      CHECK(be->pipeline_cache_hits() == 0);
    } catch (const std::runtime_error&) {}
  }  // shutdown writes the library
  std::vector<char> blob;
  {
    std::ifstream f(path, std::ios::binary);
    CHECK(bool(f));
    blob.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  CHECK(!blob.empty());
  {
    auto be = make(path);
    CHECK(be->pipeline_cache_loaded_bytes() == blob.size());
    if (have_pso) {  // served from the library, no compile of the pipeline state
      auto pso = D3D12Pipelines::compute(*be, L"ops", hlsl::kOps);
      CHECK(pso && be->pipeline_cache_hits() == 1);
    }
  }
  auto write = [&](const std::vector<char>& d) { std::ofstream f(path, std::ios::binary | std::ios::trunc); f.write(d.data(), std::streamsize(d.size())); };
  write(std::vector<char>(300, 'x'));  // garbage must be rejected by the runtime, leaving a working empty library
  {
    auto be = make(path);
    CHECK(be->pipeline_cache_supported() && be->pipeline_cache_loaded_bytes() == 0);
  }
  std::remove(path.c_str());
  std::puts("pipeline cache OK");
}

static void test_bindless(D3D12Backend& be) {
  if (!be.bindless_supported()) {
    std::puts("bindless: resource binding tier 3 unavailable, skipped");
    return;
  }
  CHECK(be.bindless_root_signature() != nullptr);
  D3D12BufferRef A = be.create_device_buffer(1024), B = be.create_device_buffer(1024);
  uint32_t a = be.bindless_add_buffer(A.resource, A.size), b = be.bindless_add_buffer(B.resource, B.size);
  CHECK(a != b);

  RenderGraph g;
  auto ga = g.import_buffer("A", A.size, Usage::StorageRead, Usage::StorageRead);
  auto hdr = g.create_image("hdr", {16, 16, Format::RGBA8_UNORM});
  g.add_pass("clear", QueueType::Graphics, [&](PassBuilder& p) { p.write(hdr, Usage::ColorTarget); },
             [&](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               const float col[4] = {1, 0, 0, 1};
               d.cmd()->ClearRenderTargetView(d.image(hdr).rtv, col, 0, nullptr);
             });
  // Records the bindless bind (heap switch, root signature, both tables, constants) into compute and graphics lists
  // without dispatching: no shader compiler is needed, and the runtime still validates the commands.
  g.add_pass("bind_compute", QueueType::AsyncCompute, [&](PassBuilder& p) { p.write(ga, Usage::StorageWrite); },
             [&](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               uint32_t k[5] = {a, b, a, 0, 256};
               d.bind_bindless_compute(k, 5);
             });
  g.add_pass("bind_gfx", QueueType::Graphics, [&](PassBuilder& p) { p.read(hdr, Usage::ShaderRead); p.side_effect(); },
             [&](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               uint32_t k[2] = {1, 2};
               d.bind_bindless_graphics(k, 2);
             });
  auto plan = g.compile();
  be.realize(g, plan);
  uint32_t tex = be.bindless_add_image(be.image(hdr).resource);
  CHECK(tex == 0);
  for (int f = 0; f < 4; ++f) run(be, g, plan, [&] { be.bind_buffer(ga, A); });
  be.wait_idle();

  be.bindless_remove_buffer(b);  // deferred: not reusable until frames in flight retire
  CHECK(be.bindless_add_buffer(B.resource, B.size) != b);
  for (int f = 0; f < 3; ++f) run(be, g, plan, [&] { be.bind_buffer(ga, A); });
  CHECK(be.bindless_add_buffer(B.resource, B.size) == b);
  CHECK(be.validation_messages() == 0);
  std::puts("bindless resources OK (dispatch needs HLSL: see have_shaders)");
}

int main() {
  D3D12BackendDesc desc;
  desc.validation = true;
  desc.width = 256;
  desc.height = 256;
  std::string err;
  auto be = D3D12Backend::create(desc, &err);
  if (!be) {
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  std::printf("adapter: %s, debug layer: %s\n", be->adapter_name(), be->validation_active() ? "active" : "not available");

  test_pipeline_cache();
  test_imported(*be);
  test_bindless(*be);

  // Wine's d3dcompiler_47 (vkd3d-shader) cannot compile these shaders (E_NOTIMPL), so under Wine the HLSL-dependent sections are skipped
  // and only shader-free paths (clears, copies, barriers, aliasing, queue sync) are exercised.
  bool have_shaders = true;
  try {
    D3D12Demo probe(*be);  // compiles every demo shader
  } catch (const std::exception& e) {
    std::printf("no HLSL compiler (%s): shader sections skipped\n", e.what());
    have_shaders = false;
  }

  // ---------------------------------------------------------------------------------------------------------
  // 1. Triangle + tonemap through the render graph; check pixels.
  // ---------------------------------------------------------------------------------------------------------
  if (have_shaders) {
    D3D12Demo demo(*be);
    for (int i = 0; i < 5; ++i) {  // frame-slot cycling, realize() caching, state tracking across frames
      CHECK(be->acquire());
      if (i == 4) be->request_readback();
      demo.render(*be);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    CHECK(be->read_back(px, w, h));
    CHECK(w == 256 && h == 256 && px.size() == size_t(w) * h * 4);
    auto at = [&](uint32_t x, uint32_t y) { return &px[(size_t(y) * w + x) * 4]; };
    const uint8_t* c = at(2, 2);
    CHECK(c[0] < 60 && c[1] < 60 && c[2] < 80 && c[3] == 255);   // clear colour through ACES + sRGB: dark
    const uint8_t* t = at(128, 140);
    CHECK(t[0] + t[1] + t[2] > 150);                              // triangle interior is bright
    const uint8_t* top = at(128, 70);
    CHECK(top[0] > top[1] && top[0] > top[2]);                    // red vertex on top
    const uint8_t* bl = at(60, 200);
    CHECK(bl[2] > bl[0] && bl[2] > bl[1]);                        // blue vertex bottom-left
    const auto& plan = demo.last_plan();
    CHECK(plan.order.size() == 2);
    CHECK(plan.transitions.size() == 4);
    CHECK(be->validation_messages() == 0);
  }

  if (!have_shaders) {
    // Shader-free path: graphics clears an image, the compute queue copies texel 0 into a buffer (cross-queue sync +
    // state transitions), the graphics queue copies it to a host buffer and clears the backbuffer.
    D3D12HostBuffer host = be->create_host_buffer(256);
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    auto hdr = g.create_image("hdr", {64, 64, Format::RGBA8_UNORM});
    auto P = g.create_buffer("P", 64 * 64 * 4);
    g.add_pass("gfx_clear", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); },
               [&](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 const float col[4] = {0.5f, 0.25f, 1.0f, 1.0f};
                 d.cmd()->ClearRenderTargetView(d.image(hdr).rtv, col, 0, nullptr);
               });
    g.add_pass("compute_copy", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(hdr, Usage::TransferSrc); b.write(P, Usage::TransferDst); },
               [&](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
                 dst.pResource = d.buffer(P).resource;
                 dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                 dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256};
                 src.pResource = d.image(hdr).resource;
                 src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                 d.cmd()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
               });
    g.add_pass("readback", QueueType::Graphics, [&](PassBuilder& b) { b.read(P, Usage::TransferSrc); b.write(bb, Usage::ColorTarget); b.side_effect(); },
               [&](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 d.cmd()->CopyBufferRegion(host.resource, 0, d.buffer(P).resource, 0, 256);
                 const float col[4] = {0, 0, 0, 1};
                 d.cmd()->ClearRenderTargetView(d.image(bb).rtv, col, 0, nullptr);
               });
    auto plan = g.compile();
    CHECK(!plan.async_overlap.empty() || plan.resource_queues[hdr.id] == 3);
    for (int i = 0; i < 6; ++i) {
      CHECK(be->acquire());
      be->bind_backbuffer(bb);
      std::memset(host.ptr, 0, host.size);
      g.execute(plan, *be);
      be->wait_idle();
      const uint8_t* px = static_cast<const uint8_t*>(host.ptr);
      if (px[0] != 128 || px[1] != 64 || px[2] != 255 || px[3] != 255) {
        std::fprintf(stderr, "frame %d: copied texel = %u %u %u %u\n", i, px[0], px[1], px[2], px[3]);
        return 1;
      }
    }
    auto st = be->stats();
    std::printf("submissions: %u, cross-queue waits: %u\n", st.submissions, st.cross_queue_waits);
    CHECK(st.cross_queue_waits >= 6);
    CHECK(be->validation_messages() == 0);
    std::puts("d3d12 OK (shader-free subset)");
    return 0;
  }

  // ---------------------------------------------------------------------------------------------------------
  // 2. Compute chain on the compute queue: A = gen, B = A*2, C = B+1; A and C alias. A graphics-written image is
  //    read by a compute pass (needs a transition a COMPUTE list cannot do => bounced through the graphics queue).
  // ---------------------------------------------------------------------------------------------------------
  D3D12ComputeOps ops(*be);
  D3D12HostBuffer host = be->create_host_buffer(N * 4);
  D3D12HostBuffer host2 = be->create_host_buffer(16);

  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  auto A = g.create_buffer("A", N * 4), B = g.create_buffer("B", N * 4), C = g.create_buffer("C", N * 4);
  auto P = g.create_buffer("probe", 16);
  auto hdr = g.create_image("hdr", {128, 128, Format::RGBA16_FLOAT});
  g.add_pass("gen", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(A, Usage::StorageWrite); },
             [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); ops.dispatch(d, 0, d.buffer(A), d.buffer(A), N); });
  g.add_pass("dbl", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(A, Usage::StorageRead); b.write(B, Usage::StorageWrite); },
             [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); ops.dispatch(d, 1, d.buffer(A), d.buffer(B), N); });
  g.add_pass("inc", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(B, Usage::StorageRead); b.write(C, Usage::StorageWrite); },
             [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); ops.dispatch(d, 2, d.buffer(B), d.buffer(C), N); });
  g.add_pass("gfx_clear", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); },
             [&](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               D3D12ImageRef img = d.image(hdr);
               auto* cl = d.cmd();
               const float col[4] = {0.5f, 0.25f, 0.125f, 1.0f};
               cl->ClearRenderTargetView(img.rtv, col, 0, nullptr);
             });
  g.add_pass("probe", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.write(P, Usage::StorageWrite); },
             [&](PassContext& c) { auto& d = static_cast<D3D12Backend&>(c.backend); ops.probe(d, d.image(hdr), d.buffer(P)); });
  g.add_pass("readback", QueueType::Graphics,
             [&](PassBuilder& b) { b.read(C, Usage::TransferSrc); b.read(P, Usage::TransferSrc); b.write(bb, Usage::ColorTarget); b.side_effect(); },
             [&](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               auto* cl = d.cmd();
               cl->CopyBufferRegion(host.resource, 0, d.buffer(C).resource, 0, N * 4);
               cl->CopyBufferRegion(host2.resource, 0, d.buffer(P).resource, 0, 16);
               D3D12ImageRef bbi = d.image(bb);
               const float col[4] = {0, 0, 0, 1};
               cl->ClearRenderTargetView(bbi.rtv, col, 0, nullptr);
             });

  auto plan = g.compile();
  CHECK(plan.resource_slot[A.id] == plan.resource_slot[C.id]);   // same queue, A dead before C
  CHECK(plan.resource_slot[A.id] != plan.resource_slot[B.id]);
  CHECK(plan.aliased_bytes < plan.naive_bytes);
  CHECK(!plan.async_overlap.empty());
  CHECK(plan.resource_queues[hdr.id] == 3);                      // gfx writes, compute reads

  for (int i = 0; i < 6; ++i) {
    CHECK(be->acquire());
    be->bind_backbuffer(bb);
    std::memset(host.ptr, 0, host.size);
    std::memset(host2.ptr, 0, host2.size);
    g.execute(plan, *be);
    be->wait_idle();
    const uint32_t* out = static_cast<const uint32_t*>(host.ptr);
    for (uint32_t k = 0; k < N; ++k) {
      if (out[k] != (k * 3 + 7) * 2 + 1) {
        std::fprintf(stderr, "frame %d: out[%u] = %u, expected %u\n", i, k, out[k], (k * 3 + 7) * 2 + 1);
        return 1;
      }
    }
    float red;
    std::memcpy(&red, host2.ptr, 4);
    if (red != 0.5f) {
      std::fprintf(stderr, "frame %d: compute read %f from the graphics-written image, expected 0.5\n", i, red);
      return 1;
    }
  }
  auto st = be->stats();
  std::printf("submissions: %u, cross-queue waits: %u\n", st.submissions, st.cross_queue_waits);
  CHECK(st.cross_queue_waits >= 6);
  CHECK(be->validation_messages() == 0);

  // ---------------------------------------------------------------------------------------------------------
  // 3. GPU particles: sim on the compute queue vs on the graphics queue must give identical images.
  // ---------------------------------------------------------------------------------------------------------
  auto render_demo = [&](bool async) {
    D3D12Demo demo(*be, D3D12DemoOptions{true, async});
    std::vector<uint8_t> px;
    for (int i = 0; i < 4; ++i) {
      CHECK(be->acquire());
      if (i == 3) be->request_readback();
      demo.render(*be, 7);
    }
    uint32_t w, h;
    CHECK(be->read_back(px, w, h));
    return px;
  };
  auto img_async = render_demo(true);
  auto img_gfx = render_demo(false);
  CHECK(img_async.size() == img_gfx.size());
  CHECK(std::memcmp(img_async.data(), img_gfx.data(), img_async.size()) == 0);
  size_t lit = 0;
  for (size_t i = 0; i < img_async.size(); i += 4) lit += (img_async[i] + img_async[i + 1] + img_async[i + 2]) > 90;
  CHECK(lit > 300);
  CHECK(be->validation_messages() == 0);
  std::puts("d3d12 OK");
}
