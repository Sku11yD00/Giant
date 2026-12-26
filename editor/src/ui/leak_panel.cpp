#include "leak_panel.h"

#include "../live_snapshot.h"
#include "look.h"

#include <imgui.h>

#include <cmath>
#include <cstdio>

namespace giant::editor {
namespace {

using ai::Json;

std::string bytes_text(double bytes) {
    char text[32];
    const double size = std::abs(bytes);
    const char sign = bytes < 0.0 ? '-' : '+';
    if (size >= 1024.0 * 1024.0) {
        std::snprintf(text, sizeof text, "%c%.1f MB", sign, size / (1024.0 * 1024.0));
    } else if (size >= 1024.0) {
        std::snprintf(text, sizeof text, "%c%.0f KB", sign, size / 1024.0);
    } else if (size > 0.0) {
        std::snprintf(text, sizeof text, "%c%.0f bytes", sign, size);
    } else {
        return "-";
    }
    return text;
}

} // namespace

void LeakPanel::refresh() {
    const ai::CommandResult r = m_commands.execute("list_snapshots", Json::object(), {});
    if (!r.ok) return;
    const Json& list = r.value["snapshots"];
    m_taken.clear();
    for (const Json& s : list) {
        m_taken.push_back({s["id"].get<u32>(), s["label"].get<std::string>(), s["seconds"].get<double>()});
    }
}

void LeakPanel::take() {
    const std::string label = m_label.data();
    const ai::CommandResult r = m_commands.execute("take_snapshot", {{"label", label}, {"largest", 0}}, {});
    m_failed = !r.ok;
    m_message = r.ok ? "Taken. Do the thing you suspect, then take another." : r.error;
    if (r.ok) m_label = {};
    m_changes.clear(); // (what grew was between the ones before)
    refresh();
}

void LeakPanel::compare() {
    m_changes.clear();
    const ai::CommandResult r = m_commands.execute("compare_snapshots", {{"rising_only", true}, {"limit", 200}}, {});
    m_failed = !r.ok;
    refresh();
    if (!r.ok) {
        m_message = m_taken.size() < 2 ? "Take two snapshots at least, three or more to be sure." : r.error;
        return;
    }
    const u64 leaks = r.value["grew_every_step"].get<u64>(), most = r.value["grew_most_steps"].get<u64>();
    if (r.value["changes"].empty()) {
        m_message = "Nothing grew by more than 64 KB: no leak seen.";
    } else if (m_taken.size() < 3) {
        m_message = "What grew. Take a third after doing it again: what grows every time is a leak.";
    } else if (leaks > 0) {
        m_message = std::to_string(leaks) + " grew every time: likely leaks.";
    } else {
        m_message = most > 0 ? "Nothing grew every time, but " + std::to_string(most) +
                                   " grew nearly every time. Do it once more and compare again."
                             : "Nothing grew every time: no leak seen.";
    }
    for (const Json& c : r.value["changes"]) {
        Change row;
        row.name = c["group"].get<std::string>() + ": " + c["name"].get<std::string>();
        row.size = bytes_text(c["bytes_change"].get<double>());
        const double count = c["count_change"].get<double>();
        char text[32];
        std::snprintf(text, sizeof text, "%+.0f", count);
        row.count = count == 0.0 ? "-" : text;
        const bool total = c["group"].get<std::string_view>() == k_live_totals;
        row.mark = total                              ? Change::Mark::total
                   : c["grew_every_step"].get<bool>()   ? Change::Mark::likely
                   : c["grew_most_steps"].get<bool>() ? Change::Mark::maybe
                   : c["by_design"].get<bool>()       ? Change::Mark::by_design
                                                      : Change::Mark::none;
        m_changes.push_back(std::move(row));
    }
}

void LeakPanel::clear() {
    const ai::CommandResult r = m_commands.execute("clear_snapshots", Json::object(), {});
    m_failed = !r.ok;
    m_message = r.ok ? std::string() : r.error;
    m_changes.clear();
    refresh();
}

void LeakPanel::draw() {
    // (Another may take them too, Claude or a script: asked again now and then, not every frame.)
    if (const double now = ImGui::GetTime(); m_looked < 0.0 || now - m_looked > 1.0 || now < m_looked) {
        m_looked = now;
        refresh();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
    ImGui::TextWrapped("Finds memory that is made and never let go. Take a snapshot, do something, take another, do it again, "
                       "take a third, then compare.");
    ImGui::PopStyleColor();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    ImGui::InputTextWithHint("##label", "Name (optional)", m_label.data(), m_label.size());
    item_help("Name", "What you did before taking it, so the list reads well.");
    beside(button_width("Take a snapshot"));
    if (ImGui::Button("Take a snapshot")) take();
    item_help("Take a snapshot", "Notes everything held now. The newest 32 are kept until the editor closes.");
    beside(button_width("Compare"));
    ImGui::BeginDisabled(m_taken.size() < 2);
    if (ImGui::Button("Compare")) compare();
    ImGui::EndDisabled();
    item_help("Compare", m_taken.size() < 2 ? "Take two snapshots first." : "What grew from the first snapshot to the last.");
    beside(button_width("Forget all"));
    ImGui::BeginDisabled(m_taken.empty());
    if (ImGui::Button("Forget all")) clear();
    ImGui::EndDisabled();
    item_help("Forget all", "Empties the list, to start on something else.");
    if (!m_message.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, m_failed ? to_imvec(k_warn) : look().text);
        ImGui::TextWrapped("%s", m_message.c_str());
        ImGui::PopStyleColor();
    }
    if (!m_taken.empty() && ImGui::TreeNodeEx("##taken", ImGuiTreeNodeFlags_SpanAvailWidth, "Snapshots: %d", static_cast<int>(m_taken.size()))) {
        for (const Taken& t : m_taken) {
            ImGui::Text("%u  %s  at %.0f s", t.id, t.label.empty() ? "(no name)" : t.label.c_str(), t.seconds);
        }
        ImGui::TreePop();
    }
    if (m_changes.empty()) return;
    if (!ImGui::BeginTable("##grew", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Size");
    ImGui::TableSetupColumn("Count");
    ImGui::TableSetupColumn("Leak?");
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(m_changes.size()));
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const Change& c = m_changes[static_cast<usize>(i)];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(c.name.c_str());
            item_note(c.name); // (cut off in a narrow panel)
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(c.size.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(c.count.c_str());
            ImGui::TableNextColumn();
            switch (c.mark) {
            case Change::Mark::likely: ImGui::TextColored(to_imvec(k_warn), "Likely"); break;
            case Change::Mark::maybe: ImGui::TextUnformatted("Maybe"); break;
            case Change::Mark::by_design: ImGui::TextColored(look().text3, "No, kept on purpose"); break;
            case Change::Mark::total: ImGui::TextColored(look().text3, "A total"); break;
            case Change::Mark::none: break;
            }
        }
    }
    ImGui::EndTable();
}

} // namespace giant::editor
