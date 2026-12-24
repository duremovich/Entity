#pragma once

struct SwsContext;

namespace entity {

/**
 * Tell swscale which YUV this is. It assumes Rec.601 (SD) and video levels on its
 * own, which shifts the greens and reds of everything HD. `colorspace` and `range`
 * are FFmpeg's AVColorSpace and AVColorRange; a file that doesn't say is taken for
 * Rec.709 from 720 lines up, as players do. RGB sources are left alone.
 */
void setYuvColorimetry(SwsContext* sws, int pixelFormat, int colorspace, int range, int height);

} // namespace entity
