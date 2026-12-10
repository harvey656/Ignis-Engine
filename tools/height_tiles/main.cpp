// ignis_height_tiles: cuts a heightfield into an IHTL tile file for Terrain::height_tiles (see docs/STREAMING.md).
//   ignis_height_tiles --noise N --out file.iht [--cell M] [--seed S] [--frequency F] [--amplitude A] [--octaves O] [--offset H] [--tile CELLS] [--coarse STEP]
//   ignis_height_tiles --r16 heights.r16 W H --out file.iht [--cell M] [--scale S] [--base B] [--tile CELLS] [--coarse STEP]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "terrain/height_tiles.h"
#include "terrain/heightfield.h"
using namespace ignis::terrain;

int main(int argc, char** argv) {
  std::string out, r16;
  uint32_t n = 0, w = 0, h = 0, tile = 64, coarse = 8;
  float cell = 1.f, scale = 100.f, base = 0.f;
  NoiseParams np;
  for (int i = 1; i < argc; ++i) {
    auto arg = [&](const char* name) { return !std::strcmp(argv[i], name) && i + 1 < argc; };
    if (arg("--noise")) n = uint32_t(std::atoi(argv[++i]));
    else if (arg("--out")) out = argv[++i];
    else if (arg("--cell")) cell = float(std::atof(argv[++i]));
    else if (arg("--seed")) np.seed = uint32_t(std::atoi(argv[++i]));
    else if (arg("--frequency")) np.frequency = float(std::atof(argv[++i]));
    else if (arg("--amplitude")) np.amplitude = float(std::atof(argv[++i]));
    else if (arg("--octaves")) np.octaves = uint32_t(std::atoi(argv[++i]));
    else if (arg("--offset")) np.offset = float(std::atof(argv[++i]));
    else if (arg("--tile")) tile = uint32_t(std::atoi(argv[++i]));
    else if (arg("--coarse")) coarse = uint32_t(std::atoi(argv[++i]));
    else if (arg("--scale")) scale = float(std::atof(argv[++i]));
    else if (arg("--base")) base = float(std::atof(argv[++i]));
    else if (!std::strcmp(argv[i], "--r16") && i + 3 < argc) { r16 = argv[++i]; w = uint32_t(std::atoi(argv[++i])); h = uint32_t(std::atoi(argv[++i])); }
    else { std::fprintf(stderr, "unknown or incomplete option: %s\n", argv[i]); return 2; }
  }
  if (out.empty() || (!n && r16.empty())) { std::fprintf(stderr, "usage: ignis_height_tiles (--noise N | --r16 file W H) --out file.iht [options]\n"); return 2; }
  Heightfield hf;
  if (n) {
    hf = make_noise_heightfield(n, n, cell, np);
  } else {
    std::ifstream f(r16, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (w < 2 || h < 2 || bytes.size() != size_t(w) * h * 2) { std::fprintf(stderr, "%s: expected %ux%u 16-bit samples\n", r16.c_str(), w, h); return 1; }
    std::vector<uint16_t> v(size_t(w) * h);
    std::memcpy(v.data(), bytes.data(), bytes.size());
    hf = from_u16(v.data(), w, h, cell, scale, base);
  }
  std::string err;
  if (!write_height_tiles(hf, out, tile, coarse, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
  std::printf("%s: %ux%u samples, %u cells per tile, coarse step %u\n", out.c_str(), hf.width(), hf.height(), tile, coarse);
  return 0;
}
