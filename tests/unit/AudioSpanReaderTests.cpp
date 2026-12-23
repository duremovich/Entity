// AudioSpanReader and AudioDecoder: a clip's audio, exact to the sample (#78).
#include "entity/audio/AudioDecoder.hpp"
#include "entity/audio/AudioSpanReader.hpp"
#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numbers>

using namespace entity;

namespace {

// Sample n has the value n. Returns more than asked, like the real decoder.
struct CountingDecoder {
    int64_t length, at = 0;
    int     seeks = 0;
    void seekToOutputSample(int64_t s) { at = s; ++seeks; }
    size_t decodeChunk(std::vector<float>& out, size_t) {
        const int64_t n = std::min<int64_t>(7, length - at);
        for (int64_t i = 0; i < n; ++i, ++at) out.insert(out.end(), {float(at), -float(at)});
        return static_cast<size_t>(std::max<int64_t>(n, 0));
    }
};

std::vector<float> left(const std::vector<float>& stereo) {
    std::vector<float> l;
    for (size_t i = 0; i < stereo.size(); i += 2) {
        EXPECT_EQ(stereo[i], -stereo[i + 1]) << "channels swapped at " << i / 2;
        l.push_back(stereo[i]);
    }
    return l;
}

// Read `total` frames in blocks of 5 from position `from` of the span [10, 14).
std::vector<float> play(PlaybackMode mode, int64_t from, int total, int64_t length = 100) {
    CountingDecoder decoder{length};
    AudioSpanReader reader(decoder);
    reader.seek(10, 14, from);
    std::vector<float> all, block;
    while (static_cast<int>(all.size()) < total * 2) {
        reader.read(block, 5, mode);
        all.insert(all.end(), block.begin(), block.end());
    }
    all.resize(static_cast<size_t>(total) * 2);
    return left(all);
}

using V = std::vector<float>;

} // namespace

TEST(AudioSpanReader, LoopRepeatsTheTrimmedSpanWithoutDrift) {
    EXPECT_EQ(play(PlaybackMode::Loop, 0, 10), (V{10, 11, 12, 13, 10, 11, 12, 13, 10, 11}));
    EXPECT_EQ(play(PlaybackMode::Loop, 3, 4), (V{13, 10, 11, 12}));
    EXPECT_EQ(play(PlaybackMode::Loop, 0, 4001).back(), 10.0f) << "after 1000 loops";
}

TEST(AudioSpanReader, PingPongGoesThereAndBack) {
    EXPECT_EQ(play(PlaybackMode::PingPong, 0, 10), (V{10, 11, 12, 13, 13, 12, 11, 10, 10, 11}));
    EXPECT_EQ(play(PlaybackMode::PingPong, 6, 4), (V{11, 10, 10, 11})) << "seek into the way back";
}

TEST(AudioSpanReader, FreezeEndsInSilence) {
    EXPECT_EQ(play(PlaybackMode::Freeze, 2, 5), (V{12, 13, 0, 0, 0}));
}

// The file's audio is shorter than the picture: the loop must not get shorter.
TEST(AudioSpanReader, MissingAudioIsSilentButKeepsItsTime) {
    EXPECT_EQ(play(PlaybackMode::Loop, 0, 8, 12), (V{10, 11, 0, 0, 10, 11, 0, 0}));
}

TEST(AudioSpanReader, PlayingStraightOnDoesNotSeek) {
    CountingDecoder decoder{1000};
    AudioSpanReader reader(decoder);
    reader.seek(0, 1000, 0);
    std::vector<float> block;
    for (int i = 0; i < 50; ++i) reader.read(block, 11, PlaybackMode::Loop);
    EXPECT_EQ(decoder.seeks, 1);
}

namespace {

// A 2 s mono WAV; the left output at time t is wave(t).
double wave(double t) { return 0.5 * std::sin(2.0 * std::numbers::pi * (100.0 + 200.0 * t) * t); }

class WavFile {
public:
    explicit WavFile(int rate) : m_path("test_audio_decoder_" + std::to_string(rate) + ".wav") {
        const uint32_t samples = static_cast<uint32_t>(rate) * 2, bytes = samples * 2;
        std::ofstream f(m_path, std::ios::binary);
        const auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        const auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        f << "RIFF"; u32(36 + bytes); f << "WAVEfmt "; u32(16); u16(1); u16(1);
        u32(static_cast<uint32_t>(rate)); u32(static_cast<uint32_t>(rate) * 2); u16(2); u16(16);
        f << "data"; u32(bytes);
        for (uint32_t i = 0; i < samples; ++i) {
            u16(static_cast<uint16_t>(static_cast<int16_t>(
                std::lround(wave(static_cast<double>(i) / rate) * 32767.0))));
        }
    }
    ~WavFile() { std::error_code ec; std::filesystem::remove(m_path, ec); }
    const std::string& path() const { return m_path; }
private:
    std::string m_path;
};

// Largest error of 4096 decoded frames against the signal that belongs there.
double errorAfterSeek(AudioDecoder& d, int64_t target) {
    d.seekToOutputSample(target);
    std::vector<float> out;
    while (out.size() < 8192 && d.decodeChunk(out, 4096 - out.size() / 2) > 0) {}
    EXPECT_GE(out.size(), 8192u);
    // Mono to stereo keeps the level or scales it by a constant: normalise.
    double worst = 0.0, gain = 0.0, energy = 0.0;
    for (size_t i = 0; i < 4096 && i * 2 < out.size(); ++i) {
        const double want = wave(static_cast<double>(target + int64_t(i)) / 48000.0);
        gain += out[i * 2] * want; energy += want * want;
    }
    gain /= energy;
    for (size_t i = 0; i < 4096 && i * 2 < out.size(); ++i) {
        const double want = wave(static_cast<double>(target + int64_t(i)) / 48000.0);
        worst = std::max(worst, std::abs(out[i * 2] / gain - want));
    }
    return worst;
}

} // namespace

// At 44.1 kHz a packet can start between two output samples, so up to half a
// sample off.
TEST(AudioDecoder, SeekLandsOnTheExactSample) {
    for (int rate : {48000, 44100}) {
        const WavFile wav(rate);
        AudioDecoder d;
        ASSERT_TRUE(d.open(wav.path(), 48000)) << rate;
        for (int64_t target : {50000, 12345, 70001, 1, 50000}) {
            // Steepest the signal gets in the 4096 frames compared, per sample.
            const double hz       = 100.0 + 400.0 * static_cast<double>(target + 4096) / 48000.0;
            const double perFrame = 0.5 * 2.0 * std::numbers::pi * hz / 48000.0;
            EXPECT_LT(errorAfterSeek(d, target), 0.002 + (rate == 48000 ? 0.0 : 0.5 * perFrame))
                << rate << " Hz, sample " << target;
        }
    }
}
