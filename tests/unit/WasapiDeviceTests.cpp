// The audio clock is read by the editor and show threads while the render thread
// closes and reopens the device (#80). Needs an audio output; CI has none.
#include "entity/audio/WasapiDevice.hpp"
#include <gtest/gtest.h>

#include <chrono>
#include <thread>
#include <vector>

using namespace entity;
using namespace std::chrono_literals;

namespace {

template <typename F>
bool waitFor(F&& done) {
    for (int i = 0; i < 500; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

}  // namespace

TEST(WasapiDevice, ClockSurvivesALostDeviceAndStop) {
    WasapiDevice device;
    if (!device.start(48000, 2, {})) GTEST_SKIP() << "no audio output";

    std::atomic<bool> quit{false};
    std::atomic<int>  backwards{0};
    std::vector<std::thread> readers;
    for (int i = 0; i < 2; ++i) {
        readers.emplace_back([&] {
            uint64_t last = 0;
            while (!quit) {
                const uint64_t now = device.framesPlayed();
                if (now < last) ++backwards;
                last = now;
            }
        });
    }

    EXPECT_TRUE(waitFor([&] { return device.framesPlayed() > 2400; }));
    for (int i = 0; i < 3; ++i) {
        const uint64_t before = device.framesPlayed();
        device.loseDeviceForTest();
        EXPECT_TRUE(waitFor([&] { return device.framesPlayed() > before + 9600; }))
            << "no sound after losing the device, round " << i;
        EXPECT_TRUE(device.running());
    }
    const uint64_t atStop = device.framesPlayed();
    device.stop();
    EXPECT_FALSE(device.running());
    EXPECT_GE(device.framesPlayed(), atStop);

    // And it can be started again.
    EXPECT_TRUE(device.start(48000, 2, {}));
    EXPECT_TRUE(waitFor([&] { return device.framesPlayed() > atStop + 2400; }));
    device.stop();
    quit = true;
    for (auto& t : readers) t.join();
    EXPECT_EQ(backwards, 0);
}

// Quitting while there is no device used the freed one.
TEST(WasapiDevice, StopsWhileThereIsNoDevice) {
    WasapiDevice device;
    if (!device.start(48000, 2, {})) GTEST_SKIP() << "no audio output";
    EXPECT_TRUE(waitFor([&] { return device.framesPlayed() > 2400; }));
    device.loseDeviceForTest(/*forGood=*/true);
    EXPECT_TRUE(waitFor([&] { return !device.running(); }));
    device.stop();
    EXPECT_FALSE(device.running());
    EXPECT_EQ(device.reopens(), 0u);
}
