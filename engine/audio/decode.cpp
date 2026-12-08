#include "audio/decode.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO_WIDE
#include "dr_wav.h"
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
extern "C" {
#include "stb_vorbis.c"  // declarations only: the implementation is compiled as C in vorbis_impl.c
}

namespace ignis::audio {

namespace {

enum class Kind { Wav, Ogg, Flac, Mp3, Unknown };

Kind sniff(const uint8_t* d, size_t n) {
  if (n >= 12 && !std::memcmp(d, "RIFF", 4) && !std::memcmp(d + 8, "WAVE", 4)) return Kind::Wav;
  if (n >= 4 && !std::memcmp(d, "OggS", 4)) return Kind::Ogg;
  if (n >= 4 && !std::memcmp(d, "fLaC", 4)) return Kind::Flac;
  if (n >= 3 && !std::memcmp(d, "ID3", 3)) return Kind::Mp3;
  if (n >= 2 && d[0] == 0xFF && (d[1] & 0xE0) == 0xE0) return Kind::Mp3;
  return Kind::Unknown;
}

class WavDecoder : public Decoder {
public:
  bool open_file(const std::string& path) { return drwav_init_file(&w_, path.c_str(), nullptr) && setup(); }
  bool open_memory(const uint8_t* d, size_t n) { return drwav_init_memory(&w_, d, n, nullptr) && setup(); }
  ~WavDecoder() override { if (ok_) drwav_uninit(&w_); }
  uint64_t read(float* out, uint64_t frames) override { return drwav_read_pcm_frames_f32(&w_, frames, out); }
  bool seek(uint64_t f) override { return drwav_seek_to_pcm_frame(&w_, f) == DRWAV_TRUE; }
private:
  bool setup() {
    ok_ = true;
    fmt_.channels = w_.channels;
    fmt_.sample_rate = w_.sampleRate;
    fmt_.frames = w_.totalPCMFrameCount;
    return true;
  }
  drwav w_{};
  bool ok_ = false;
};

class FlacDecoder : public Decoder {
public:
  bool open_file(const std::string& path) { f_ = drflac_open_file(path.c_str(), nullptr); return setup(); }
  bool open_memory(const uint8_t* d, size_t n) { f_ = drflac_open_memory(d, n, nullptr); return setup(); }
  ~FlacDecoder() override { if (f_) drflac_close(f_); }
  uint64_t read(float* out, uint64_t frames) override { return drflac_read_pcm_frames_f32(f_, frames, out); }
  bool seek(uint64_t f) override { return drflac_seek_to_pcm_frame(f_, f) == DRFLAC_TRUE; }
private:
  bool setup() {
    if (!f_) return false;
    fmt_.channels = f_->channels;
    fmt_.sample_rate = f_->sampleRate;
    fmt_.frames = f_->totalPCMFrameCount;
    return true;
  }
  drflac* f_ = nullptr;
};

class Mp3Decoder : public Decoder {
public:
  bool open_file(const std::string& path) { return drmp3_init_file(&m_, path.c_str(), nullptr) && setup(); }
  bool open_memory(const uint8_t* d, size_t n) { return drmp3_init_memory(&m_, d, n, nullptr) && setup(); }
  ~Mp3Decoder() override { if (ok_) drmp3_uninit(&m_); }
  uint64_t read(float* out, uint64_t frames) override { return drmp3_read_pcm_frames_f32(&m_, frames, out); }
  bool seek(uint64_t f) override { return drmp3_seek_to_pcm_frame(&m_, f) == DRMP3_TRUE; }
private:
  bool setup() {
    ok_ = true;
    fmt_.channels = m_.channels;
    fmt_.sample_rate = m_.sampleRate;
    fmt_.frames = drmp3_get_pcm_frame_count(&m_);
    drmp3_seek_to_pcm_frame(&m_, 0);
    return fmt_.channels > 0 && fmt_.sample_rate > 0;
  }
  drmp3 m_{};
  bool ok_ = false;
};

class OggDecoder : public Decoder {
public:
  bool open_file(const std::string& path) { int e = 0; v_ = stb_vorbis_open_filename(path.c_str(), &e, nullptr); return setup(); }
  bool open_memory(const uint8_t* d, size_t n) { int e = 0; v_ = stb_vorbis_open_memory(d, int(n), &e, nullptr); return setup(); }
  ~OggDecoder() override { if (v_) stb_vorbis_close(v_); }
  uint64_t read(float* out, uint64_t frames) override {
    const int ch = int(fmt_.channels);
    uint64_t done = 0;
    while (done < frames) {
      const int want = int(std::min<uint64_t>(frames - done, 4096));
      const int got = stb_vorbis_get_samples_float_interleaved(v_, ch, out + done * fmt_.channels, want * ch);
      if (got <= 0) break;
      done += uint64_t(got);
    }
    return done;
  }
  bool seek(uint64_t f) override { return stb_vorbis_seek(v_, unsigned(f)) != 0; }
private:
  bool setup() {
    if (!v_) return false;
    const stb_vorbis_info i = stb_vorbis_get_info(v_);
    fmt_.channels = unsigned(i.channels);
    fmt_.sample_rate = i.sample_rate;
    fmt_.frames = stb_vorbis_stream_length_in_samples(v_);
    return fmt_.channels > 0;
  }
  stb_vorbis* v_ = nullptr;
};

template <class D>
std::unique_ptr<Decoder> make_file(const std::string& path) {
  auto d = std::make_unique<D>();
  if (!d->open_file(path)) return nullptr;
  return d;
}
template <class D>
std::unique_ptr<Decoder> make_mem(const uint8_t* data, size_t n) {
  auto d = std::make_unique<D>();
  if (!d->open_memory(data, n)) return nullptr;
  return d;
}

}  // namespace

std::unique_ptr<Decoder> open_decoder_file(const std::string& path, std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return std::unique_ptr<Decoder>(); };
  uint8_t head[16] = {};
  size_t n = 0;
  {
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) return fail("cannot open " + path);
    f.read(reinterpret_cast<char*>(head), sizeof head);
    n = size_t(f.gcount());
  }
  std::unique_ptr<Decoder> d;
  switch (sniff(head, n)) {
    case Kind::Wav: d = make_file<WavDecoder>(path); break;
    case Kind::Ogg: d = make_file<OggDecoder>(path); break;
    case Kind::Flac: d = make_file<FlacDecoder>(path); break;
    case Kind::Mp3: d = make_file<Mp3Decoder>(path); break;
    case Kind::Unknown: return fail(path + ": not a WAV, OGG, FLAC or MP3 file");
  }
  if (!d) return fail(path + ": the file is damaged or uses an unsupported variant of its format");
  if (d->format().channels == 0 || d->format().channels > 8 || d->format().sample_rate == 0) return fail(path + ": unsupported channel count or sample rate");
  return d;
}

std::unique_ptr<Decoder> open_decoder_memory(const uint8_t* data, size_t size, std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return std::unique_ptr<Decoder>(); };
  std::unique_ptr<Decoder> d;
  switch (sniff(data, size)) {
    case Kind::Wav: d = make_mem<WavDecoder>(data, size); break;
    case Kind::Ogg: d = make_mem<OggDecoder>(data, size); break;
    case Kind::Flac: d = make_mem<FlacDecoder>(data, size); break;
    case Kind::Mp3: d = make_mem<Mp3Decoder>(data, size); break;
    case Kind::Unknown: return fail("not a WAV, OGG, FLAC or MP3 stream");
  }
  if (!d) return fail("the stream is damaged or uses an unsupported variant of its format");
  if (d->format().channels == 0 || d->format().channels > 8 || d->format().sample_rate == 0) return fail("unsupported channel count or sample rate");
  return d;
}

bool decode_file(const std::string& path, DecodedAudio* out, std::string* err, uint64_t max_frames) {
  auto d = open_decoder_file(path, err);
  if (!d) return false;
  out->fmt = d->format();
  if (max_frames && out->fmt.frames > max_frames) { if (err) *err = path + ": longer than the allowed " + std::to_string(max_frames) + " frames"; return false; }
  out->samples.clear();
  out->samples.reserve(size_t(out->fmt.frames * out->fmt.channels));
  std::vector<float> tmp(4096 * out->fmt.channels);
  for (;;) {
    const uint64_t got = d->read(tmp.data(), 4096);
    if (got == 0) break;
    out->samples.insert(out->samples.end(), tmp.begin(), tmp.begin() + std::ptrdiff_t(got * out->fmt.channels));
    if (max_frames && out->samples.size() / out->fmt.channels > max_frames) { if (err) *err = path + ": longer than the allowed length"; return false; }
  }
  out->fmt.frames = out->samples.size() / out->fmt.channels;  // the decoded length is the truth (MP3 / Vorbis headers can be approximate)
  return true;
}

bool write_wav(const std::string& path, const float* in, uint64_t frames, uint32_t channels, uint32_t sample_rate, bool float32, std::string* err) {
  std::ofstream f(std::filesystem::path(path), std::ios::binary);
  if (!f) { if (err) *err = "cannot write " + path; return false; }
  const uint32_t bytes = float32 ? 4 : 2, data = uint32_t(frames * channels * bytes);
  auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
  auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
  f.write("RIFF", 4); u32(36 + data); f.write("WAVE", 4);
  f.write("fmt ", 4); u32(16); u16(float32 ? 3 : 1); u16(uint16_t(channels)); u32(sample_rate); u32(sample_rate * channels * bytes); u16(uint16_t(channels * bytes)); u16(uint16_t(bytes * 8));
  f.write("data", 4); u32(data);
  if (float32) {
    f.write(reinterpret_cast<const char*>(in), std::streamsize(data));
  } else {
    std::vector<int16_t> pcm(size_t(frames * channels));
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = int16_t(std::lround(std::clamp(in[i] * 32768.f, -32768.f, 32767.f)));
    f.write(reinterpret_cast<const char*>(pcm.data()), std::streamsize(data));
  }
  if (!f) { if (err) *err = "write failed: " + path; return false; }
  return true;
}

}  // namespace ignis::audio
