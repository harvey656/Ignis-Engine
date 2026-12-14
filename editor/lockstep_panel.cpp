// The Lockstep panel: settings for peer-to-peer lockstep testing (peers, simulated latency / jitter / loss, rollback) and, while the scene plays as peer 0, a table of every
// peer's frame, confirmed frame, stalls, rollbacks and desync state, with buttons to provoke a desync or drop a peer (docs/NETWORKING.md).
#include <cstdio>

#include "editor_ui.h"

namespace ignis::editor {

void EditorUi::lockstep_panel() {
  ImGui::Begin(panel_id("Lockstep").c_str());
  ImGui::Checkbox("Lockstep test when playing", &ls_enabled_);
  ImGui::SameLine();
  ImGui::TextDisabled("(Simulate > Lockstep test)");
  if (!lockstep_) {
    ImGui::BeginDisabled(doc_.simulating());
    ImGui::SliderInt("Peers (including this editor)", &ls_cfg_.peers, 2, 8);
    float lat = float(ls_cfg_.latency_ms), jit = float(ls_cfg_.jitter_ms), loss = float(ls_cfg_.loss_percent);
    if (ImGui::SliderFloat("Latency (ms, one way)", &lat, 0.f, 400.f)) ls_cfg_.latency_ms = lat;
    if (ImGui::SliderFloat("Jitter (ms)", &jit, 0.f, 150.f)) ls_cfg_.jitter_ms = jit;
    if (ImGui::SliderFloat("Packet loss (%)", &loss, 0.f, 50.f)) ls_cfg_.loss_percent = loss;
    ImGui::SliderInt("Input delay (frames)", &ls_cfg_.input_delay, 0, 12);
    ImGui::SliderInt("Checksum every (frames)", &ls_cfg_.checksum_interval, 1, 120);
    ImGui::Checkbox("Rollback (the script must implement p2p_save / p2p_load)", &ls_cfg_.rollback);
    ImGui::Checkbox("Hidden peers press random movement keys", &ls_cfg_.bots);
    ImGui::Checkbox("Allow late joiners (two spare slots; the script must implement p2p_save / p2p_load)", &ls_cfg_.late_join);
    ImGui::EndDisabled();
    if (!ls_error_.empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s", ls_error_.c_str());
    if (doc_.script_path().empty()) ImGui::TextColored(ImVec4(1.f, 0.8f, 0.4f, 1.f), "Choose a script plugin first: the simulation runs in the script.");
    ImGui::TextDisabled("Play the scene: this editor becomes peer 0, the other peers run the same script in hidden worlds over a simulated network.");
    ImGui::TextDisabled("The script's ignis_script_p2p_step receives every player's input once per frame; checksums catch any divergence.");
    ImGui::End();
    return;
  }

  LockstepPlay& lp = *lockstep_;
  float lat = float(lp.config().latency_ms), jit = float(lp.config().jitter_ms), loss = float(lp.config().loss_percent);
  bool changed = ImGui::SliderFloat("Latency (ms, one way)", &lat, 0.f, 400.f);
  changed |= ImGui::SliderFloat("Jitter (ms)", &jit, 0.f, 150.f);
  changed |= ImGui::SliderFloat("Packet loss (%)", &loss, 0.f, 50.f);
  if (changed) lp.set_conditions(lat, jit, loss);
  if (lp.config().late_join) {
    ImGui::SameLine();
    if (ImGui::Button("Add a late joiner") && !lp.add_late_joiner()) ImGui::OpenPopup("##nojoin");
    if (ImGui::BeginPopup("##nojoin")) { ImGui::TextUnformatted("No free slot, or the match is not running yet."); ImGui::EndPopup(); }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A new hidden peer joins the running match with a snapshot of the simulation");
  }
  const auto ps = lp.peers();
  bool any_desync = false;
  for (const auto& p : ps) any_desync |= p.desynced;
  if (any_desync) ImGui::TextColored(ImVec4(1.f, 0.4f, 0.35f, 1.f), "DESYNC: peers computed different states");
  else ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.5f, 1.f), "In sync");
  if (ImGui::BeginTable("##peers", 9, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
    ImGui::TableSetupColumn("Peer");
    ImGui::TableSetupColumn("State");
    ImGui::TableSetupColumn("Frame");
    ImGui::TableSetupColumn("Confirmed");
    ImGui::TableSetupColumn("Stalls");
    ImGui::TableSetupColumn("Rollbacks");
    ImGui::TableSetupColumn("RTT");
    ImGui::TableSetupColumn("Checks");
    ImGui::TableSetupColumn("");
    ImGui::TableHeadersRow();
    static const char* phases[] = {"connecting", "lobby", "running", "ended", "failed"};
    for (const auto& p : ps) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn(); ImGui::Text(p.local ? "#%u (you)" : "#%u", p.slot);
      ImGui::TableNextColumn();
      if (p.desynced) ImGui::TextColored(ImVec4(1.f, 0.4f, 0.35f, 1.f), "desync @%u", p.desync_frame);
      else if (p.cut) ImGui::TextDisabled("cut off");
      else ImGui::TextUnformatted(phases[unsigned(p.phase)]);
      ImGui::TableNextColumn(); ImGui::Text("%u", p.frame);
      ImGui::TableNextColumn(); ImGui::Text("%u", p.confirmed);
      ImGui::TableNextColumn(); ImGui::Text("%u", p.stalls);
      ImGui::TableNextColumn(); ImGui::Text("%llu (%llu frames)", (unsigned long long)p.rollbacks, (unsigned long long)p.resimulated);
      ImGui::TableNextColumn(); ImGui::Text("%.0f ms", p.rtt * 1000.0);
      ImGui::TableNextColumn(); ImGui::Text("%llu", (unsigned long long)p.checks);
      ImGui::TableNextColumn();
      ImGui::PushID(int(p.slot));
      if (ImGui::SmallButton("Corrupt")) lp.corrupt_checksum(p.slot);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Make this peer report a wrong checksum next time: tests desync detection");
      if (!p.local) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Drop")) lp.drop(p.slot);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Cut this peer off the network: the others remove it at an agreed frame and carry on");
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::TextDisabled("Frame = next simulated frame; Confirmed = frames whose inputs are all real (differs with rollback); Stalls = updates that waited for a peer's input.");
  ImGui::End();
}

}  // namespace ignis::editor
