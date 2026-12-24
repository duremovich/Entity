#include "entity/media/YuvColorimetry.hpp"

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}
#endif

namespace entity {

void setYuvColorimetry(SwsContext* sws, int pixelFormat, int colorspace, int range, int height) {
#ifdef HAVE_FFMPEG
    const auto* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(pixelFormat));
    if (!sws || !format || (format->flags & AV_PIX_FMT_FLAG_RGB)) return;
    int space = SWS_CS_ITU601;
    switch (colorspace) {
        case AVCOL_SPC_BT709:      space = SWS_CS_ITU709; break;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:  space = SWS_CS_BT2020; break;
        case AVCOL_SPC_SMPTE240M:  space = SWS_CS_SMPTE240M; break;
        case AVCOL_SPC_FCC:        space = SWS_CS_FCC; break;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:  break;
        default:                   if (height >= 720) space = SWS_CS_ITU709; break;
    }
    const bool full = range == AVCOL_RANGE_JPEG || pixelFormat == AV_PIX_FMT_YUVJ420P ||
                      pixelFormat == AV_PIX_FMT_YUVJ422P || pixelFormat == AV_PIX_FMT_YUVJ444P;
    sws_setColorspaceDetails(sws, sws_getCoefficients(space), full,
                             sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
#else
    (void)sws; (void)pixelFormat; (void)colorspace; (void)range; (void)height;
#endif
}

} // namespace entity
