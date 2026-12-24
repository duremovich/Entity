#include "entity/project/ContentScanner.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;
using entity::ContentScanner;

namespace {

class ContentScannerTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_root = fs::temp_directory_path() / "entity_content_scanner_test" /
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        fs::create_directories(m_root / "content" / "unsorted");
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(m_root, ec);
    }

    void writeFile(const std::string& relUnderContent, std::size_t bytes = 16) {
        fs::path p = m_root / "content" / relUnderContent;
        fs::create_directories(p.parent_path());
        std::ofstream f(p, std::ios::binary);
        std::string blob(bytes, 'x');
        f.write(blob.data(), static_cast<std::streamsize>(blob.size()));
    }

    void deleteFile(const std::string& relUnderContent) {
        fs::remove(m_root / "content" / relUnderContent);
    }

    fs::path m_root;
};

}  // namespace

TEST_F(ContentScannerTest, FirstTickDoesNotEmitAdded) {
    writeFile("unsorted/intro.mov");

    ContentScanner s;
    s.start(m_root);
    // Avoid letting the worker thread tick — we'll drive it manually.
    s.stop();
    s.start(m_root);
    s.stop();
    // Now drive a single tick on this thread.
    ContentScanner s2;
    s2.start(m_root);
    s2.stop();
    s2.tickForTesting();
    auto deltas = s2.drain();
    // First sighting only — no Added yet (need two stable ticks).
    EXPECT_TRUE(deltas.empty());
}

TEST_F(ContentScannerTest, AddedAfterTwoStableTicks) {
    writeFile("unsorted/intro.mov");

    ContentScanner s;
    s.start(m_root);
    s.stop();  // we don't want the worker thread driving scans
    s.tickForTesting();           // tick 1: discover, no emit
    s.tickForTesting();           // tick 2: stable, emit Added
    auto deltas = s.drain();
    ASSERT_EQ(deltas.size(), 1u);
    EXPECT_EQ(deltas[0].kind, ContentScanner::DeltaKind::Added);
    EXPECT_EQ(deltas[0].relativePath, "content/unsorted/intro.mov");
}

TEST_F(ContentScannerTest, RemovedFiresAfterFileDeleted) {
    writeFile("unsorted/intro.mov");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    (void)s.drain();  // consume the Added

    deleteFile("unsorted/intro.mov");
    s.tickForTesting();
    auto deltas = s.drain();
    ASSERT_EQ(deltas.size(), 1u);
    EXPECT_EQ(deltas[0].kind, ContentScanner::DeltaKind::Removed);
    EXPECT_EQ(deltas[0].relativePath, "content/unsorted/intro.mov");
}

TEST_F(ContentScannerTest, RemovedNotEmittedIfNeverReported) {
    writeFile("unsorted/intro.mov");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();  // tick 1: discover, no emit
    deleteFile("unsorted/intro.mov");
    s.tickForTesting();  // file vanished before second stable tick
    auto deltas = s.drain();
    EXPECT_TRUE(deltas.empty());
}

TEST_F(ContentScannerTest, IgnoresHiddenDirectories) {
    fs::create_directories(m_root / "content" / "unsorted" / ".archive");
    {
        std::ofstream f(m_root / "content" / "unsorted" / ".archive" / "old.mov");
        f << "blob";
    }

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    EXPECT_TRUE(deltas.empty());  // .archive/ is skipped
}

TEST_F(ContentScannerTest, IgnoresNonMediaExtensions) {
    writeFile("unsorted/notes.txt");
    writeFile("unsorted/proj.entity");
    writeFile("unsorted/sidecar.json");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    EXPECT_TRUE(deltas.empty());
}

TEST_F(ContentScannerTest, IgnoresInFlightPatterns) {
    writeFile("unsorted/syncing.mov.tmp");
    writeFile("unsorted/copy.ffs_tmp");
    writeFile("unsorted/~office.mov");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    EXPECT_TRUE(deltas.empty());
}

TEST_F(ContentScannerTest, RecursesIntoSubdirectories) {
    writeFile("act1/intro.mov");
    writeFile("act2/outro.mov");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    ASSERT_EQ(deltas.size(), 2u);

    std::vector<std::string> rels;
    for (const auto& d : deltas) {
        EXPECT_EQ(d.kind, ContentScanner::DeltaKind::Added);
        rels.push_back(d.relativePath);
    }
    std::sort(rels.begin(), rels.end());
    EXPECT_EQ(rels[0], "content/act1/intro.mov");
    EXPECT_EQ(rels[1], "content/act2/outro.mov");
}

TEST_F(ContentScannerTest, MissingContentDirEmitsNothing) {
    // No content/ subdir exists yet.
    fs::remove_all(m_root / "content");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    auto deltas = s.drain();
    EXPECT_TRUE(deltas.empty());
}

TEST_F(ContentScannerTest, ObjectsRootIsScannedForObjFiles) {
    // Drop an .obj into <root>/objects/props/ — should surface as a
    // DeltaSource::Object Added delta, not Media.
    fs::create_directories(m_root / "objects" / "props");
    {
        std::ofstream f(m_root / "objects" / "props" / "chair.obj", std::ios::binary);
        std::string blob(64, 'o');
        f.write(blob.data(), static_cast<std::streamsize>(blob.size()));
    }

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    ASSERT_EQ(deltas.size(), 1u);
    EXPECT_EQ(deltas[0].kind, ContentScanner::DeltaKind::Added);
    EXPECT_EQ(deltas[0].source, ContentScanner::DeltaSource::Object);
    EXPECT_EQ(deltas[0].relativePath, "objects/props/chair.obj");
}

TEST_F(ContentScannerTest, ContentRootStillEmitsMediaSource) {
    // Sanity: existing content/ behavior carries the Media source tag.
    writeFile("unsorted/intro.mov");

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    ASSERT_EQ(deltas.size(), 1u);
    EXPECT_EQ(deltas[0].source, ContentScanner::DeltaSource::Media);
}

TEST_F(ContentScannerTest, ObjectsRootIgnoresNonObjExtensions) {
    fs::create_directories(m_root / "objects");
    {
        std::ofstream f(m_root / "objects" / "notes.txt");
        f << "txt";
    }
    {
        std::ofstream f(m_root / "objects" / "scene.fbx");  // FBX not in v1 whitelist
        f << "fbx";
    }

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    EXPECT_TRUE(deltas.empty());
}

TEST_F(ContentScannerTest, BothRootsScannedInSamePass) {
    writeFile("unsorted/intro.mov");
    fs::create_directories(m_root / "objects");
    {
        std::ofstream f(m_root / "objects" / "table.obj", std::ios::binary);
        std::string blob(48, 'o');
        f.write(blob.data(), static_cast<std::streamsize>(blob.size()));
    }

    ContentScanner s;
    s.start(m_root);
    s.stop();
    s.tickForTesting();
    s.tickForTesting();
    auto deltas = s.drain();
    ASSERT_EQ(deltas.size(), 2u);

    int mediaCount  = 0;
    int objectCount = 0;
    for (const auto& d : deltas) {
        if (d.source == ContentScanner::DeltaSource::Media)  ++mediaCount;
        if (d.source == ContentScanner::DeltaSource::Object) ++objectCount;
    }
    EXPECT_EQ(mediaCount, 1);
    EXPECT_EQ(objectCount, 1);
}

TEST_F(ContentScannerTest, StartStopLifecycle) {
    ContentScanner s;
    EXPECT_FALSE(s.isRunning());
    s.start(m_root);
    EXPECT_TRUE(s.isRunning());
    s.stop();
    EXPECT_FALSE(s.isRunning());
    // Calling stop() again is a no-op.
    s.stop();
    EXPECT_FALSE(s.isRunning());
}

// #30: with the real thread. Changes are reported, not polled for.
class ContentScannerWatchTest : public ContentScannerTest {
protected:
    void SetUp() override {
        ContentScannerTest::SetUp();
        scanner.start(m_root);
        if (!scanner.isWatching()) GTEST_SKIP() << "no change reports for the temp folder";
        std::this_thread::sleep_for(std::chrono::milliseconds(600));  // nothing left to settle
        scanner.drain();
    }

    /** Waits for the next delta; how long it took. */
    std::chrono::milliseconds waitForDelta(ContentScanner::ScanDelta& out,
                                           std::chrono::seconds timeout = std::chrono::seconds(10)) {
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start);
            if (auto deltas = scanner.drain(); !deltas.empty()) {
                out = deltas.front();
                return took;
            }
            if (took > timeout) return took;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    ContentScanner scanner;
};

TEST_F(ContentScannerWatchTest, ANewFileIsThereWithinASecond) {
    writeFile("unsorted/dropped.mov", 1 << 20);
    ContentScanner::ScanDelta d{};
    const auto added = waitForDelta(d);
    EXPECT_EQ(d.kind, ContentScanner::DeltaKind::Added);
    EXPECT_EQ(d.relativePath, "content/unsorted/dropped.mov");
    // About 250 ms on an idle machine. Polling needs 2 s at the very least.
    EXPECT_LT(added.count(), 1500);

    deleteFile("unsorted/dropped.mov");
    const auto removed = waitForDelta(d);
    EXPECT_EQ(d.kind, ContentScanner::DeltaKind::Removed);
    EXPECT_LT(removed.count(), 1500);
    RecordProperty("addedMs", static_cast<int>(added.count()));
    std::cout << "added after " << added.count() << " ms, removed after " << removed.count()
              << " ms" << std::endl;
}

// Without reports nothing would be found for half a minute.
TEST_F(ContentScannerWatchTest, PollsWhenTheFolderGoesAway) {
    std::error_code ec;
    fs::remove_all(m_root, ec);
    for (int i = 0; i < 100 && scanner.isWatching(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT_FALSE(scanner.isWatching());
}

TEST_F(ContentScannerWatchTest, AFileIsNotReportedWhileItIsBeingWritten) {
    const fs::path p = m_root / "content" / "copying.mov";
    {
        std::ofstream f(p, std::ios::binary);
        const std::string chunk(64 * 1024, 'x');
        for (int i = 0; i < 12; ++i) {  // about 1.2 s
            f << chunk << std::flush;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            EXPECT_TRUE(scanner.drain().empty()) << "after chunk " << i;
        }
    }
    ContentScanner::ScanDelta d{};
    waitForDelta(d);
    EXPECT_EQ(d.relativePath, "content/copying.mov");
}

// A subfolder that didn't exist when the watch began.
TEST_F(ContentScannerWatchTest, FoldersMadeLaterAreWatched) {
    fs::create_directories(m_root / "objects" / "new");
    std::ofstream(m_root / "objects" / "new" / "cube.obj") << "v 0 0 0\n";
    ContentScanner::ScanDelta d{};
    EXPECT_LT(waitForDelta(d).count(), 1500);
    EXPECT_EQ(d.relativePath, "objects/new/cube.obj");
    EXPECT_EQ(d.source, ContentScanner::DeltaSource::Object);
}

TEST(DirectoryWatcher, KnowsNetworkDrives) {
    EXPECT_FALSE(entity::DirectoryWatcher::isOnNetworkDrive(fs::temp_directory_path()));
#ifdef _WIN32
    EXPECT_TRUE(entity::DirectoryWatcher::isOnNetworkDrive("//server.invalid/share/show"));
#endif
}

TEST(DirectoryWatcher, AnInterruptBeforeTheWaitCounts) {
    entity::DirectoryWatcher w;
    w.interrupt();
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(w.wait(std::chrono::seconds(5)));
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
}
