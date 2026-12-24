#include "entity/render/OutputWindowHost.hpp"
#include "entity/profile/Tracy.hpp"

#include <windows.h>

#include <iostream>

namespace entity {

namespace {

constexpr wchar_t kOutputClass[]  = L"EntityOutput";
constexpr wchar_t kControlClass[] = L"EntityOutputControl";

constexpr UINT kCreate  = WM_APP + 1;  // sent; lParam = CreateRequest*
constexpr UINT kHide    = WM_APP + 2;  // posted; lParam = window
constexpr UINT kDestroy = WM_APP + 3;  // posted; lParam = window
constexpr UINT kQuit    = WM_APP + 4;  // posted

struct CreateRequest {
    std::wstring title;
    int x, y, width, height;
};

LRESULT CALLBACK outputProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_CLOSE:  // only the project decides which outputs there are
            return 0;
        case WM_DPICHANGED:  // the size is in pixels, whatever the scale
            return 0;
        default:
            return DefWindowProcW(window, msg, wp, lp);
    }
}

LRESULT CALLBACK controlProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case kCreate: {
            const auto& r = *reinterpret_cast<const CreateRequest*>(lp);
            HWND w = CreateWindowExW(WS_EX_NOACTIVATE, kOutputClass, r.title.c_str(), WS_POPUP,
                                     r.x, r.y, r.width, r.height, nullptr, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
            if (w) SetWindowPos(w, HWND_TOP, 0, 0, 0, 0,
                                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            return reinterpret_cast<LRESULT>(w);
        }
        case kHide:
            ShowWindow(reinterpret_cast<HWND>(lp), SW_HIDE);
            return 0;
        case kDestroy:
            DestroyWindow(reinterpret_cast<HWND>(lp));
            return 0;
        case kQuit:
            DestroyWindow(window);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, msg, wp, lp);
    }
}

} // namespace

OutputWindowHost::~OutputWindowHost() {
    if (m_control) PostMessageW(m_control, kQuit, 0, 0);
    if (m_thread.joinable()) m_thread.join();
}

bool OutputWindowHost::start() {
    if (m_control) return true;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready) return false;
    m_thread = std::thread([this, ready] { run(ready); });
    WaitForSingleObject(ready, INFINITE);
    CloseHandle(ready);
    if (!m_control) m_thread.join();
    return m_control != nullptr;
}

void OutputWindowHost::run(void* ready) {
    tracy::SetThreadName("OutputWindows");
    const HINSTANCE module = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = outputProc;
    wc.hInstance     = module;
    wc.hCursor       = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kOutputClass;
    RegisterClassExW(&wc);  // fails harmlessly when a second host registers it
    WNDCLASSEXW cc{};
    cc.cbSize        = sizeof(cc);
    cc.lpfnWndProc   = controlProc;
    cc.hInstance     = module;
    cc.lpszClassName = kControlClass;
    RegisterClassExW(&cc);

    m_control = CreateWindowExW(0, kControlClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                module, nullptr);
    const bool ok = m_control != nullptr;
    if (!ok) std::cerr << "[OutputWindow] No control window: " << GetLastError() << std::endl;
    SetEvent(static_cast<HANDLE>(ready));
    if (!ok) return;

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    // Windows that are left are destroyed with their thread.
}

OutputWindowHost::Window OutputWindowHost::create(const std::string& utf8Title, int x, int y,
                                                  int width, int height) {
    if (!start()) return nullptr;
    CreateRequest r{{}, x, y, width, height};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8Title.data(),
                                      static_cast<int>(utf8Title.size()), nullptr, 0);
    r.title.resize(static_cast<size_t>(n));
    MultiByteToWideChar(CP_UTF8, 0, utf8Title.data(), static_cast<int>(utf8Title.size()),
                        r.title.data(), n);
    return reinterpret_cast<Window>(
        SendMessageW(m_control, kCreate, 0, reinterpret_cast<LPARAM>(&r)));
}

void OutputWindowHost::hide(Window window) {
    if (m_control && window) PostMessageW(m_control, kHide, 0, reinterpret_cast<LPARAM>(window));
}

void OutputWindowHost::destroy(Window window) {
    if (m_control && window) PostMessageW(m_control, kDestroy, 0, reinterpret_cast<LPARAM>(window));
}

} // namespace entity
