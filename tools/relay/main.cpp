// ignis_relay: the rendezvous and relay server for NAT traversal (docs/NETWORKING.md). Run it on a machine with a public UDP port.
//   ignis_relay [--port 47778] [--max-kbps 256] [--timeout 30]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <thread>

#include "net/nat.h"

using namespace ignis::net;

static volatile std::sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }

int main(int argc, char** argv) {
  uint16_t port = 47778;
  RelayConfig cfg;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&](double def) { return i + 1 < argc ? std::atof(argv[++i]) : def; };
    if (a == "--version") { std::printf("ignis_relay %s\n", IGNIS_VERSION); return 0; }
    else if (a == "--port") port = uint16_t(next(port));
    else if (a == "--max-kbps") cfg.max_bytes_per_second = next(256) * 1024.0;
    else if (a == "--timeout") cfg.peer_timeout = next(30);
    else { std::fprintf(stderr, "usage: ignis_relay [--port N] [--max-kbps N] [--timeout SECONDS] [--version]\n"); return a == "--help" ? 0 : 2; }
  }
  UdpLink link(port, false);
  if (!link.valid()) { std::fprintf(stderr, "ignis_relay: cannot bind UDP port %u\n", unsigned(port)); return 1; }
  RelayServer server(&link, cfg);
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  std::printf("ignis_relay: listening on UDP %u\n", unsigned(port));
  std::fflush(stdout);
  const auto start = std::chrono::steady_clock::now();
  double next_report = 30;
  while (!g_stop) {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    server.update(now);
    if (now >= next_report) {
      next_report = now + 30;
      std::printf("ignis_relay: %zu clients, %llu introductions, %llu relayed packets (%llu bytes), %llu dropped\n", server.clients(), (unsigned long long)server.introductions(),
                  (unsigned long long)server.relayed_packets(), (unsigned long long)server.relayed_bytes(), (unsigned long long)server.dropped_packets());
      std::fflush(stdout);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::puts("ignis_relay: stopped");
  return 0;
}
