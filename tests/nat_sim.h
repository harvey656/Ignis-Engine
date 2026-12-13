// A simulated NAT box for tests: hosts on a private network reach the (simulated) internet through it, with the usual filtering behaviours.
#pragma once
#include <deque>
#include <memory>
#include <set>
#include <vector>

#include "net/link.h"

namespace ignis::net {

enum class NatKind { Open, FullCone, PortRestricted, Symmetric };

class NatBox {
 public:
  NatBox(SimNetwork& net, NatKind kind, uint16_t first_public_port) : net_(net), kind_(kind), next_port_(first_public_port) {}
  bool block_inbound = false;   // the direct paths die: nothing gets in any more except from `keep` (the relay server)
  Address keep;

  // A host on the private side. With NatKind::Open the host just sits on the public network.
  Link* attach(uint16_t port) {
    if (kind_ == NatKind::Open) return net_.create(port);
    inside_.push_back(std::make_unique<Inside>(this, Address{0xC0A80100u + uint32_t(inside_.size()) + 2, port}));
    return inside_.back().get();
  }

 private:
  class Inside;
  struct Mapping { Inside* owner; Link* pub; Address dest; std::set<Address> sent_to; };
  class Inside : public Link {
   public:
    Inside(NatBox* box, Address a) : box_(box), addr_(a) {}
    bool send(const Address& to, const uint8_t* data, size_t size) override { return box_->out(this, to, data, size); }
    bool receive(Datagram* out) override {
      box_->pump();
      if (queue_.empty()) return false;
      *out = std::move(queue_.front());
      queue_.pop_front();
      return true;
    }
    Address local() const override { return addr_; }
    std::deque<Datagram> queue_;
    NatBox* box_;
    Address addr_;
  };
  friend class Inside;

  Mapping* mapping(Inside* in, const Address& dest) {
    for (auto& m : maps_)
      if (m->owner == in && (kind_ != NatKind::Symmetric || m->dest == dest)) return m.get();
    auto m = std::make_unique<Mapping>();
    m->owner = in;
    m->pub = net_.create(next_port_++);
    m->dest = dest;
    maps_.push_back(std::move(m));
    return maps_.back().get();
  }
  bool out(Inside* in, const Address& to, const uint8_t* data, size_t size) {
    Mapping* m = mapping(in, to);
    m->sent_to.insert(to);
    return m->pub->send(to, data, size);
  }
  void pump() {
    for (auto& m : maps_) {
      Datagram d;
      while (m->pub->receive(&d)) {
        if (block_inbound && d.from != keep) continue;
        bool ok = false;
        switch (kind_) {
          case NatKind::FullCone: ok = true; break;
          case NatKind::PortRestricted: ok = m->sent_to.count(d.from) > 0; break;
          case NatKind::Symmetric: ok = d.from == m->dest; break;
          default: break;
        }
        if (ok) m->owner->queue_.push_back(std::move(d));
      }
    }
  }
  SimNetwork& net_;
  NatKind kind_;
  uint16_t next_port_;
  std::vector<std::unique_ptr<Inside>> inside_;
  std::vector<std::unique_ptr<Mapping>> maps_;
};

}  // namespace ignis::net
