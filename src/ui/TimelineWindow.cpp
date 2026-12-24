#include "entity/ui/TimelineWindow.hpp"

#include "entity/core/Engine.hpp"
#include "entity/precomp/PrecompLibrary.hpp"

#include <vector>

namespace entity {

TimelineWindow::TimelineWindow(Timeline* timeline) {
    m_widget = std::make_unique<TimelineWidget>(timeline);
}

TimelineWidget* TimelineWindow::precompWidget(const std::string& id, Timeline* timeline) {
    auto& widget = m_precompWidgets[id];
    if (!widget) widget = std::make_unique<TimelineWidget>(timeline);
    return widget.get();
}

void TimelineWindow::renderTabs() {
    const std::vector<std::string> tabs = m_engine->precompTabs();  // closing one changes it
    if (tabs.empty()) {
        m_shownTab.clear();
        return;
    }
    if (!ImGui::BeginTabBar("##timelineTabs")) return;
    // Opened from somewhere else: select its tab. Otherwise the tab bar decides.
    const std::string open = m_engine->openPrecomp();
    const bool switchTo    = open != m_shownTab;
    const auto flags = [&](const std::string& id) {
        return switchTo && id == open ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    };
    std::string selected = m_shownTab;
    if (ImGui::BeginTabItem("Main###main", nullptr, flags({}))) {
        selected.clear();
        ImGui::EndTabItem();
    }
    for (const std::string& id : tabs) {
        const auto* def = m_engine->getPrecompLibrary()->findDefinition(id);
        if (!def) continue;
        bool keep = true;
        if (ImGui::BeginTabItem((def->name + "###" + id).c_str(), &keep, flags(id))) {
            selected = id;
            ImGui::EndTabItem();
        }
        if (!keep) {
            m_engine->closePrecompTab(id);
            if (selected == id) selected.clear();
        }
    }
    ImGui::EndTabBar();
    if (switchTo) {
        m_shownTab = open;  // the bar follows in the next frame
    } else {
        m_shownTab = selected;
        m_engine->openPrecompTab(selected);
    }
}

void TimelineWindow::render() {
    if (!m_engine) {
        m_widget->render();
        return;
    }
    renderTabs();
    // Each timeline keeps its own scroll, zoom and selection.
    const std::string& open = m_engine->openPrecomp();
    const auto it = m_precompWidgets.find(open);
    if (it == m_precompWidgets.end()) {
        m_widget->render();
    } else {
        ImGui::PushID(open.c_str());
        it->second->render();
        ImGui::PopID();
    }
}

} // namespace entity
