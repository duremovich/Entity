#include "entity/audio/AudioRingBuffer.hpp"
#include <gtest/gtest.h>
#include <atomic>
#include <thread>
#include <vector>

using entity::AudioRingBuffer;

TEST(AudioRingBuffer, WriteThenReadRoundTrips) {
    AudioRingBuffer rb(8, 2);
    std::vector<float> in = {1,1, 2,2, 3,3};
    EXPECT_EQ(rb.write(in.data(), 3), 3u);
    EXPECT_EQ(rb.availableFrames(), 3u);
    std::vector<float> out(8, -1.0f);
    EXPECT_EQ(rb.read(out.data(), 4), 3u);          // 3 real, 1 zero-filled
    EXPECT_FLOAT_EQ(out[0], 1.0f);
    EXPECT_FLOAT_EQ(out[4], 3.0f);
    EXPECT_FLOAT_EQ(out[6], 0.0f);                  // zero-filled shortfall
}

TEST(AudioRingBuffer, WriteSaturatesAtCapacity) {
    AudioRingBuffer rb(4, 2);
    std::vector<float> in(10 * 2, 1.0f);
    EXPECT_EQ(rb.write(in.data(), 10), 4u);         // capacity caps the write
}

TEST(AudioRingBuffer, WrapAround) {
    AudioRingBuffer rb(4, 1);
    std::vector<float> in = {1,2,3};
    std::vector<float> out(3);
    rb.write(in.data(), 3);
    rb.read(out.data(), 3);
    std::vector<float> in2 = {4,5,6};
    EXPECT_EQ(rb.write(in2.data(), 3), 3u);         // wraps past the end
    rb.read(out.data(), 3);
    EXPECT_FLOAT_EQ(out[0], 4.0f);
    EXPECT_FLOAT_EQ(out[2], 6.0f);
}

TEST(AudioRingBuffer, ClearEmptiesAndFreesTheSpace) {
    AudioRingBuffer rb(4, 1);
    std::vector<float> in = {1, 2, 3, 4}, out(4);
    rb.write(in.data(), 4);
    rb.clear();
    EXPECT_EQ(rb.availableFrames(), 0u);
    EXPECT_EQ(rb.write(in.data(), 4), 4u);
    EXPECT_EQ(rb.read(out.data(), 4), 4u);
    EXPECT_EQ(out, in);
}

// #78: a seek clears the buffer while the sound card reads it. The producer
// writes one value per generation, so after clear() no older one may be read, and
// no read may see two.
TEST(AudioRingBuffer, ClearWhileReadingNeverMixesOldAndNew) {
    AudioRingBuffer rb(256, 1);
    std::atomic<int>  cleared{0};
    std::atomic<bool> stop{false};
    int stale = 0, torn = 0;
    std::thread reader([&] {
        std::vector<float> out(200);
        while (!stop.load()) {
            const int atLeast = cleared.load();
            const size_t n = rb.read(out.data(), out.size());
            for (size_t i = 0; i < n; ++i) {
                stale += out[i] < static_cast<float>(atLeast);
                torn  += out[i] != out[0];
            }
        }
    });
    for (int gen = 1; gen < 50000; ++gen) {
        rb.clear();
        cleared.store(gen);
        const std::vector<float> block(100 + gen % 150, static_cast<float>(gen));
        ASSERT_EQ(rb.write(block.data(), block.size()), block.size());
    }
    stop.store(true);
    reader.join();
    EXPECT_EQ(stale, 0);
    EXPECT_EQ(torn, 0);
}
