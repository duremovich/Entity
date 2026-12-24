#include "entity/ui/TimelineWindow.hpp"

#include "entity/components/GenerativeLayer.hpp"
#include "entity/core/Engine.hpp"
#include "entity/precomp/PrecompLibrary.hpp"
#include "entity/render/IRenderer.hpp"

#include <algorithm>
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
        if (m_engine->precompPreviewOpen()) renderPrecompPreview();
    }
}

void TimelineWindow::renderPrecompPreview() {
    ImGui::SetNextWindowSize(ImVec2(480.0f, 300.0f), ImGuiCond_FirstUseEver);
    bool keep = true;
    if (ImGui::Begin("Precomp Preview", &keep, ImGuiWindowFlags_NoScrollbar)) {
        auto& registry = m_engine->getRegistry();
        auto* renderer = m_engine->getRenderer();
        const entt::entity e = m_engine->precompPreview();
        const auto* gen = registry.valid(e) ? registry.try_get<GenerativeLayer>(e) : nullptr;
        void* picture = gen && renderer && gen->renderTargetSlot >= 0
            ? renderer->getComposeTargetTextureID(static_cast<std::uint32_t>(gen->renderTargetSlot))
            : nullptr;
        const ImVec2 space = ImGui::GetContentRegionAvail();
        if (picture && space.x > 1.0f && space.y > 1.0f) {
            const float w = static_cast<float>(gen->renderWidth);
            const float h = static_cast<float>(gen->renderHeight);
            const float scale = std::min(space.x / w, space.y / h);
            const ImVec2 size(w * scale, h * scale);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const ImVec2 min(at.x + (space.x - size.x) * 0.5f, at.y + (space.y - size.y) * 0.5f);
            const ImVec2 max(min.x + size.x, min.y + size.y);
            // Black behind it, like a screen.
            ImGui::GetWindowDrawList()->AddRectFilled(min, max, IM_COL32(0, 0, 0, 255));
            renderer->beginPicture(ImGui::GetWindowDrawList(), true);
            ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(picture), min, max);
            renderer->endPicture(ImGui::GetWindowDrawList());
        }
    }
    ImGui::End();
    if (!keep) m_engine->setPrecompPreviewOpen(false);
}

} // namespace entity
