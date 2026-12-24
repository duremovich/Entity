#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct AVFormatContext;
struct AVCodecContext;
struct SwrContext;
struct AVPacket;
struct AVFrame;
struct AVStream;

namespace entity {

// Decodes one media file's audio stream to canonical interleaved float32
// stereo at a target sample rate. Owns its own AVFormatContext — opened
// independently of the Clip's video context (av_read_frame is not safe
// to share across threads).
class AudioDecoder {
public:
    AudioDecoder() = default;
    ~AudioDecoder();
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    // Opens the file's audio stream. Returns false if the file has no
    // audio stream or cannot be opened.
    bool open(const std::string& filepath, int targetSampleRate);
    bool isOpen() const { return m_codecCtx != nullptr; }

    int sourceSampleRate() const { return m_sourceSampleRate; }
    int sourceChannels()   const { return m_sourceChannels; }

    // Total source-sample length of the audio stream at the SOURCE rate
    // (used for in/out clamping). 0 if unknown.
    int64_t sourceLengthSamples() const { return m_sourceLengthSamples; }

    // Seek so the next decodeChunk() starts at exactly `targetSampleRate`-domain
    // sample `outSamplePos`, with silence if the audio starts later than that.
    void seekToOutputSample(int64_t outSamplePos);

    // Decodes forward; appends interleaved float32 stereo frames to
    // `out`. Returns the number of frames appended; 0 at end of stream.
    size_t decodeChunk(std::vector<float>& out, size_t maxFrames);

private:
    static constexpr int64_t kNoTarget = INT64_MIN;

    int64_t containerStart(const AVStream* stream) const;
    void    alignToSeekTarget();
    size_t  resample(std::vector<float>& out, const uint8_t** in, int inSamples);
    bool resamplerFits();
    int  m_swrFormat{-1};  // the AVSampleFormat m_swr was made for; -1 = the codec's
    int  m_swrChannels{0};
    size_t  drainResampler(std::vector<float>& out);

    AVFormatContext* m_fmtCtx{nullptr};
    AVCodecContext*  m_codecCtx{nullptr};
    SwrContext*      m_swr{nullptr};
    AVPacket*        m_packet{nullptr};
    AVFrame*         m_frame{nullptr};
    int m_streamIndex{-1};
    int m_targetSampleRate{48000};
    int m_sourceSampleRate{0};
    int m_sourceChannels{0};
    int64_t m_sourceLengthSamples{0};
    int64_t m_seekTarget{kNoTarget};  // until the first frame after a seek
    int64_t m_dropFrames{0};          // output frames before the seek target
    int64_t m_silenceFrames{0};       // gap between the target and the audio
    bool    m_haveFrame{false};       // m_frame is decoded, not yet resampled
    bool    m_drained{false};
};

} // namespace entity
