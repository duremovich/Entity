#pragma once
#include "entity/audio/AudioDevice.hpp"
#include <atomic>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace entity {

// Shared-mode event-driven WASAPI render client. All Windows SDK headers
// (<audioclient.h>, <mmdeviceapi.h>, <avrt.h>) are confined to the .cpp
// via the Impl pimpl. Uses IAudioClient (not IAudioClient3 — that is for
// InitializeSharedAudioStream low-latency mode which is not needed here).
//
// COM apartment note: ALL COM work (CoInitializeEx, device enumeration,
// client init, CoUninitialize) runs on the render thread, never on the
// editor/main thread. This avoids apartment-model collisions with other
// COM users on the editor thread (e.g. TextRasterizer's STA WIC factory).
//
// When the device goes away (headphones unplugged, device disabled), the
// default device is opened again as soon as there is one. running() is false in
// between, and framesPlayed() goes on from where it was.
class WasapiDevice : public AudioDevice {
public:
    WasapiDevice();
    ~WasapiDevice() override;
    bool start(int requestedSampleRate, int channels, FillCallback fill) override;
    void stop() override;
    bool running() const override { return m_open.load(); }
    int  sampleRate() const override { return m_sampleRate; }
    int  channelCount() const override { return m_channels; }
    uint64_t framesPlayed() const override;
    uint32_t reopens() const override { return m_reopens.load(); }

    // Tests: act as if the device had gone away. `forGood`: and there is no other.
    void loseDeviceForTest(bool forGood = false) {
        m_noDevice.store(forGood);
        m_loseDevice.store(true);
    }

private:
    struct Impl;

    void run(std::promise<bool> initPromise);  // render thread body
    std::unique_ptr<Impl> open(bool logFailure);
    bool renderUntilLost(Impl& impl);  // false: stop() was called
    void publish(std::unique_ptr<Impl> next);
    uint64_t positionOf(const Impl& impl) const;

    FillCallback      m_fill;
    int               m_sampleRate{48000};
    int               m_channels{2};
    std::atomic<bool> m_wanted{false};  // between start() and stop()
    std::atomic<bool> m_open{false};    // there is a device right now
    std::atomic<bool> m_loseDevice{false};
    std::atomic<bool> m_noDevice{false};
    std::atomic<uint32_t> m_reopens{0};
    std::thread       m_thread;
    void*             m_renderEvent{nullptr};  // HANDLE; outlives m_thread

    // The render thread replaces m_impl; the editor and show threads read the
    // clock through it.
    mutable std::mutex    m_implMutex;
    std::unique_ptr<Impl> m_impl;
    uint64_t              m_framesBefore{0};  // played by earlier devices
    mutable uint64_t      m_framesSeen{0};
};

} // namespace entity
