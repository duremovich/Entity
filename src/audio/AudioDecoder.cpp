#include "entity/audio/AudioDecoder.hpp"

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
}
#endif

#include <algorithm>
#include <iostream>

namespace entity {

AudioDecoder::~AudioDecoder() {
#ifdef HAVE_FFMPEG
    swr_free(&m_swr);
    if (m_frame)  av_frame_free(&m_frame);
    if (m_packet) av_packet_free(&m_packet);
    if (m_codecCtx) avcodec_free_context(&m_codecCtx);
    if (m_fmtCtx)   avformat_close_input(&m_fmtCtx);
#endif
}

bool AudioDecoder::open(const std::string& filepath, int targetSampleRate) {
#ifndef HAVE_FFMPEG
    (void)filepath; (void)targetSampleRate;
    return false;
#else
    m_targetSampleRate = targetSampleRate;

    // 1. Open container.
    int ret = avformat_open_input(&m_fmtCtx, filepath.c_str(), nullptr, nullptr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "[AudioDecoder] avformat_open_input: " << errBuf << std::endl;
        return false;
    }

    ret = avformat_find_stream_info(m_fmtCtx, nullptr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "[AudioDecoder] avformat_find_stream_info: " << errBuf << std::endl;
        avformat_close_input(&m_fmtCtx);
        return false;
    }

    // 2. Find best audio stream.
    const AVCodec* decoder = nullptr;
    ret = av_find_best_stream(m_fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (ret < 0 || !decoder) {
        std::cerr << "[AudioDecoder] No audio stream in: " << filepath << std::endl;
        avformat_close_input(&m_fmtCtx);
        return false;
    }
    m_streamIndex = ret;
    // Without this the video is read from disk a second time, for nothing.
    for (unsigned i = 0; i < m_fmtCtx->nb_streams; ++i) {
        if (static_cast<int>(i) != m_streamIndex) m_fmtCtx->streams[i]->discard = AVDISCARD_ALL;
    }
    AVStream* stream = m_fmtCtx->streams[m_streamIndex];

    // 3. Open codec.
    m_codecCtx = avcodec_alloc_context3(decoder);
    if (!m_codecCtx) {
        avformat_close_input(&m_fmtCtx);
        return false;
    }
    ret = avcodec_parameters_to_context(m_codecCtx, stream->codecpar);
    if (ret < 0) {
        avcodec_free_context(&m_codecCtx);
        avformat_close_input(&m_fmtCtx);
        return false;
    }
    ret = avcodec_open2(m_codecCtx, decoder, nullptr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "[AudioDecoder] avcodec_open2: " << errBuf << std::endl;
        avcodec_free_context(&m_codecCtx);
        avformat_close_input(&m_fmtCtx);
        return false;
    }

    // 4. Configure swresample: input from codec, output stereo float32 at target rate.
    AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
    ret = swr_alloc_set_opts2(&m_swr,
        &outLayout,             AV_SAMPLE_FMT_FLT,  targetSampleRate,
        &m_codecCtx->ch_layout, m_codecCtx->sample_fmt, m_codecCtx->sample_rate,
        0, nullptr);
    if (ret < 0 || !m_swr) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "[AudioDecoder] swr_alloc_set_opts2: " << errBuf << std::endl;
        avcodec_free_context(&m_codecCtx);
        avformat_close_input(&m_fmtCtx);
        return false;
    }
    ret = swr_init(m_swr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "[AudioDecoder] swr_init: " << errBuf << std::endl;
        swr_free(&m_swr);
        avcodec_free_context(&m_codecCtx);
        avformat_close_input(&m_fmtCtx);
        return false;
    }

    // 5. Record source metadata.
    m_sourceSampleRate = m_codecCtx->sample_rate;
    m_sourceChannels   = m_codecCtx->ch_layout.nb_channels;
    if (stream->duration != AV_NOPTS_VALUE) {
        // Convert stream duration (in stream timebase) to source samples.
        m_sourceLengthSamples = av_rescale_q(stream->duration,
            stream->time_base, AVRational{1, m_sourceSampleRate});
    } else {
        m_sourceLengthSamples = 0;
    }

    // 6. Allocate reusable packet + frame.
    m_packet = av_packet_alloc();
    m_frame  = av_frame_alloc();
    if (!m_packet || !m_frame) {
        if (m_frame)  av_frame_free(&m_frame);
        if (m_packet) av_packet_free(&m_packet);
        swr_free(&m_swr);
        avcodec_free_context(&m_codecCtx);
        avformat_close_input(&m_fmtCtx);
        return false;
    }

    return true;
#endif
}

#ifdef HAVE_FFMPEG
// Position 0 is where the container starts (not 0 in, for example, MPEG-TS).
int64_t AudioDecoder::containerStart(const AVStream* stream) const {
    return m_fmtCtx->start_time == AV_NOPTS_VALUE
        ? 0
        : av_rescale_q(m_fmtCtx->start_time, AVRational{1, AV_TIME_BASE}, stream->time_base);
}

// The first frame after a seek: work out how far it is from the target.
void AudioDecoder::alignToSeekTarget() {
    const int64_t target = m_seekTarget;
    m_seekTarget = kNoTarget;
    const int64_t pts = m_frame->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) return;
    const AVStream* stream = m_fmtCtx->streams[m_streamIndex];
    const int64_t at = av_rescale_q(pts - containerStart(stream), stream->time_base,
                                    AVRational{1, m_targetSampleRate});
    m_dropFrames    = std::max<int64_t>(target - at, 0);
    m_silenceFrames = std::max<int64_t>(at - target, 0);  // the audio starts later
}

// A file can change its sample format on the way (joined clips).
bool AudioDecoder::resamplerFits() {
    if (m_swrFormat < 0) {  // as opened
        m_swrFormat   = m_codecCtx->sample_fmt;
        m_swrChannels = m_sourceChannels;
    }
    if (m_frame->format == m_swrFormat && m_frame->ch_layout.nb_channels == m_swrChannels &&
        m_frame->sample_rate == m_sourceSampleRate) {
        return true;
    }
    if (m_frame->sample_rate <= 0) return false;
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    SwrContext*     fresh  = nullptr;
    if (swr_alloc_set_opts2(&fresh, &stereo, AV_SAMPLE_FMT_FLT, m_targetSampleRate,
                            &m_frame->ch_layout, static_cast<AVSampleFormat>(m_frame->format),
                            m_frame->sample_rate, 0, nullptr) < 0 ||
        swr_init(fresh) < 0) {
        swr_free(&fresh);
        return false;
    }
    swr_free(&m_swr);
    m_swr              = fresh;
    m_swrFormat        = m_frame->format;
    m_swrChannels      = m_frame->ch_layout.nb_channels;
    m_sourceSampleRate = m_frame->sample_rate;
    return true;
}

size_t AudioDecoder::resample(std::vector<float>& out, const uint8_t** in, int inSamples) {
    // Upper bound (with SRC the output count can differ).
    const int maxOut = static_cast<int>(
        av_rescale_rnd(swr_get_delay(m_swr, m_sourceSampleRate) + inSamples,
                       m_targetSampleRate, m_sourceSampleRate, AV_ROUND_UP)) + 1;
    const size_t prevSize = out.size();
    out.resize(prevSize + static_cast<size_t>(maxOut) * 2);
    uint8_t* outPtr = reinterpret_cast<uint8_t*>(&out[prevSize]);
    const int64_t converted = std::max(swr_convert(m_swr, &outPtr, maxOut, in, inSamples), 0);
    const int64_t drop      = std::min(converted, m_dropFrames);
    m_dropFrames -= drop;
    const auto first = out.begin() + static_cast<std::ptrdiff_t>(prevSize);
    out.erase(first, first + static_cast<std::ptrdiff_t>(drop * 2));
    out.resize(prevSize + static_cast<size_t>(converted - drop) * 2);
    return static_cast<size_t>(converted - drop);
}

// End of the stream: what the resampler still holds.
size_t AudioDecoder::drainResampler(std::vector<float>& out) {
    if (m_drained) return 0;
    m_drained = true;
    return resample(out, nullptr, 0);
}
#endif

void AudioDecoder::seekToOutputSample(int64_t outSamplePos) {
#ifdef HAVE_FFMPEG
    if (!m_fmtCtx || m_streamIndex < 0) return;
    AVStream* stream = m_fmtCtx->streams[m_streamIndex];

    // Start 0.1 s early: the first frame after a seek decodes wrong in codecs
    // that overlap frames (AAC, MP3). decodeChunk drops what is before the target.
    const int64_t from = std::max<int64_t>(outSamplePos - m_targetSampleRate / 10, 0);
    const int64_t ts   = av_rescale_q(from, AVRational{1, m_targetSampleRate}, stream->time_base) +
                         containerStart(stream);
    av_seek_frame(m_fmtCtx, m_streamIndex, ts, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(m_codecCtx);
    swr_init(m_swr);  // or it first emits what it still holds from before the seek
    m_seekTarget    = outSamplePos;
    m_dropFrames    = 0;
    m_silenceFrames = 0;
    m_drained       = false;
    m_haveFrame     = false;
    av_frame_unref(m_frame);
#else
    (void)outSamplePos;
#endif
}

size_t AudioDecoder::decodeChunk(std::vector<float>& out, size_t maxFrames) {
#ifndef HAVE_FFMPEG
    (void)out; (void)maxFrames;
    return 0;
#else
    if (!m_fmtCtx || !m_codecCtx || !m_swr) return 0;

    size_t framesAppended = 0;
    while (framesAppended < maxFrames) {
        if (m_silenceFrames > 0) {
            const size_t n = static_cast<size_t>(std::min<int64_t>(
                m_silenceFrames, static_cast<int64_t>(maxFrames - framesAppended)));
            out.resize(out.size() + n * 2, 0.0f);
            m_silenceFrames -= static_cast<int64_t>(n);
            framesAppended  += n;
            if (m_silenceFrames > 0 || framesAppended == maxFrames) return framesAppended;
        }
        if (m_haveFrame) {  // held back while there was silence to emit
            m_haveFrame = false;
            framesAppended += resample(out, const_cast<const uint8_t**>(m_frame->data),
                                       m_frame->nb_samples);
            av_frame_unref(m_frame);
            continue;
        }

        // Drain the decoder first before reading more packets.
        int ret = avcodec_receive_frame(m_codecCtx, m_frame);
        if (ret == AVERROR(EAGAIN)) {
            // Need more input — read the next audio packet.
            bool gotPacket = false;
            while (av_read_frame(m_fmtCtx, m_packet) >= 0) {
                if (m_packet->stream_index == m_streamIndex) {
                    ret = avcodec_send_packet(m_codecCtx, m_packet);
                    av_packet_unref(m_packet);
                    if (ret < 0 && ret != AVERROR(EAGAIN)) continue;  // damaged, skip it
                    gotPacket = true;
                    break;
                }
                av_packet_unref(m_packet);
            }
            if (!gotPacket) {
                // EOF — flush.
                avcodec_send_packet(m_codecCtx, nullptr);
                ret = avcodec_receive_frame(m_codecCtx, m_frame);
                if (ret < 0) return framesAppended + drainResampler(out);
            } else {
                ret = avcodec_receive_frame(m_codecCtx, m_frame);
                if (ret == AVERROR(EAGAIN) || ret < 0) continue;
            }
        } else if (ret < 0) {
            return framesAppended + (ret == AVERROR_EOF ? drainResampler(out) : 0);
        }

        if (!resamplerFits()) {
            av_frame_unref(m_frame);
            continue;
        }
        if (m_seekTarget != kNoTarget) alignToSeekTarget();
        // The whole frame, even past maxFrames: dropping the rest would click at
        // every chunk boundary and run ahead of the picture.
        m_haveFrame = true;
    }

    return framesAppended;
#endif
}

} // namespace entity
