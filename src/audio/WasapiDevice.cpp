#include "entity/audio/WasapiDevice.hpp"
#include "entity/profile/Tracy.hpp"

// Windows SDK headers confined to this translation unit via the Impl pimpl.
#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <iostream>

using Microsoft::WRL::ComPtr;

namespace entity {

struct WasapiDevice::Impl {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice>           device;
    ComPtr<IAudioClient>        client;
    ComPtr<IAudioRenderClient>  renderClient;
    ComPtr<IAudioClock>         clock;
    UINT32                      bufferFrameCount{0};
};

WasapiDevice::WasapiDevice() = default;
WasapiDevice::~WasapiDevice() { stop(); }

bool WasapiDevice::start(int requestedSampleRate, int channels, FillCallback fill) {
    if (m_thread.joinable()) return true;

    m_sampleRate = requestedSampleRate;
    m_channels   = channels;
    m_fill       = std::move(fill);
    m_renderEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_renderEvent) {
        std::cerr << "[WasapiDevice] CreateEvent failed" << std::endl;
        return false;
    }

    // No COM work on the editor thread. Spawn the render thread and block
    // until it signals init success/failure.
    m_wanted.store(true);
    std::promise<bool> initPromise;
    std::future<bool>  initFuture = initPromise.get_future();
    m_thread = std::thread(&WasapiDevice::run, this, std::move(initPromise));
    if (initFuture.get()) return true;
    stop();
    return false;
}

std::unique_ptr<WasapiDevice::Impl> WasapiDevice::open(bool logFailure) {
    auto impl = std::make_unique<Impl>();
    auto ok = [logFailure](HRESULT hr, const char* what) {
        if (SUCCEEDED(hr)) return true;
        if (logFailure) {
            std::cerr << "[WasapiDevice] " << what << " failed: 0x" << std::hex << hr
                      << std::dec << std::endl;
        }
        return false;
    };

    if (!ok(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                             IID_PPV_ARGS(&impl->enumerator)),
            "CoCreateInstance(MMDeviceEnumerator)")) return nullptr;
    if (!ok(impl->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &impl->device),
            "GetDefaultAudioEndpoint")) return nullptr;
    if (!ok(impl->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                   reinterpret_cast<void**>(impl->client.GetAddressOf())),
            "Activate(IAudioClient)")) return nullptr;

    // Build float32 stereo WAVEFORMATEXTENSIBLE at the requested rate.
    WAVEFORMATEXTENSIBLE wfx{};
    wfx.Format.wFormatTag      = WAVE_FORMAT_EXTENSIBLE;
    wfx.Format.nChannels       = static_cast<WORD>(m_channels);
    wfx.Format.nSamplesPerSec  = static_cast<DWORD>(m_sampleRate);
    wfx.Format.wBitsPerSample  = 32;
    wfx.Format.nBlockAlign     = static_cast<WORD>(m_channels * 4);
    wfx.Format.nAvgBytesPerSec = static_cast<DWORD>(m_sampleRate * m_channels * 4);
    wfx.Format.cbSize          = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfx.Samples.wValidBitsPerSample = 32;
    wfx.dwChannelMask = (m_channels == 2)
                        ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT)
                        : 0;
    wfx.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    // Shared-mode event-driven. Both hnsBufferDuration and hnsPeriodicity
    // must be 0 for shared-mode event-driven (MSDN requirement).
    // AUTOCONVERTPCM lets us always pass our desired format; the driver resamples.
    const DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK
                            | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                            | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (!ok(impl->client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 0, 0,
                                     reinterpret_cast<WAVEFORMATEX*>(&wfx), nullptr),
            "IAudioClient::Initialize")) return nullptr;
    if (!ok(impl->client->SetEventHandle(static_cast<HANDLE>(m_renderEvent)),
            "SetEventHandle")) return nullptr;
    if (!ok(impl->client->GetService(IID_PPV_ARGS(&impl->renderClient)),
            "GetService(IAudioRenderClient)")) return nullptr;
    if (!ok(impl->client->GetService(IID_PPV_ARGS(&impl->clock)),
            "GetService(IAudioClock)")) return nullptr;
    if (!ok(impl->client->GetBufferSize(&impl->bufferFrameCount),
            "GetBufferSize")) return nullptr;
    if (!ok(impl->client->Start(), "IAudioClient::Start")) return nullptr;
    return impl;
}

uint64_t WasapiDevice::positionOf(const Impl& impl) const {
    UINT64 pos = 0, freq = 1;
    if (FAILED(impl.clock->GetPosition(&pos, nullptr))) return 0;
    if (FAILED(impl.clock->GetFrequency(&freq)) || freq == 0) return 0;
    // Use double math to avoid integer overflow on long sessions.
    return static_cast<uint64_t>(
        static_cast<double>(pos) / static_cast<double>(freq)
        * static_cast<double>(m_sampleRate));
}

void WasapiDevice::publish(std::unique_ptr<Impl> next) {
    {
        std::lock_guard<std::mutex> lock(m_implMutex);
        if (m_impl) m_framesBefore = std::max(m_framesBefore + positionOf(*m_impl), m_framesSeen);
        m_impl.swap(next);
        m_open.store(m_impl != nullptr);
    }
    // The old device is released here, outside the lock.
}

bool WasapiDevice::renderUntilLost(Impl& impl) {
    while (m_wanted.load()) {
        const DWORD waitResult =
            WaitForSingleObject(static_cast<HANDLE>(m_renderEvent), 2000);
        if (!m_wanted.load()) break;
        if (m_loseDevice.exchange(false)) return true;

        // Asked for also when no event came: a device that went away may just
        // stop sending them.
        UINT32 padding = 0;
        HRESULT hr = impl.client->GetCurrentPadding(&padding);
        if (FAILED(hr)) return true;  // invalidated, or the audio service is gone
        if (waitResult != WAIT_OBJECT_0) continue;

        const UINT32 available = impl.bufferFrameCount - padding;
        if (available == 0) continue;

        BYTE* buffer = nullptr;
        hr = impl.renderClient->GetBuffer(available, &buffer);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) return true;
        if (FAILED(hr)) continue;

        if (m_fill) {
            m_fill(reinterpret_cast<float*>(buffer), available);
        } else {
            std::memset(buffer, 0, available * m_channels * sizeof(float));
        }
        impl.renderClient->ReleaseBuffer(available, 0);
    }
    return false;
}

void WasapiDevice::run(std::promise<bool> initPromise) {
    tracy::SetThreadName("AudioRender");

    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comInit) && comInit != RPC_E_CHANGED_MODE) {
        std::cerr << "[WasapiDevice] CoInitializeEx failed: " << std::hex << comInit
                  << std::dec << std::endl;
        initPromise.set_value(false);
        return;
    }

    auto impl = open(/*logFailure=*/true);
    if (!impl) {
        initPromise.set_value(false);
    } else {
        // Publish before signalling success so framesPlayed() works as soon as
        // start() returns.
        Impl* current = impl.get();
        publish(std::move(impl));
        initPromise.set_value(true);

        DWORD taskIndex = 0;
        HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

        while (renderUntilLost(*current)) {
            // Unplugged, disabled or reconfigured. Until there is a device again
            // the clock stands still, which makes the timeline run on the system
            // clock.
            std::cerr << "[WasapiDevice] Audio device lost; waiting for one to open"
                      << std::endl;
            publish(nullptr);
            current = nullptr;
            while (m_wanted.load() &&
                   (m_noDevice.load() || !(impl = open(/*logFailure=*/false)))) {
                WaitForSingleObject(static_cast<HANDLE>(m_renderEvent), 500);
            }
            if (!impl) break;
            current = impl.get();
            publish(std::move(impl));
            m_reopens.fetch_add(1);
            std::cout << "[WasapiDevice] Audio device open again" << std::endl;
        }

        if (mmcssHandle) AvRevertMmThreadCharacteristics(mmcssHandle);
        if (current) {
            current->client->Stop();
            publish(nullptr);
        }
    }

    // RPC_E_CHANGED_MODE means somebody else initialised COM on this thread.
    if (SUCCEEDED(comInit)) CoUninitialize();
}

void WasapiDevice::stop() {
    m_wanted.store(false);
    if (m_renderEvent) SetEvent(static_cast<HANDLE>(m_renderEvent));
    if (m_thread.joinable()) m_thread.join();
    // The thread has released all COM objects.
    if (m_renderEvent) {
        CloseHandle(static_cast<HANDLE>(m_renderEvent));
        m_renderEvent = nullptr;
    }
}

uint64_t WasapiDevice::framesPlayed() const {
    std::lock_guard<std::mutex> lock(m_implMutex);
    // Never goes back: a new device starts counting from 0, and a failing one
    // reports 0.
    if (m_impl) m_framesSeen = std::max(m_framesSeen, m_framesBefore + positionOf(*m_impl));
    return m_framesSeen;
}

} // namespace entity
