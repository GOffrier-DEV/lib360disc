#include "Disc360DvdSessionInternal.h"
#include "PlaybackOsd.h"

namespace
{
    void ReleaseOverlay(PlaybackOsd* overlay)
    {
        delete overlay;
    }
}

disc360_result disc360_dvd_session_draw_overlays(disc360_dvd_session* session, unsigned width,
                                                unsigned height, unsigned subtitle_track)
{
    static_assert(unsigned(DISC360_DVD_STOCK_ZOOM) == unsigned(PlaybackOsd::StockZoomMode),
                  "Stock DVD display mode mapping");
    if (!session || !session->device || !width || !height) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    if (!session->overlay)
    {
        auto* overlay = new PlaybackOsd();
        if (!overlay) return E_OUTOFMEMORY;
        const HRESULT status = overlay->Open(session->device);
        if (FAILED(status))
        {
            delete overlay;
            return status;
        }
        session->overlay = overlay;
        session->releaseOverlay = ReleaseOverlay;
    }
    auto& frame = session->frame;
    frame.DrawSubtitles(session->device, *session->overlay, width, height, session->displayMode,
                        subtitle_track, session->seconds);
    frame.DrawDiscHighlight(session->device, *session->overlay, width, height, session->displayMode);
    return S_OK;
}

void DvdFrameProbe::DrawDiscHighlight(IDirect3DDevice9* device, PlaybackOsd& osd,
                                       unsigned width, unsigned height, unsigned mode) const
{
    const RECT area = DiscMenuState().highlight;
    if (!m_width || !m_height || area.right <= area.left || area.bottom <= area.top) return;
    float x, y, u, v;
    DisplayGeometry(width, height, mode, x, y, u, v);
    const float sw = 720 * x / (1 - 2 * u), sh = 480 * y / (1 - 2 * v);
    const float sx = sw / m_width, sy = sh / m_height;
    osd.DrawMenuFocus(device, (720 - sw) / 2 + area.left * sx,
                      (480 - sh) / 2 + area.top * sy,
                      (area.right - area.left) * sx, (area.bottom - area.top) * sy);
}
namespace
{
    struct SubtitleDraw
    {
        IDirect3DDevice9* device;
        PlaybackOsd* osd;
        float x, y, scaleX, scaleY;
    };

    void DrawSubtitleBitmap(void* context, const disc360_dvd_bitmap* bitmap)
    {
        const auto& draw = *static_cast<SubtitleDraw*>(context);
        draw.osd->DrawBitmap(draw.device, draw.x + bitmap->x * draw.scaleX,
                             draw.y + bitmap->y * draw.scaleY, draw.scaleX, draw.scaleY,
                             bitmap->width, bitmap->height, bitmap->indices, bitmap->stride,
                             bitmap->palette, bitmap->colors);
    }
}

void DvdFrameProbe::DrawSubtitles(IDirect3DDevice9* device, PlaybackOsd& osd, unsigned width,
                                 unsigned height, unsigned mode, unsigned track, double seconds)
{
    if (!m_width || !m_height) return;
    float x, y, u, v;
    DisplayGeometry(width, height, mode, x, y, u, v);
    const float sw = width * x / (1 - 2 * u), sh = height * y / (1 - 2 * v);
    SubtitleDraw draw = {device, &osd, (width - sw) * 360.0f / width, (height - sh) * 240.0f / height,
                         sw * 720.0f / width / m_width, sh * 480.0f / height / m_height};
    VisitSubtitles(track, seconds, osd.Ready() ? DrawSubtitleBitmap : NULL, &draw);
}
