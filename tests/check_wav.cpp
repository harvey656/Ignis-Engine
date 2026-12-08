// check_wav FILE.wav [--min-seconds S] [--min-peak-db DB] [--max-peak-db DB] [--onsets N]
// Verifies a rendered audio file: duration, peak level and the number of sound onsets (a 20 ms block more than 3.5 dB above the level of the preceding
// 200 ms, at least 100 ms apart). Used to check what `ignis_run --audio-out` produced.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "audio/decode.h"

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: check_wav FILE [--min-seconds S] [--min-peak-db DB] [--max-peak-db DB] [--onsets N]\n"); return 2; }
  double min_s = 0, min_peak = -1e9, max_peak = 1e9;
  int onsets_wanted = -1;
  for (int i = 2; i + 1 < argc; i += 2) {
    if (!std::strcmp(argv[i], "--min-seconds")) min_s = std::atof(argv[i + 1]);
    else if (!std::strcmp(argv[i], "--min-peak-db")) min_peak = std::atof(argv[i + 1]);
    else if (!std::strcmp(argv[i], "--max-peak-db")) max_peak = std::atof(argv[i + 1]);
    else if (!std::strcmp(argv[i], "--onsets")) onsets_wanted = std::atoi(argv[i + 1]);
    else { std::fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
  }
  ignis::audio::DecodedAudio a;
  std::string err;
  if (!ignis::audio::decode_file(argv[1], &a, &err)) { std::fprintf(stderr, "check_wav: %s\n", err.c_str()); return 1; }
  const uint32_t ch = a.fmt.channels;
  const double sr = a.fmt.sample_rate, seconds = double(a.fmt.frames) / sr;
  float peak = 0.f;
  for (float v : a.samples) peak = std::max(peak, std::fabs(v));
  const double peak_db = peak > 1e-9f ? 20.0 * std::log10(double(peak)) : -200.0;
  const size_t blk = size_t(sr * 0.02);
  std::vector<double> level;
  for (size_t f = 0; f + blk <= a.fmt.frames; f += blk) {
    double s = 0;
    for (size_t i = f; i < f + blk; ++i) for (uint32_t c = 0; c < ch; ++c) s += double(a.samples[i * ch + c]) * a.samples[i * ch + c];
    level.push_back(std::sqrt(s / double(blk * ch)));
  }
  int onsets = 0;
  long last = -100;
  for (size_t i = 10; i < level.size(); ++i) {
    double ref = 0;
    for (size_t k = i - 10; k < i; ++k) ref += level[k];
    ref = ref / 10.0 + 1e-6;
    if (level[i] > ref * 1.5 && long(i) - last >= 5) { ++onsets; last = long(i); }
  }
  std::printf("%s: %.2f s, %u ch, peak %.1f dBFS, %d onsets\n", argv[1], seconds, ch, peak_db, onsets);
  bool ok = seconds >= min_s && peak_db >= min_peak && peak_db <= max_peak && (onsets_wanted < 0 || onsets >= onsets_wanted);
  if (!ok) std::fprintf(stderr, "check_wav: FAILED (wanted >= %.2f s, peak %.1f..%.1f dBFS, >= %d onsets)\n", min_s, min_peak, max_peak, onsets_wanted);
  return ok ? 0 : 1;
}
