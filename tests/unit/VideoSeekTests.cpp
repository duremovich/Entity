// Seeking in 29.97 fps video lands on the frame that was asked for (#79). The
// files are encoded here; each frame's grey level says which one it is.
#include "entity/media/ProResDecoder.hpp"
#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <vector>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

using namespace entity;

namespace {

constexpr int kFrames = 2400;
// Neighbouring frames differ by 5 levels, and it takes 41 to repeat.
int greyOf(int frame) { return 25 + (frame % 41) * 5; }

bool encode(const std::string& path, AVCodecID id, int gop) {
    const AVCodec* codec = avcodec_find_encoder(id);
    if (!codec) return false;
    AVFormatContext* fmt = nullptr;
    if (avformat_alloc_output_context2(&fmt, nullptr, nullptr, path.c_str()) < 0) return false;
    AVStream* st = avformat_new_stream(fmt, nullptr);
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    ctx->width = ctx->height = 64;
    ctx->pix_fmt      = id == AV_CODEC_ID_MJPEG ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
    ctx->color_range  = id == AV_CODEC_ID_MJPEG ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    ctx->time_base    = {1001, 30000};
    ctx->framerate    = {30000, 1001};
    ctx->gop_size     = gop;
    ctx->flags       |= AV_CODEC_FLAG_QSCALE;
    ctx->global_quality = FF_QP2LAMBDA * 2;
    if (fmt->oformat->flags & AVFMT_GLOBALHEADER) ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    bool ok = avcodec_open2(ctx, codec, nullptr) >= 0;
    if (ok) {
        avcodec_parameters_from_context(st->codecpar, ctx);
        st->time_base = ctx->time_base;
        st->avg_frame_rate = st->r_frame_rate = ctx->framerate;
        ok = avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) >= 0 &&
             avformat_write_header(fmt, nullptr) >= 0;
    }
    AVFrame* f = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    f->format = ctx->pix_fmt; f->width = f->height = 64;
    f->quality = ctx->global_quality;
    av_frame_get_buffer(f, 0);
    for (int i = 0; ok && i <= kFrames; ++i) {
        if (i < kFrames) {
            av_frame_make_writable(f);
            for (int p = 0; p < 3; ++p) {
                memset(f->data[p], p ? 128 : greyOf(i), size_t(f->linesize[p]) * (p ? 32 : 64));
            }
            f->pts = i;
        }
        ok = avcodec_send_frame(ctx, i < kFrames ? f : nullptr) >= 0;
        while (ok && avcodec_receive_packet(ctx, pkt) >= 0) {
            av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
            if (!pkt->duration) pkt->duration = av_rescale_q(1, ctx->time_base, st->time_base);
            ok = av_interleaved_write_frame(fmt, pkt) >= 0;
        }
    }
    if (ok) av_write_trailer(fmt);
    av_packet_free(&pkt);
    av_frame_free(&f);
    avcodec_free_context(&ctx);
    if (fmt->pb) avio_closep(&fmt->pb);
    avformat_free_context(fmt);
    return ok;
}

int centreLevel(ProResDecoder& d, FrameNumber n) {
    DecodedFrame out;
    if (d.decodeFrame(n, out) != Result::Success) return -1;
    return out.data()[(32 * 64 + 32) * 4];
}

void checkSeeks(AVCodecID id, int gop, const char* file) {
    if (!avcodec_find_encoder(id)) GTEST_SKIP() << "FFmpeg was built without this encoder";
    ASSERT_TRUE(encode(file, id, gop));
    {
        // Played straight through, the numbers are right by definition.
        std::vector<int> level;
        ProResDecoder straight;
        ASSERT_EQ(straight.open(file), Result::Success);
        for (int n = 0; n < kFrames; ++n) level.push_back(centreLevel(straight, n));

        ProResDecoder d;
        ASSERT_EQ(d.open(file), Result::Success);
        for (int n : {0, 100, 1500, 29, 2399, 601, 2000, 2003, 2015, 1999, 899, 1, 2398}) {
            EXPECT_EQ(centreLevel(d, n), level[size_t(n)]) << "frame " << n;
            if (n + 1 < kFrames) {
                EXPECT_EQ(centreLevel(d, n + 1), level[size_t(n + 1)]) << "after frame " << n;
            }
        }
    }
    std::error_code ec;
    std::filesystem::remove(file, ec);
}

} // namespace

TEST(VideoSeek, IntraOnly2997) { checkSeeks(AV_CODEC_ID_MJPEG, 1, "test_seek_intra.mov"); }
TEST(VideoSeek, Gop2997)       { checkSeeks(AV_CODEC_ID_MPEG4, 12, "test_seek_gop.mov"); }
// Its decoder works on several frames at once.
TEST(VideoSeek, FrameThreaded2997) { checkSeeks(AV_CODEC_ID_FFVHUFF, 1, "test_seek_ffvhuff.mkv"); }
TEST(VideoSeek, MillisecondTimestamps2997) {
    checkSeeks(AV_CODEC_ID_MJPEG, 1, "test_seek_ms.mkv");
}
