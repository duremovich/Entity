// Output windows belong to a thread that handles their messages (#132): whatever
// the threads that use them are doing, Windows never takes them for hung.
#include "entity/render/OutputWindowHost.hpp"
#include <gtest/gtest.h>
#include <windows.h>

#include <thread>

using entity::OutputWindowHost;

namespace {

bool answers(HWND w) {
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, &result) != 0;
}

bool gone(HWND w) {
    for (int i = 0; i < 400 && IsWindow(w); ++i) Sleep(5);
    return !IsWindow(w);
}

} // namespace

TEST(OutputWindowHost, WindowsAnswerWhileTheirUserDoesNothing) {
    HWND a = nullptr;
    HWND b = nullptr;
    {
        OutputWindowHost host;
        a = host.create("Entity Output \xE2\x80\x94 A", 10, 20, 64, 48);
        b = host.create("B", 100, 20, 32, 32);
        ASSERT_TRUE(a && b);
        EXPECT_NE(GetWindowThreadProcessId(a, nullptr), GetCurrentThreadId());

        // From another thread, while this one, the user, handles no messages.
        bool ok = false;
        std::thread([&] { ok = answers(a) && answers(b); }).join();
        EXPECT_TRUE(ok);

        RECT r{};
        GetWindowRect(a, &r);
        EXPECT_EQ(r.left, 10);
        EXPECT_EQ(r.top, 20);
        EXPECT_EQ(r.right - r.left, 64);
        EXPECT_EQ(r.bottom - r.top, 48);
        wchar_t title[64]{};
        GetWindowTextW(a, title, 64);
        EXPECT_STREQ(title, L"Entity Output \x2014 A");

        EXPECT_TRUE(IsWindowVisible(a));
        EXPECT_NE(GetForegroundWindow(), a) << "an output took the keyboard";
        EXPECT_NE(GetForegroundWindow(), b);
        EXPECT_EQ(SendMessageW(a, WM_MOUSEACTIVATE, 0, 0), MA_NOACTIVATE);
        SendMessageW(a, WM_CLOSE, 0, 0);
        EXPECT_TRUE(IsWindow(a));

        host.hide(a);
        for (int i = 0; i < 400 && IsWindowVisible(a); ++i) Sleep(5);
        EXPECT_FALSE(IsWindowVisible(a));
        host.destroy(a);
        EXPECT_TRUE(gone(a));
        EXPECT_TRUE(IsWindow(b));
    }
    EXPECT_TRUE(gone(b)) << "left over after the host was destroyed";
}
