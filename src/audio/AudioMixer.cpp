#include "entity/audio/AudioMixer.hpp"
#include <cstring>
#include <thread>
#include <vector>

namespace entity {

bool AudioMixer::registerSource(MixSource* src) {
    for (auto& slot : m_slots) {
        MixSource* expected = nullptr;
        if (slot.compare_exchange_strong(expected, src,
                                         std::memory_order_acq_rel)) {
            return true;
        }
    }
    return false; // MAX_SOURCES exceeded
}

void AudioMixer::unregisterSource(MixSource* src) {
    for (auto& slot : m_slots) {
        MixSource* s = slot.load(std::memory_order_acquire);
        if (s != src) continue;
        slot.store(nullptr);
        // A mix() that began before the store may still be reading *src. One
        // that begins after it can't see src, so wait out at most one buffer.
        // Sequentially consistent on both sides: either mix() sees the empty
        // slot or this sees mix() running.
        const uint32_t seen = m_mixCount.load();
        if (seen & 1u) {
            while (m_mixCount.load() == seen) std::this_thread::yield();
        }
        return;
    }
}

void AudioMixer::mix(float* out, uint32_t frames) {
    struct Running {
        std::atomic<uint32_t>& count;
        explicit Running(std::atomic<uint32_t>& c) : count(c) { count.fetch_add(1); }
        ~Running() { count.fetch_add(1); }
    } running{m_mixCount};

    std::memset(out, 0, frames * 2 * sizeof(float)); // stereo

    // Solo pass: if any source is soloed, non-soloed sources are silent.
    bool anySolo = false;
    for (auto& slot : m_slots) {
        MixSource* s = slot.load();
        if (s && s->active.load(std::memory_order_relaxed)
              && s->solo.load(std::memory_order_relaxed)) { anySolo = true; break; }
    }

    // Preallocated scratch — resize only grows it (a few times at startup,
    // never in steady state), so the realtime callback does no heap work.
    if (m_scratch.size() < static_cast<size_t>(frames) * 2)
        m_scratch.resize(static_cast<size_t>(frames) * 2);
    for (auto& slot : m_slots) {
        MixSource* s = slot.load();
        if (!s || !s->ring) continue;
        if (!s->active.load(std::memory_order_relaxed)) continue;

        // Also when it isn't heard: the audio must move on with the picture, or
        // it resumes where it was silenced (#130).
        s->ring->read(m_scratch.data(), frames); // zero-fills shortfall
        if (s->mute.load(std::memory_order_relaxed)) continue;
        if (anySolo && !s->solo.load(std::memory_order_relaxed)) continue;
        const float g = MixSource::safeGain(s->gain.load(std::memory_order_relaxed));
        for (uint32_t i = 0; i < frames * 2; ++i) out[i] += m_scratch[i] * g;
    }
}

} // namespace entity
