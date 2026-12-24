#pragma once

#include <functional>

struct GLFWwindow;

namespace entity {

// Dragging or resizing a window by its frame, holding its title bar, or opening its
// menu makes Windows run a message loop of its own: glfwPollEvents() doesn't return
// until the user lets go. For that time this calls `tick` from a timer in that loop.
class ModalLoopTicker {
public:
    ModalLoopTicker(GLFWwindow* window, std::function<void()> tick);
    ~ModalLoopTicker();
    ModalLoopTicker(const ModalLoopTicker&)            = delete;
    ModalLoopTicker& operator=(const ModalLoopTicker&) = delete;

    /** Hold the title bar for `ms`, without touching the mouse. */
    static void holdTitleBarForTesting(GLFWwindow* window, unsigned ms);

    struct Impl;  // the window procedure's side

private:
    Impl* m_impl{nullptr};
};

} // namespace entity
