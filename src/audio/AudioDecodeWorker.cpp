#include "entity/audio/AudioDecodeWorker.hpp"
#include "entity/audio/AudioSpanReader.hpp"
#include "entity/profile/Tracy.hpp"
#include <chrono>
#include <vector>

namespace entity {

void audioDecodeThreadFunc(std::shared_ptr<AudioDecodeWorker> w) {
    tracy::SetThreadName("AudioDecode");

    // Mark `finished` as the thread's very last act on EVERY exit path
    // (open-failure early return, normal loop exit, exception). AudioSystem's
    // reap step gates join() on this so the editor tick never blocks on an
    // in-flight decode. Mirrors DecodeSystem::decodeThreadFunc's guard.
    struct FinishedGuard {
        AudioDecodeWorker* w;
        ~FinishedGuard() { w->finished.store(true, std::memory_order_release); }
    } finishedGuard{w.get()};

    try {
        if (!w->decoder.open(w->filepath, w->targetSampleRate)) {
            w->initFailed.store(true);
            return;
        }
        w->initialized.store(true);

        AudioSpanReader<AudioDecoder> reader(w->decoder);
        reader.seek(w->inPointSample.load(), w->outPointSample.load(), 0);
        std::vector<float> chunk;
        constexpr size_t kChunk = 4096;

        while (w->running.load()) {
            if (w->seekPending.exchange(false)) {
                reader.seek(w->inPointSample.load(), w->outPointSample.load(),
                            w->seekTarget.load());
                w->ring.clear();
            }

            // Backpressure: if the ring is well-filled, idle briefly. The ring
            // holds twice this, so a chunk always fits.
            if (w->ring.availableFrames() > size_t(w->targetSampleRate / 2)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            reader.read(chunk, kChunk, w->playbackMode.load(std::memory_order_relaxed));
            w->ring.write(chunk.data(), kChunk);
        }
    } catch (...) {
        w->initFailed.store(true);
    }
}

} // namespace entity
