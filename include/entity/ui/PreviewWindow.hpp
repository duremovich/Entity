#pragma once

#include "EditorWindow.hpp"

namespace entity {

class Engine;

/** The screens as they will be after a take, while the outputs play the held show
 *  (ADR-0031). The Hold button opens it, a take closes it. */
class PreviewWindow : public EditorWindow {
public:
    explicit PreviewWindow(Engine* engine) : m_engine(engine) { m_visible = false; }

    void render() override;
    const char* getName() const override { return "Preview"; }
    bool inWorkspaces() const override { return false; }
    void applyPreBeginStyles() const override {
        ImGui::SetNextWindowSize(ImVec2(560.0f, 380.0f), ImGuiCond_FirstUseEver);
    }

private:
    Engine* m_engine{nullptr};
};

} // namespace entity
