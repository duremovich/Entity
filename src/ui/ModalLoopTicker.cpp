#include "entity/ui/ModalLoopTicker.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace entity {

#ifdef _WIN32

struct ModalLoopTicker::Impl {
    HWND                  window{};
    std::function<void()> tick;
    int                   depth{0};  // the title bar sends the drag as a second message
    bool                  ticking{false};
};

namespace {

constexpr UINT_PTR kId = 0x454E54;  // of the subclass and of the timer

LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto& self = *reinterpret_cast<ModalLoopTicker::Impl*>(data);
    if (msg == WM_TIMER && wp == kId) {
        if (self.depth > 0 && !std::exchange(self.ticking, true)) {
            self.tick();
            self.ticking = false;
        }
        return 0;
    }
    // Windows' loops run inside the default handling of these.
    if (msg != WM_NCLBUTTONDOWN && msg != WM_SYSCOMMAND && msg != WM_NCRBUTTONDOWN &&
        msg != WM_NCRBUTTONUP && msg != WM_CONTEXTMENU) {
        return DefSubclassProc(window, msg, wp, lp);
    }
    if (self.depth++ == 0) SetTimer(window, kId, USER_TIMER_MINIMUM, nullptr);
    const LRESULT result = DefSubclassProc(window, msg, wp, lp);
    if (--self.depth == 0) KillTimer(window, kId);
    return result;
}

} // namespace

ModalLoopTicker::ModalLoopTicker(GLFWwindow* window, std::function<void()> tick)
    : m_impl(new Impl{glfwGetWin32Window(window), std::move(tick)}) {
    SetWindowSubclass(m_impl->window, proc, kId, reinterpret_cast<DWORD_PTR>(m_impl));
}

ModalLoopTicker::~ModalLoopTicker() {
    RemoveWindowSubclass(m_impl->window, proc, kId);
    delete m_impl;
}

void ModalLoopTicker::holdTitleBarForTesting(GLFWwindow* window, unsigned ms) {
    const HWND hwnd = glfwGetWin32Window(window);
    // Posted: this runs in a frame, and the loop has to start in glfwPollEvents().
    // Moving by keyboard is the same loop, and works without a pressed button. It
    // puts the mouse pointer on the window.
    POINT pointer{};
    const bool known = GetCursorPos(&pointer);
    PostMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE, 0);
    std::thread([hwnd, ms, pointer, known] {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(ms, 50u)));
        if (known) SetCursorPos(pointer.x, pointer.y);
        std::this_thread::sleep_for(std::chrono::milliseconds(ms - std::min(ms, 50u)));
        PostMessageW(hwnd, WM_LBUTTONUP, 0, 0);
    }).detach();
}

#else

struct ModalLoopTicker::Impl {};
ModalLoopTicker::ModalLoopTicker(GLFWwindow*, std::function<void()>) {}
ModalLoopTicker::~ModalLoopTicker() = default;
void ModalLoopTicker::holdTitleBarForTesting(GLFWwindow*, unsigned) {}

#endif

} // namespace entity
