#include "entity/media/FFmpegDecoder.hpp"
#include "entity/media/YuvColorimetry.hpp"
#include "entity/media/AlphaPremultiply.hpp"
#include "entity/core/Settings.hpp"
#include "entity/profile/Tracy.hpp"
#include <algorithm>
#include <iostream>
#include <cstring>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}
#endif

namespace entity {

FFmpegDecoder::FFmpegDecoder() = default;

FFmpegDecoder::~FFmpegDecoder() {
    close();
}

Result FFmpegDecoder::open(const std::string& filepath) {
    if (m_isOpen) {
        close();
    }

    m_filepath = filepath;

#ifdef HAVE_FFMPEG
    // 1. Open input file
    int ret = avformat_open_input(&m_formatContext, filepath.c_str(), nullptr, nullptr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "FFmpegDecoder: Failed to open file: " << errBuf << std::endl;
        return Result::FileNotFound;
    }

    // 2. Find stream info
    ret = avformat_find_stream_info(m_formatContext, nullptr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "FFmpegDecoder: Failed to find stream info: " << errBuf << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    // 3. Find video stream
    m_videoStreamIndex = -1;
    AVCodecParameters* codecpar = nullptr;
    for (unsigned int i = 0; i < m_formatContext->nb_streams; ++i) {
        if (m_formatContext->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            m_videoStreamIndex = static_cast<int>(i);
            codecpar = m_formatContext->streams[i]->codecpar;
            break;
        }
    }

    if (m_videoStreamIndex < 0 || !codecpar) {
        std::cerr << "FFmpegDecoder: No video stream found in file" << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    // 4. Find decoder
    const AVCodec* codec = avcodec_find_decoder(codecpar->codec_id);
    if (!codec) {
        std::cerr << "FFmpegDecoder: Unsupported codec" << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    std::cout << "FFmpegDecoder: Using codec: " << codec->long_name << std::endl;

    // Detect intra-only vs inter-frame. Intra-only codecs (ProRes, HAP,
    // PNG, MJPEG) decode every frame independently, so a BACKWARD seek
    // lands exactly on the target. Inter-frame codecs (H.264, HEVC) only
    // carry sparse keyframes — a BACKWARD seek lands on the GOP keyframe and
    // the decoder must run forward to the target. This flag drives the
    // seek strategy in seek() / decodeFrame().
    {
        const AVCodecDescriptor* desc = avcodec_descriptor_get(codec->id);
        m_intraOnly     = desc && (desc->props & AV_CODEC_PROP_INTRA_ONLY);
        m_resyncPending = false;
        std::cout << "FFmpegDecoder: codec is "
                  << (m_intraOnly ? "intra-only" : "inter-frame (long-GOP)")
                  << std::endl;
    }

    // 5. Create codec context
    m_codecContext = avcodec_alloc_context3(codec);
    if (!m_codecContext) {
        std::cerr << "FFmpegDecoder: Failed to allocate codec context" << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    ret = avcodec_parameters_to_context(m_codecContext, codecpar);
    if (ret < 0) {
        std::cerr << "FFmpegDecoder: Failed to copy codec parameters" << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    // ProRes: slice threading only. FF_THREAD_FRAME keeps ~thread_count
    // full-res frames in flight PER DECODER (63 MB each at 4095x1920
    // ProRes 4444 — the 2026-07 IIWY OOM multiplier) and adds thread_count
    // frames of seek-to-first-frame latency. Slice threading parallelizes
    // within a frame: ~1 frame resident, no added latency, and ProRes
    // carries many slices per frame so it scales well.
    //
    // Everything else keeps frame+slice auto: this class is the generic
    // FFmpeg decoder (H.264, MJPEG, ... route here via the probe fallback),
    // and typical single-slice H.264 would decode single-threaded under
    // slice-only. Their per-frame footprint is far smaller than 4444 4K,
    // and the warm-set worker cap now bounds decoder count anyway.
    if (m_codecContext->codec_id == AV_CODEC_ID_PRORES) {
        m_codecContext->thread_count = std::clamp(activeSettings().decoderThreadCount, 1, 16);
        m_codecContext->thread_type  = FF_THREAD_SLICE;
    } else {
        m_codecContext->thread_count = 0; // auto
        m_codecContext->thread_type  = FF_THREAD_FRAME | FF_THREAD_SLICE;
    }

    // 6. Open codec
    ret = avcodec_open2(m_codecContext, codec, nullptr);
    if (ret < 0) {
        char errBuf[256];
        av_strerror(ret, errBuf, sizeof(errBuf));
        std::cerr << "FFmpegDecoder: Failed to open codec: " << errBuf << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    // 7. Extract media properties
    m_width = static_cast<uint32_t>(m_codecContext->width);
    m_height = static_cast<uint32_t>(m_codecContext->height);

    AVStream* stream = m_formatContext->streams[m_videoStreamIndex];
    if (stream->r_frame_rate.den > 0) {
        m_frameRate = av_q2d(stream->r_frame_rate);
    } else if (stream->avg_frame_rate.den > 0) {
        m_frameRate = av_q2d(stream->avg_frame_rate);
    } else {
        m_frameRate = 30.0; // Default fallback
    }

    // Calculate duration in frames using integer arithmetic for precision
    if (stream->nb_frames > 0) {
        // Use nb_frames if available (most reliable)
        m_duration = static_cast<FrameNumber>(stream->nb_frames);
    } else if (stream->duration > 0) {
        // Convert stream duration to frames using av_rescale_q for exact integer arithmetic
        AVRational frameRate;
        if (stream->r_frame_rate.den > 0) {
            frameRate = stream->r_frame_rate;
        } else if (stream->avg_frame_rate.den > 0) {
            frameRate = stream->avg_frame_rate;
        } else {
            frameRate.num = 30;
            frameRate.den = 1;
        }

        // Rescale duration from stream timebase to frame count
        int64_t totalFrames = av_rescale_q(stream->duration, stream->time_base, av_inv_q(frameRate));
        m_duration = static_cast<FrameNumber>(totalFrames);
    } else if (m_formatContext->duration > 0) {
        // Convert container duration to frames using integer arithmetic
        AVRational frameRate;
        if (stream->r_frame_rate.den > 0) {
            frameRate = stream->r_frame_rate;
        } else if (stream->avg_frame_rate.den > 0) {
            frameRate = stream->avg_frame_rate;
        } else {
            frameRate.num = 30;
            frameRate.den = 1;
        }

        // Container duration is in AV_TIME_BASE units
        AVRational containerTimebase = {1, AV_TIME_BASE};
        int64_t totalFrames = av_rescale_q(m_formatContext->duration, containerTimebase, av_inv_q(frameRate));
        m_duration = static_cast<FrameNumber>(totalFrames);
    } else {
        m_duration = 0;
    }

    // 8. Check for alpha channel
    // ProRes 4444 with alpha uses YUVA formats
    AVPixelFormat pixFmt = m_codecContext->pix_fmt;
    m_hasAlpha = (pixFmt == AV_PIX_FMT_YUVA444P ||
                  pixFmt == AV_PIX_FMT_YUVA444P10LE ||
                  pixFmt == AV_PIX_FMT_YUVA444P10BE ||
                  pixFmt == AV_PIX_FMT_YUVA444P12LE ||
                  pixFmt == AV_PIX_FMT_YUVA444P12BE);

    std::cout << "FFmpegDecoder: Pixel format: " << av_get_pix_fmt_name(pixFmt)
              << " (alpha=" << (m_hasAlpha ? "yes" : "no") << ")" << std::endl;

    // 9. Allocate frame and packet
    m_frame = av_frame_alloc();
    m_packet = av_packet_alloc();
    if (!m_frame || !m_packet) {
        std::cerr << "FFmpegDecoder: Failed to allocate frame/packet" << std::endl;
        cleanupFFmpeg();
        return Result::DecoderError;
    }

    m_isOpen = true;
    m_currentFrame = -1;

    std::cout << "FFmpegDecoder: Opened successfully" << std::endl;
    std::cout << "  Resolution: " << m_width << "x" << m_height << std::endl;
    std::cout << "  Frame rate: " << m_frameRate << " fps" << std::endl;
    std::cout << "  Duration: " << m_duration << " frames" << std::endl;

    return Result::Success;
#else
    std::cerr << "FFmpegDecoder: FFmpeg not available (HAVE_FFMPEG not defined)" << std::endl;
    std::cerr << "  File: " << filepath << std::endl;
    return Result::NotImplemented;
#endif
}

void FFmpegDecoder::close() {
    if (!m_isOpen) {
        return;
    }

    cleanupFFmpeg();

    // Reset state
    m_isOpen = false;
    m_filepath.clear();
    m_width = 0;
    m_height = 0;
    m_frameRate = 30.0;
    m_duration = 0;
    m_hasAlpha = false;
    m_videoStreamIndex = -1;
    m_currentFrame = -1;
}

Result FFmpegDecoder::decodeFrame(FrameNumber frameNumber, DecodedFrame& outFrame) {
    if (!m_isOpen) {
        std::cerr << "FFmpegDecoder: Attempted to decode from closed decoder" << std::endl;
        return Result::Failure;
    }

#ifdef HAVE_FFMPEG
    // Clamp frame number to valid range
    if (frameNumber < 0) frameNumber = 0;
    if (m_duration > 0 && frameNumber >= m_duration) {
        frameNumber = m_duration - 1;
    }

    // For sequential reads (target == currentFrame + 1) and small forward
    // jumps (gap <= SKIP_THRESHOLD), avoid the heavy seek path. Backward
    // jumps OR large forward jumps fall through to seek() so we use
    // container-level seeking instead of streaming through MB of packets.
    //
    // SKIP_THRESHOLD rationale: each av_read_frame on cached I/O is ~1-5 ms;
    // 16 packets ≈ 80 ms, roughly the breakeven against av_seek_frame +
    // avcodec_flush_buffers. Beyond that, container seek is faster.
    constexpr FrameNumber SKIP_THRESHOLD = 16;
    const FrameNumber gap = (frameNumber > m_currentFrame)
                                ? (frameNumber - m_currentFrame)
                                : 0;
    const bool needsSeek = (frameNumber < m_currentFrame) ||
                           (gap > SKIP_THRESHOLD);
    if (needsSeek) {
        Result seekResult = seek(frameNumber);
        if (seekResult != Result::Success) {
            return seekResult;
        }
    }

    // After a seek (above, or a direct seek() from DecodeSystem): decode the
    // first frame and take the true position from its PTS before catching up.
    if (m_resyncPending) {
        if (Result r = decodeNextPacket(/*actuallyDecode=*/true);
                r != Result::Success) {
            return r;  // the position is still unknown
        }
        m_resyncPending = false;
        m_currentFrame = frameNumberFromPts(m_frame);
        if (m_currentFrame >= frameNumber) {
            // Keyframe sits at or past the target — it IS the frame wanted.
            return convertToRGBA(m_frame, outFrame);
        }
    }

    // Catch up to the target frame. Intra-only codecs can drop intermediate
    // packets without decoding (each is a self-contained keyframe — the
    // 76 ms-freeze-to-single-decode win for forward jumps). Inter-frame
    // codecs MUST decode every frame forward from the keyframe: P/B frames
    // reference earlier frames, so a skipped packet corrupts everything
    // after it. Only the colour conversion is skipped for intermediates;
    // the target frame is always converted.
    //
    // A decoder that works on several frames at once (DNxHD, PNG) still holds
    // earlier ones, which come out first; there every packet has to go through.
    const bool canSkip = m_intraOnly &&
                         !(m_codecContext->active_thread_type & FF_THREAD_FRAME);
    while (m_currentFrame + 1 < frameNumber) {
        Result r = decodeNextPacket(/*actuallyDecode=*/!canSkip);
        if (r != Result::Success) return r;
    }
    if (Result r = decodeNextPacket(/*actuallyDecode=*/true); r != Result::Success) {
        return r;
    }

    // Convert decoded frame to RGBA
    return convertToRGBA(m_frame, outFrame);
#else
    (void)frameNumber;
    (void)outFrame;
    std::cerr << "FFmpegDecoder: decodeFrame - FFmpeg not available" << std::endl;
    return Result::NotImplemented;
#endif
}

#ifdef HAVE_FFMPEG
namespace {

// As the file states it, for example 30000/1001. Rounded to 30, a seek was a
// frame off after about 17 s (#79).
AVRational exactFrameRate(const AVStream* stream) {
    AVRational rate = stream->r_frame_rate;
    if (rate.num <= 0 || rate.den <= 0) rate = stream->avg_frame_rate;
    if (rate.num <= 0 || rate.den <= 0) rate = {30, 1};
    return rate;
}

int64_t streamStart(const AVStream* stream) {
    return stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time;
}

} // namespace
#endif

Result FFmpegDecoder::seek(FrameNumber frameNumber) {
    if (!m_isOpen) {
        std::cerr << "FFmpegDecoder: Attempted to seek in closed decoder" << std::endl;
        return Result::Failure;
    }

    // Validate frame number
    if (frameNumber < 0) {
        std::cerr << "FFmpegDecoder: Seek frame number cannot be negative: " << frameNumber << std::endl;
        return Result::InvalidParameter;
    }
    if (m_duration > 0 && frameNumber >= m_duration) {
        std::cerr << "FFmpegDecoder: Seek frame " << frameNumber << " exceeds duration " << m_duration << std::endl;
        return Result::InvalidParameter;
    }

#ifdef HAVE_FFMPEG
    AVStream* stream = m_formatContext->streams[m_videoStreamIndex];

    int64_t timestamp = av_rescale_q(frameNumber, av_inv_q(exactFrameRate(stream)),
                                     stream->time_base) + streamStart(stream);

    // Seek backwards to nearest keyframe
    int ret = av_seek_frame(m_formatContext, m_videoStreamIndex, timestamp, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        // Try seeking without stream index (uses container-level seeking)
        AVRational timeBaseQ;
        timeBaseQ.num = 1;
        timeBaseQ.den = AV_TIME_BASE;
        int64_t containerTs = av_rescale_q(timestamp, stream->time_base, timeBaseQ);
        ret = av_seek_frame(m_formatContext, -1, containerTs, AVSEEK_FLAG_BACKWARD);
        if (ret < 0) {
            char errBuf[256];
            av_strerror(ret, errBuf, sizeof(errBuf));
            std::cerr << "FFmpegDecoder: Seek failed: " << errBuf << std::endl;
            return Result::DecoderError;
        }
    }

    // Flush decoder to clear internal state
    avcodec_flush_buffers(m_codecContext);

    // This landed on a keyframe at or before the target; which one is only known
    // once a frame is decoded. decodeFrame() reads its number from the PTS, then
    // goes forward to the target. (Every frame of an intra-only file is a
    // keyframe, but the container's timestamps are rounded, so check that too.)
    m_currentFrame  = frameNumber - 1;  // stands if the file has no timestamps
    m_resyncPending = true;

    return Result::Success;
#else
    (void)frameNumber;
    std::cerr << "FFmpegDecoder: seek - FFmpeg not available" << std::endl;
    return Result::NotImplemented;
#endif
}

// Inverse of seek()'s frame-number -> timestamp mapping: recovers a decoded
// frame's true number from its presentation timestamp, so an inter-frame
// seek can resync after landing on an unknown GOP keyframe.
FrameNumber FFmpegDecoder::frameNumberFromPts(AVFrame* frame) const {
#ifdef HAVE_FFMPEG
    if (!frame || !m_formatContext || m_videoStreamIndex < 0) return m_currentFrame;
    int64_t pts = frame->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) pts = frame->pts;
    if (pts == AV_NOPTS_VALUE) return m_currentFrame; // no timestamp — keep counter
    AVStream* stream = m_formatContext->streams[m_videoStreamIndex];
    int64_t n = av_rescale_q(pts - streamStart(stream), stream->time_base,
                             av_inv_q(exactFrameRate(stream)));
    if (n < 0) n = 0;
    return static_cast<FrameNumber>(n);
#else
    (void)frame;
    return m_currentFrame;
#endif
}

bool FFmpegDecoder::scaleInto(const AVFrame* src, uint8_t* dst, int rowPitch) {
#ifdef HAVE_FFMPEG
    ZoneScopedN("SwsScale");
    // Only sws_scale_frame uses the context's threads. It wants a frame that owns
    // its memory, or it would allocate its own.
    AVFrame* out = av_frame_alloc();
    if (!out) return false;
    out->width       = static_cast<int>(m_width);
    out->height      = static_cast<int>(m_height);
    out->format      = AV_PIX_FMT_RGBA;
    out->data[0]     = dst;
    out->linesize[0] = rowPitch;
    out->buf[0]      = av_buffer_create(dst, static_cast<size_t>(rowPitch) * m_height,
                                        [](void*, uint8_t*) {}, nullptr, 0);
    const bool ok = out->buf[0] && sws_scale_frame(m_swsContext, out, src) >= 0;
    av_frame_free(&out);
    return ok;
#else
    (void)src; (void)dst; (void)rowPitch;
    return false;
#endif
}

Result FFmpegDecoder::convertToRGBA(AVFrame* srcFrame, DecodedFrame& outFrame) {
#ifdef HAVE_FFMPEG
    if (!srcFrame) {
        return Result::InvalidParameter;
    }

    // Ensure the output frame has a writable pixel buffer of the right size.
    // Use the wired allocator when available so the decode writes directly into
    // the correct backing store (CPU heap or D3D12 UPLOAD heap). Fall back to
    // outFrame.allocate() when no allocator is wired (e.g. unit tests).
    if (m_allocator) {
        m_allocator->prepareDecodeBuffer(outFrame, m_width, m_height, TextureFormat::RGBA8_UNORM);
    } else if (outFrame.size() < static_cast<size_t>(m_width) * m_height * 4) {
        outFrame.allocate(m_width, m_height);
    }
    // prepareDecodeBuffer only sets storage + backing buffer; always stamp
    // width/height/format so downstream code (PlaybackPresenter, FrameCache
    // consumers) sees the correct values regardless of which path ran above.
    outFrame.width  = m_width;
    outFrame.height = m_height;
    outFrame.format = TextureFormat::RGBA8_UNORM;

    // A file can change its pixel format on the way (joined clips).
    if (m_swsContext && m_swsFormat != srcFrame->format) {
        sws_freeContext(m_swsContext);
        m_swsContext = nullptr;
    }
    m_swsFormat = srcFrame->format;

    // Create SwsContext if not already created
    if (!m_swsContext) {
        // More than 8 bits per channel takes swscale's slow path: 22 ms for a
        // 1080p ProRes 4444 frame, 88 ms for 4K (#67). It splits evenly over
        // threads. The rest takes a few ms, not worth waking any.
        const auto* format  = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(srcFrame->format));
        const int   threads = std::clamp(activeSettings().decoderThreadCount, 1, 16);
        m_swsContext        = sws_alloc_context();
        if (m_swsContext) {
            m_swsContext->src_w = m_swsContext->dst_w = static_cast<int>(m_width);
            m_swsContext->src_h = m_swsContext->dst_h = static_cast<int>(m_height);
            m_swsContext->src_format = srcFrame->format;
            m_swsContext->dst_format = AV_PIX_FMT_RGBA;
            m_swsContext->flags      = SWS_BILINEAR;  // Fast scaling algorithm
            m_swsContext->threads    = !format || format->comp[0].depth <= 8 ? 1
                                       : m_width * m_height > 1920 * 1200   ? std::min(threads * 2, 16)
                                                                            : threads;
        }
        if (!m_swsContext || sws_init_context(m_swsContext, nullptr, nullptr) < 0) {
            sws_freeContext(m_swsContext);
            m_swsContext = nullptr;
            std::cerr << "FFmpegDecoder: Failed to create SwsContext" << std::endl;
            return Result::DecoderError;
        }
        setYuvColorimetry(m_swsContext, srcFrame->format, srcFrame->colorspace,
                          srcFrame->color_range, static_cast<int>(m_height));
    }

    // Validate frame dimensions match decoder state to prevent buffer overflow
    if (srcFrame->width != static_cast<int>(m_width) ||
        srcFrame->height != static_cast<int>(m_height)) {
        std::cerr << "FFmpegDecoder: Frame dimensions mismatch: expected "
                  << m_width << "x" << m_height
                  << ", got " << srcFrame->width << "x" << srcFrame->height << std::endl;
        return Result::DecoderError;
    }

    // Validate output buffer size to prevent overflow. Upload-heap frames may
    // be larger than tight-packed due to 256-byte row-pitch alignment; check
    // against the tight-packed size only (the actual allocation is always >=).
    size_t expectedSize = static_cast<size_t>(m_width) * m_height * 4;
    if (outFrame.size() < expectedSize) {
        std::cerr << "FFmpegDecoder: Output buffer too small: " << outFrame.size()
                  << " bytes, need " << expectedSize << std::endl;
        return Result::DecoderError;
    }

    // Row pitch for sws_scale output: upload-heap buffers require 256-byte-aligned
    // RowPitch (D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) so CopyTextureRegion reads
    // correctly. CPU-heap buffers use tight-packed stride.
    const uint32_t pitch = outFrame.uploadRowPitch();
    const int dstRowPitch = (pitch > 0)
        ? static_cast<int>(pitch)
        : static_cast<int>(m_width * 4);

    // The decode output buffer (outFrame.mutableData()) is, in production, a
    // persistently-mapped D3D12 UPLOAD-heap pointer — WRITE_COMBINE memory.
    // CPU reads from WC are ~100x slower than cached RAM, so the destination is
    // strictly write-only here. The alpha premultiply pass below would have to
    // read every pixel back; to avoid that, alpha content scales into a cached
    // scratch buffer first, then a fused pass reads scratch and write-only
    // streams the premultiplied result into the destination.
    if (m_hasAlpha) {
        // Lazily allocate / resize the cached scratch (normal RAM). Reused
        // across frames — sized to the destination row pitch so the fused pass
        // is a straight row-by-row walk with matching strides.
        const size_t scratchSize =
            static_cast<size_t>(dstRowPitch) * m_height;
        if (m_alphaScratch.size() < scratchSize) {
            m_alphaScratch.resize(scratchSize);
        }

        const bool scaled = scaleInto(srcFrame, m_alphaScratch.data(), dstRowPitch);
        if (!scaled) {
            std::cerr << "FFmpegDecoder: sws_scale failed" << std::endl;
            return Result::DecoderError;
        }

        // Fused premultiply + copy: read from cached scratch, write-only into
        // the (possibly WRITE_COMBINE) destination. Same pitch on both sides.
        {
            ZoneScopedN("Premultiply");
            media::premultiplyRgbaRows(
                m_alphaScratch.data(), static_cast<size_t>(dstRowPitch),
                outFrame.mutableData(), static_cast<size_t>(dstRowPitch),
                m_width, m_height);
        }
    } else {
        // Non-alpha: sws_scale writes RGBA8 straight into the destination.
        // This is already write-only into the (possibly WC) buffer — fine.
        const bool scaled = scaleInto(srcFrame, outFrame.mutableData(), dstRowPitch);
        if (!scaled) {
            std::cerr << "FFmpegDecoder: sws_scale failed" << std::endl;
            return Result::DecoderError;
        }
    }

    // Fill frame metadata
    outFrame.frameNumber = m_currentFrame;
    outFrame.pts = srcFrame->pts;
    // Phase C.12 #6 — OCIO color-space tag from the AVColorSpace metadata.
    // Most ProRes / generic FFmpeg content carries Rec.709; Rec.2020 shows
    // up in newer HDR sources. UNSPECIFIED falls back to the user-settable
    // default (C.12 #7 — Settings::defaultVideoInputCs); explicit codec
    // metadata always wins over the default.
    switch (srcFrame->colorspace) {
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            outFrame.ocioColorSpace = "Linear Rec.2020";
            break;
        case AVCOL_SPC_BT709:
            outFrame.ocioColorSpace = "Linear Rec.709 (sRGB)";
            break;
        case AVCOL_SPC_UNSPECIFIED:
        default:
            outFrame.ocioColorSpace = activeSettings().defaultVideoInputCs;
            break;
    }
    outFrame.valid.store(true, std::memory_order_release);

    return Result::Success;
#else
    (void)srcFrame;
    (void)outFrame;
    std::cerr << "FFmpegDecoder: convertToRGBA - FFmpeg not available" << std::endl;
    return Result::NotImplemented;
#endif
}

Result FFmpegDecoder::decodeNextPacket(bool actuallyDecode) {
#ifdef HAVE_FFMPEG
    int ret;

    // Try to receive a frame first (there might be buffered frames). Even
    // on the skip path we drain any pre-buffered codec output so the
    // skip-mode counter advances and we don't desync against the codec's
    // internal state. This is safe because ProRes is intra-only -- any
    // buffered frame is fully decoded and self-contained.
    ret = avcodec_receive_frame(m_codecContext, m_frame);
    if (ret == 0) {
        // Got a frame from buffer
        m_currentFrame++;
        return Result::Success;
    }

    // Need more data, read packets
    while (true) {
        ret = av_read_frame(m_formatContext, m_packet);
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                // End of file, flush decoder
                ret = avcodec_send_packet(m_codecContext, nullptr);
                if (ret < 0) {
                    return Result::DecoderError;
                }

                // Try to receive remaining frames buffered inside the codec.
                ret = avcodec_receive_frame(m_codecContext, m_frame);
                if (ret == 0) {
                    m_currentFrame++;
                    return Result::Success;
                }
                // Truly no more frames: stream exhausted, decoder flushed.
                // EndOfStream lets DecodeSystem distinguish "expected end" from
                // a real DecoderError and skip the log spam.
                return Result::EndOfStream;
            }
            char errBuf[256];
            av_strerror(ret, errBuf, sizeof(errBuf));
            std::cerr << "FFmpegDecoder: av_read_frame failed: " << errBuf << std::endl;
            return Result::DecoderError;
        }

        // Skip non-video packets unconditionally (e.g. timecode tracks).
        if (m_packet->stream_index != m_videoStreamIndex) {
            av_packet_unref(m_packet);
            continue;
        }

        // Skip-mode: discard the packet without sending to avcodec. Just
        // advance the frame counter. Safe for intra-only ProRes.
        if (!actuallyDecode) {
            av_packet_unref(m_packet);
            m_currentFrame++;
            return Result::Success;
        }

        // Send packet to decoder
        ret = avcodec_send_packet(m_codecContext, m_packet);
        av_packet_unref(m_packet);

        if (ret < 0) {
            char errBuf[256];
            av_strerror(ret, errBuf, sizeof(errBuf));
            std::cerr << "FFmpegDecoder: avcodec_send_packet failed: " << errBuf << std::endl;
            m_currentFrame++;  // a damaged frame is still a frame: the next one keeps its number
            return Result::DecoderError;
        }

        // Try to receive decoded frame
        ret = avcodec_receive_frame(m_codecContext, m_frame);
        if (ret == 0) {
            // Got a decoded frame
            m_currentFrame++;
            return Result::Success;
        } else if (ret == AVERROR(EAGAIN)) {
            // Need more packets
            continue;
        } else {
            char errBuf[256];
            av_strerror(ret, errBuf, sizeof(errBuf));
            std::cerr << "FFmpegDecoder: avcodec_receive_frame failed: " << errBuf << std::endl;
            m_currentFrame++;
            return Result::DecoderError;
        }
    }
#else
    (void)actuallyDecode;
    std::cerr << "FFmpegDecoder: decodeNextPacket - FFmpeg not available" << std::endl;
    return Result::NotImplemented;
#endif
}

void FFmpegDecoder::cleanupFFmpeg() {
#ifdef HAVE_FFMPEG
    // Cleanup in reverse order of allocation
    if (m_swsContext) {
        sws_freeContext(m_swsContext);
        m_swsContext = nullptr;
    }

    if (m_packet) {
        av_packet_free(&m_packet);
        m_packet = nullptr;
    }

    if (m_frame) {
        av_frame_free(&m_frame);
        m_frame = nullptr;
    }

    if (m_codecContext) {
        avcodec_free_context(&m_codecContext);
        m_codecContext = nullptr;
    }

    if (m_formatContext) {
        avformat_close_input(&m_formatContext);
        m_formatContext = nullptr;
    }

    m_videoStreamIndex = -1;
#endif
}

} // namespace entity
