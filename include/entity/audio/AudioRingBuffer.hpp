#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace entity {

// Single-producer (audio decode worker) / single-consumer (mixer)
// lock-free FIFO of interleaved float32 audio frames. One "frame" is
// `channels` floats. Capacity is fixed at construction.
class AudioRingBuffer {
public:
    AudioRingBuffer(size_t capacityFrames, int channels)
        : m_channels(channels),
          m_capacity(capacityFrames),
          m_data(capacityFrames * channels, 0.0f) {}

    int channels() const { return m_channels; }

    // Producer side. Writes up to `frames`; returns frames actually
    // written (short when the buffer is near-full).
    size_t write(const float* interleaved, size_t frames) {
        const uint64_t w = m_write.load(std::memory_order_relaxed);
        const size_t   n = std::min(frames, m_capacity - static_cast<size_t>(w - readPos()));
        for (size_t i = 0; i < n; ++i) {
            std::memcpy(slot(w + i), &interleaved[i * m_channels], m_channels * sizeof(float));
        }
        m_write.store(w + n, std::memory_order_release);
        return n;
    }

    // Consumer side. Reads up to `frames` into `out`; ZERO-FILLS any
    // shortfall so the mixer always gets a full block. Returns the count
    // of real (non-zero-filled) frames.
    size_t read(float* out, size_t frames) {
        m_readCount.fetch_add(1);
        const uint64_t r = readPos();
        const uint64_t w = m_write.load(std::memory_order_acquire);
        const size_t   n = std::min(frames, static_cast<size_t>(w - r));
        for (size_t i = 0; i < n; ++i) {
            std::memcpy(&out[i * m_channels], slot(r + i), m_channels * sizeof(float));
        }
        std::memset(&out[n * m_channels], 0, (frames - n) * m_channels * sizeof(float));
        m_read.store(r + n, std::memory_order_release);
        m_readCount.fetch_add(1);
        return n;
    }

    size_t availableFrames() const {
        const uint64_t r = readPos();  // before m_write, which is never behind it
        return static_cast<size_t>(m_write.load(std::memory_order_acquire) - r);
    }

    // Producer side: drop everything written so far. Safe while the consumer is
    // reading: it waits for the read() in progress, which is one short copy. A
    // later read() sees the buffer empty. (Sequentially consistent on both sides,
    // so either read() sees the new m_dropped or clear() sees it running.)
    void clear() {
        m_dropped.store(m_write.load(std::memory_order_relaxed));
        const uint32_t seen = m_readCount.load();
        if (seen & 1u) {
            while (m_readCount.load() == seen) std::this_thread::yield();
        }
    }

private:
    float* slot(uint64_t frame) {
        return &m_data[static_cast<size_t>(frame % m_capacity) * m_channels];
    }
    uint64_t readPos() const { return std::max(m_read.load(), m_dropped.load()); }

    const int             m_channels;
    const size_t          m_capacity;
    std::vector<float>    m_data;
    // Frames since construction; they never wrap.
    std::atomic<uint64_t> m_write{0};
    std::atomic<uint64_t> m_read{0};
    std::atomic<uint64_t> m_dropped{0};    // everything before this was cleared
    std::atomic<uint32_t> m_readCount{0};  // odd while read() runs
};

} // namespace entity
