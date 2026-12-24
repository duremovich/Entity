#include "entity/ui/PreviewWindow.hpp"

#include "entity/components/Screen.hpp"
#include "entity/core/Engine.hpp"
#include "entity/render/IRenderer.hpp"

#include <algorithm>
#include <vector>

namespace entity {

void PreviewWindow::render() {
    if (!m_engine->programHeld()) {
        ImGui::TextDisabled("Press Hold to prepare changes here while the outputs play on.");
        return;
    }
    if (const int clips = m_engine->clipsNotPreviewed(); clips > 0) {
        ImGui::TextWrapped("%d changed clip%s not right here (yet): the picture that is on "
                           "the outputs, or none. Take shows the right one.",
                           clips, clips == 1 ? " is" : "s are");
    }
    if (!m_engine->previewHasRoom()) {
        ImGui::TextWrapped("The show needs almost all render targets, so parts are missing here. "
                           "Take shows everything.");
    }

    struct Picture { const Screen* screen; std::uint32_t slot; };
    std::vector<Picture> pictures;
    for (auto [e, screen] : m_engine->getRegistry().view<Screen>().each()) {
        if (screen.visible) pictures.push_back({&screen, m_engine->previewSlot(e)});
    }
    std::sort(pictures.begin(), pictures.end(),
              [](const Picture& a, const Picture& b) { return a.screen->name < b.screen->name; });

    auto* renderer = m_engine->getRenderer();
    if (!renderer || pictures.empty()) return;
    const int columns   = pictures.size() == 1 ? 1 : ImGui::GetContentRegionAvail().x > 600.0f ? 2 : 1;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float width   = std::max(
        32.0f, (ImGui::GetContentRegionAvail().x - spacing * (columns - 1)) / columns);
    if (!ImGui::BeginTable("##pictures", columns)) return;
    for (const Picture& p : pictures) {
        ImGui::TableNextColumn();
        const float height = width * static_cast<float>(std::max(1u, p.screen->height)) /
                             static_cast<float>(std::max(1u, p.screen->width));
        ImGui::TextUnformatted(p.screen->name.c_str());
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const ImVec2 max(min.x + ImGui::GetContentRegionAvail().x, min.y + height);
        auto* list = ImGui::GetWindowDrawList();
        list->AddRectFilled(min, max, IM_COL32(0, 0, 0, 255));
        if (void* picture = p.slot != UINT32_MAX ? renderer->getComposeTargetTextureID(p.slot)
                                                 : nullptr) {
            renderer->beginPicture(list);
            list->AddImage(reinterpret_cast<ImTextureID>(picture), min, max);
            renderer->endPicture(list);
        }
        ImGui::Dummy(ImVec2(max.x - min.x, height));
    }
    ImGui::EndTable();
}

} // namespace entity
