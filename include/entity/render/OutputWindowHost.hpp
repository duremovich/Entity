#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include <cstdint>
#include <string>
#include <thread>

struct HWND__;

namespace entity {

// Owns the windows that go on projectors and other physical outputs, on a thread
// that does nothing but handle their messages (#132, ADR-0014).
//
// Windows belong to the thread that creates them. The show thread has no message
// loop, so Windows took its outputs for hung; on the editor thread they would
// hang whenever the editor does.
//
// The windows never become active: a click on a projector must not take the
// keyboard away from the editor, where ESC is the panic stop.
//
// Call from one thread at a time. create() waits for the window; hide() and
// destroy() don't.
class OutputWindowHost {
public:
    using Window = HWND__*;

    OutputWindowHost() = default;
    ~OutputWindowHost();
    OutputWindowHost(const OutputWindowHost&) = delete;
    OutputWindowHost& operator=(const OutputWindowHost&) = delete;

    // A black, borderless window in desktop pixels, shown at once. Null = failed.
    Window create(const std::string& utf8Title, int x, int y, int width, int height);
    void hide(Window window);
    // Release the window's swap chain first.
    void destroy(Window window);

private:
    bool start();
    void run(void* ready);

    std::thread m_thread;
    Window      m_control{nullptr};  // message-only; carries requests to the thread
};

} // namespace entity
