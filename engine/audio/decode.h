// Audio file decoding to 32-bit float: WAV (PCM, float, ADPCM), OGG Vorbis, FLAC and MP3. Decoders stream: read() returns the next frames and
// seek() jumps (for loops); a file decoder never loads the whole file. All of this runs off the audio thread (loading, the streaming thread).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ignis::audio {

struct PcmFormat {
  uint32_t channels = 0;
  uint32_t sample_rate = 0;
  uint64_t frames = 0;  // total length in frames
};

class Decoder {
public:
  virtual ~Decoder() = default;
  const PcmFormat& format() const { return fmt_; }
  // Reads up to `frames` interleaved frames; returns how many were produced (0 at the end).
  virtual uint64_t read(float* out, uint64_t frames) = 0;
  virtual bool seek(uint64_t frame) = 0;

protected:
  PcmFormat fmt_;
};

// Format is detected from the content (not the extension). nullptr + *err when the file is missing, unreadable or not one of the formats.
std::unique_ptr<Decoder> open_decoder_file(const std::string& path, std::string* err = nullptr);
// The bytes must stay alive (and unmodified) while the decoder is in use.
std::unique_ptr<Decoder> open_decoder_memory(const uint8_t* data, size_t size, std::string* err = nullptr);

// Decodes a whole file. Fails over `max_frames` (0 = no limit).
struct DecodedAudio {
  PcmFormat fmt;
  std::vector<float> samples;  // interleaved
};
bool decode_file(const std::string& path, DecodedAudio* out, std::string* err = nullptr, uint64_t max_frames = 0);

// RIFF/WAVE writer (16-bit PCM or 32-bit float) for offline renders, tests and `--audio-out`.
bool write_wav(const std::string& path, const float* interleaved, uint64_t frames, uint32_t channels, uint32_t sample_rate, bool float32 = false, std::string* err = nullptr);

}  // namespace ignis::audio
