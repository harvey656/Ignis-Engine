// The Network panel: multiplayer test settings (virtual clients, simulated latency / jitter / loss, UDP hosting) and, while the scene plays as a server, the traffic of the
// server and of every virtual client with how far each client's copy is from the server's (docs/NETWORKING.md).
#include <cstdio>

#include "editor_ui.h"

namespace ignis::editor {

void EditorUi::net_panel() {
  ImGui::Begin(panel_id("Network").c_str());
  ImGui::Checkbox("Multiplayer test when playing", &net_enabled_);
  ImGui::SameLine();
  ImGui::TextDisabled("(Simulate > Multiplayer test)");
  const bool running = netplay_ != nullptr;
  if (!running) {
    ImGui::BeginDisabled(doc_.simulating());
    ImGui::Checkbox("Host on a UDP port (for ignis_run --connect)", &net_cfg_.host_udp);
    if (net_cfg_.host_udp) {
      int port = net_cfg_.port;
      if (ImGui::InputInt("Port", &port)) net_cfg_.port = uint16_t(std::clamp(port, 0, 65535));
    } else {
      ImGui::SliderInt("Virtual clients", &net_cfg_.clients, 0, 8);
    }
    float lat = float(net_cfg_.latency_ms), jit = float(net_cfg_.jitter_ms), loss = float(net_cfg_.loss_percent);
    if (!net_cfg_.host_udp) {
      if (ImGui::SliderFloat("Latency (ms, one way)", &lat, 0.f, 400.f)) net_cfg_.latency_ms = lat;
      if (ImGui::SliderFloat("Jitter (ms)", &jit, 0.f, 150.f)) net_cfg_.jitter_ms = jit;
      if (ImGui::SliderFloat("Packet loss (%)", &loss, 0.f, 50.f)) net_cfg_.loss_percent = loss;
    }
    char rules[256];
    std::snprintf(rules, sizeof rules, "%s", net_cfg_.rules_file.c_str());
    if (ImGui::InputTextWithHint("Rules file", "net.json next to the project, else Transform only", rules, sizeof rules)) net_cfg_.rules_file = rules;
    ImGui::EndDisabled();
    if (!net_error_.empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s", net_error_.c_str());
    ImGui::TextDisabled("Play the scene to start the server. Entities with a NetIdentity component are replicated;");
    ImGui::TextDisabled("a script sees net_mode() == Server and gets ClientConnected events for the virtual clients.");
    ImGui::End();
    return;
  }

  NetPlay& np = *netplay_;
  const net::SessionStats ss = np.server_stats();
  if (np.config().host_udp) ImGui::Text("Hosting on UDP port %u: %u clients, %u entities", unsigned(np.server().local_address().port), ss.clients, ss.entities);
  else ImGui::Text("Server: %u clients, %u entities, %llu snapshots sent", ss.clients, ss.entities, (unsigned long long)ss.snapshots);
  ImGui::Text("Out %.1f kB/s   in %.1f kB/s", ss.bytes_out_per_second / 1024.0, ss.bytes_in_per_second / 1024.0);
  if (!np.bandwidth_history().empty()) {
    std::vector<float> h(np.bandwidth_history().begin(), np.bandwidth_history().end());
    ImGui::PlotLines("##bw", h.data(), int(h.size()), 0, "server bytes / s", 0.f, FLT_MAX, ImVec2(ImGui::GetContentRegionAvail().x, 50));
  }
  if (!np.config().host_udp) {
    float lat = float(np.config().latency_ms), jit = float(np.config().jitter_ms), loss = float(np.config().loss_percent);
    bool changed = ImGui::SliderFloat("Latency (ms, one way)", &lat, 0.f, 400.f);
    changed |= ImGui::SliderFloat("Jitter (ms)", &jit, 0.f, 150.f);
    changed |= ImGui::SliderFloat("Packet loss (%)", &loss, 0.f, 50.f);
    if (changed) np.set_conditions(lat, jit, loss);
    if (ImGui::BeginTable("##clients", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
      ImGui::TableSetupColumn("Client");
      ImGui::TableSetupColumn("Entities");
      ImGui::TableSetupColumn("RTT");
      ImGui::TableSetupColumn("Loss");
      ImGui::TableSetupColumn("In");
      ImGui::TableSetupColumn("Error (mean / max)");
      ImGui::TableSetupColumn("View");
      ImGui::TableHeadersRow();
      const auto cl = np.clients();
      for (size_t i = 0; i < cl.size(); ++i) {
        const auto& c = cl[i];
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (c.connected) ImGui::Text("#%u", c.id); else ImGui::TextDisabled("connecting");
        ImGui::TableNextColumn(); ImGui::Text("%u", c.entities);
        ImGui::TableNextColumn(); ImGui::Text("%.0f ms", c.rtt * 1000.0);
        ImGui::TableNextColumn(); ImGui::Text("%.1f %%", c.loss * 100.0);
        ImGui::TableNextColumn(); ImGui::Text("%.1f kB/s", c.bytes_in / 1024.0);
        ImGui::TableNextColumn(); ImGui::Text("%.2f / %.2f m", c.error, c.max_error);
        ImGui::TableNextColumn();
        ImGui::PushID(int(i));
        if (ImGui::RadioButton("##view", net_ghost_client_ == int(i))) net_ghost_client_ = int(i);
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    ImGui::Checkbox("Draw the selected client's view as orange ghosts", &show_net_ghosts_);
    ImGui::TextDisabled("Error = distance between a client's copy of an entity and the server's: interpolation keeps it about latency + interp delay behind.");
  } else {
    ImGui::TextDisabled("Connect with: ignis_run --project ... --connect 127.0.0.1:%u", unsigned(np.server().local_address().port));
  }
  ImGui::End();
}

}  // namespace ignis::editor
