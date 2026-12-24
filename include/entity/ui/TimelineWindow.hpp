#pragma once

#include "EditorWindow.hpp"
#include "entity/timeline/TimelineWidget.hpp"
#include <map>
#include <memory>
#include <string>

namespace entity {

/**
 * TimelineWindow - Dockable window wrapper for the Timeline widget.
 *
 * Wraps the existing TimelineWidget into the EditorWindow interface,
 * making it dockable and manageable by the WindowManager.
 */
class TimelineWindow : public EditorWindow {
public:
    explicit TimelineWindow(Timeline* timeline);
    ~TimelineWindow() override = default;

    void render() override;
    const char* getName() const override { return "Timeline"; }

    ImGuiWindowFlags getWindowFlags() const override {
        // NoScrollbar - timeline handles its own scrolling
        // NoScrollWithMouse - prevent accidental scroll when interacting with timeline
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }

    void applyPreBeginStyles() const override {
        // Remove window padding so timeline content is flush with window edges
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    }

    void popPreBeginStyles() const override {
        ImGui::PopStyleVar();
    }

    /**
     * Get the underlying TimelineWidget for callback setup.
     */
    TimelineWidget* getWidget() { return m_widget.get(); }

    /** Tabs for precomps next to the main timeline (Engine::openPrecompTab). */
    void setEngine(class Engine* engine) { m_engine = engine; }
    /** The precomp's own widget, made by the first call. */
    TimelineWidget* precompWidget(const std::string& id, Timeline* timeline);
    void dropPrecompWidget(const std::string& id) { m_precompWidgets.erase(id); }

private:
    void renderTabs();
    void renderPrecompPreview();

    std::unique_ptr<TimelineWidget> m_widget;
    std::map<std::string, std::unique_ptr<TimelineWidget>> m_precompWidgets;
    Engine*     m_engine{nullptr};
    std::string m_shownTab;  // what the tab bar has selected; empty = main
};

} // namespace entity
