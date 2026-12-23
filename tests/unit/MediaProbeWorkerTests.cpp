/** Unit tests for MediaProbeWorker's result cache (#128). */

#include <gtest/gtest.h>

#include "entity/media/MediaProbeWorker.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

using namespace entity;
namespace fs = std::filesystem;

namespace {

bool waitFor(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

std::string repoFile(const char* relative) {
    fs::path p = fs::current_path();
    while (!fs::exists(p / "test_media") && p != p.parent_path()) p = p.parent_path();
    return (p / relative).string();
}

// Stands in for ProjectManager::resolveMediaPath: the same stored path is a
// different file once `root` points at another project.
struct Fixture : ::testing::Test {
    std::string file = repoFile("test_media/hap_gradient/test.mov");
    MediaProbeWorker worker{[this](const std::string&) { return file; }};
};

}  // namespace

using MediaProbeWorkerTest = Fixture;

TEST_F(MediaProbeWorkerTest, ClearForgetsTheOldProject) {
    ASSERT_TRUE(fs::exists(file));
    worker.enqueue("content/a.mov");
    ASSERT_TRUE(waitFor([&] { return worker.tryGet("content/a.mov").has_value(); }));
    ASSERT_TRUE(worker.tryGet("content/a.mov")->isHap);

    worker.clear();
    EXPECT_FALSE(worker.tryGet("content/a.mov"));
    EXPECT_TRUE(worker.drainCompletedFreshProbes().empty());
    EXPECT_EQ(worker.totalEnqueuedSinceReset(), 0u);

    file = repoFile("test_media/blend_bg/frame_000.png");
    ASSERT_TRUE(fs::exists(file));
    worker.enqueue("content/a.mov");
    ASSERT_TRUE(waitFor([&] { return worker.tryGet("content/a.mov").has_value(); }));
    EXPECT_FALSE(worker.tryGet("content/a.mov")->isHap);
}

TEST_F(MediaProbeWorkerTest, ForgetProbesAReplacedFileAgain) {
    worker.enqueue("content/a.mov");
    ASSERT_TRUE(waitFor([&] { return worker.tryGet("content/a.mov").has_value(); }));

    file = repoFile("test_media/blend_bg/frame_000.png");
    worker.enqueue("content/a.mov");  // known: no new probe
    EXPECT_EQ(worker.totalEnqueuedSinceReset(), 1u);

    worker.forget("content/a.mov");
    worker.enqueue("content/a.mov");
    ASSERT_TRUE(waitFor([&] { return worker.tryGet("content/a.mov").has_value(); }));
    EXPECT_FALSE(worker.tryGet("content/a.mov")->isHap);
}

TEST_F(MediaProbeWorkerTest, PendingCountSettlesAfterClearMidProbe) {
    for (int i = 0; i < 20; ++i) worker.enqueue("content/" + std::to_string(i) + ".mov");
    worker.clear();
    // Whatever was being probed then must not come back as a result.
    ASSERT_TRUE(waitFor([&] { return worker.pendingCount() == 0; }));
    for (int i = 0; i < 20; ++i) {
        EXPECT_FALSE(worker.tryGet("content/" + std::to_string(i) + ".mov"));
    }
    EXPECT_EQ(worker.doneCount(), 0u);
}
