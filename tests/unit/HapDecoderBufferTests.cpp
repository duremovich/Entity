// HAP frames are block-compressed: the decoder must not take (and the cache must
// not hold) full-size RGBA buffers for them, and evicted buffers must fit the
// next frame (#77).
#include "entity/media/DecodeBufferAllocators.hpp"
#include "entity/media/FrameCache.hpp"
#include "entity/media/HAPDecoder.hpp"
#include <entt/entt.hpp>
#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <set>

using namespace entity;

namespace {

std::string repoFile(const char* relative) {
    auto p = std::filesystem::current_path();
    while (!std::filesystem::exists(p / "test_media") && p != p.parent_path()) p = p.parent_path();
    return (p / relative).string();
}

class CountingAllocator final : public IDecodeBufferAllocator {
public:
    explicit CountingAllocator(DecodeBufferPool* pool) : m_pool(pool) {}
    void prepareDecodeBuffer(DecodedFrame&, uint32_t, uint32_t, TextureFormat) override {
        ++uploads;
    }
    void prepareCpuBuffer(DecodedFrame& frame, size_t bytes) override {
        CpuHeapDecodeBufferAllocator::prepareFromPool(m_pool, frame, bytes);
        memory.insert(frame.cpuData.data());
    }
    int uploads{0};
    std::set<const uint8_t*> memory;

private:
    DecodeBufferPool* m_pool;
};

}  // namespace

TEST(HapDecoderBuffers, EvictedBuffersAreReused) {
    auto pool = std::make_shared<DecodeBufferPool>(16, 32);
    CountingAllocator alloc(pool.get());
    HAPDecoder decoder;
    ASSERT_EQ(decoder.open(repoFile("test_media/hap_gradient/test.mov")), Result::Success);
    decoder.setAllocator(&alloc);

    const size_t bytes = DecodedFrame::bytesFor(decoder.getWidth(), decoder.getHeight(),
                                                TextureFormat::BC3_UNORM);
    FrameCache cache(bytes * 3);
    cache.setBufferPool(pool);
    entt::registry registry;
    const auto clip = registry.create();

    int decoded = 0;
    for (int pass = 0; pass < 3; ++pass) {
        for (FrameNumber f = 0; f < decoder.getDuration(); ++f) {
            DecodedFrame frame;
            const Result r = decoder.decodeFrame(f, frame);
            if (r == Result::EndOfStream) break;
            ASSERT_EQ(r, Result::Success);
            EXPECT_EQ(frame.storage, DecodedFrame::Storage::CpuHeap);
            EXPECT_EQ(frame.uploadBuf, nullptr);
            EXPECT_EQ(frame.size(), bytes);
            cache.put(clip, f, std::move(frame));
            ++decoded;
        }
    }
    ASSERT_GT(decoded, 12);
    EXPECT_EQ(alloc.uploads, 0);
    // Three in the cache, one being decoded, one waiting in the pool.
    EXPECT_LE(alloc.memory.size(), 5u);
}
