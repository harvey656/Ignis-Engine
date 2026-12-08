// The audio DSP graph. Nodes (input, gain, pan, filter, delay, reverb, compressor, limiter, meter, ...) are connected by edges (with a gain, and
// optionally into a node's side-chain port); a node named "master" is the output. The control thread edits the graph and calls compile(), which
// publishes an immutable execution plan; the audio thread adopts it at the next block boundary. Node objects (and so reverb tails, filter state)
// survive recompiles. Parameters are atomic and smoothed, so they can be changed from any thread at any time.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "audio/audio.h"

namespace ignis::audio {

struct ParamDef {
  const char* name;
  float def, min, max;
};

class Node {
public:
  Node(std::string type, std::vector<ParamDef> defs, uint32_t channels);
  virtual ~Node() = default;
  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;

  const std::string& type() const { return type_; }
  uint32_t channels() const { return channels_; }  // channels of the node's input (and, for most nodes, its output)
  virtual uint32_t out_channels() const { return channels_; }
  const std::vector<ParamDef>& param_defs() const { return defs_; }
  int param_index(const std::string& name) const;
  bool set_param(const std::string& name, float v);   // clamps to the parameter's range; false: no such parameter
  bool set_param(int index, float v);
  float param(const std::string& name) const;         // the target value (0 for an unknown name)
  virtual void prepare(float sample_rate) { sr_ = sample_rate; }
  // `in` is the sum of all incoming edges adapted to channels(); `side` is the sum of the side-chain edges (nullptr: none connected).
  virtual void process(const Block& in, const Block* side, Block& out) = 0;
  virtual bool uses_side() const { return false; }
  virtual void reset() {}  // clears effect memory (tails)

protected:
  Param& p(int i) { return params_[size_t(i)]; }
  float sr_ = 48000.f;

private:
  std::string type_;
  std::vector<ParamDef> defs_;
  std::vector<Param> params_;
  uint32_t channels_;
};

// Fed from outside the graph (the voice system writes into `ext` each block); passes it on, summed with whatever is connected to it.
class InputNode : public Node {
public:
  explicit InputNode(uint32_t channels);
  void process(const Block& in, const Block*, Block& out) override;
  Block ext;  // audio thread only: cleared by the graph at the start of each block, filled by the voices
};

// Level meter (passthrough). Read from any thread.
class MeterNode : public Node {
public:
  explicit MeterNode(uint32_t channels);
  void process(const Block& in, const Block*, Block& out) override;
  float peak(uint32_t ch) const { return peak_[ch < kMaxChannels ? ch : 0].load(std::memory_order_relaxed); }  // linear, of the last block
  float rms() const { return rms_.load(std::memory_order_relaxed); }  // linear, over all channels, last block
  float hold_peak(uint32_t ch) const { return hold_[ch < kMaxChannels ? ch : 0].load(std::memory_order_relaxed); }  // largest peak since reset_hold()
  void reset_hold();
private:
  std::atomic<float> peak_[kMaxChannels], hold_[kMaxChannels], rms_{0.f};
};

// Types: input, gain, pan, filter, delay, reverb, compressor, limiter, meter. nullptr for an unknown type.
std::unique_ptr<Node> make_node(const std::string& type, uint32_t channels);
std::vector<std::string> node_types();

class Graph {
public:
  explicit Graph(float sample_rate = 48000.f);
  ~Graph();
  Graph(const Graph&) = delete;
  Graph& operator=(const Graph&) = delete;

  float sample_rate() const { return sr_; }

  // ---- control thread ----
  // Returns the node id (>= 0), or -1 with *err set (duplicate name, unknown type, bad channel count).
  int add_node(const std::string& name, const std::string& type, uint32_t channels = 2, std::string* err = nullptr);
  bool remove_node(int id);                       // drops its edges too
  bool connect(int from, int to, float gain = 1.f, bool sidechain = false);  // false: unknown node, duplicate, or `to` has no side-chain port
  bool disconnect(int from, int to, bool sidechain = false);
  bool set_edge_gain(int from, int to, float gain, bool sidechain = false);  // live (no recompile needed)
  int find(const std::string& name) const;       // -1: none
  Node* node(int id) const;
  std::shared_ptr<Node> node_shared(int id) const;  // keeps a node alive (voices hold their bus inputs this way)
  std::string name_of(int id) const;
  std::vector<int> ids() const;
  struct EdgeInfo { int from, to; float gain; bool side; };
  std::vector<EdgeInfo> edges() const;
  // Topologically sorts, culls what cannot reach "master", allocates the blocks and publishes the plan. False (graph unchanged): no "master", a cycle,
  // or a side-chain edge into a node without one; *err says which.
  bool compile(std::string* err = nullptr);
  uint32_t compiled_generation() const { return gen_; }

  // ---- audio thread ----
  // Processes one block into `out` (the master node's channel count).
  // begin_block() adopts a newly compiled plan and clears the input nodes; the caller (voices) then fills input(id)->ext; process_block() runs the nodes.
  void begin_block();
  bool process_block(Block& out);  // false when nothing is compiled (out is cleared)
  bool render_block(Block& out) { begin_block(); return process_block(out); }
  InputNode* input(int id) const;  // the InputNode behind an id (nullptr if it is not one)

private:
  struct Plan;
  struct Impl;
  float sr_;
  uint32_t gen_ = 0;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ignis::audio
