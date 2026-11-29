#include <lib360disc/dvd_osd.h>
#include <lib360disc/cd_osd.h>
#include <d3dx9.h>
#include "PlaybackOsd.h"
#include <float.h>
#include <new>
#include <stdlib.h>

struct disc360_playback_osd
{
    IDirect3DDevice9* device;
    PlaybackOsd panel;
    D3DXMATRIX view;
    bool cd;
    char cdLabel[96];
    char cdMessage[96];
};

namespace
{
    volatile LONG activeOsd;
}

static disc360_result OpenOsd(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS* present,
                              bool cd, disc360_playback_osd** out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!device || !present) return E_INVALIDARG;
    IDirect3DSurface9* backBuffer = NULL;
    HRESULT status = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer);
    if (FAILED(status)) return status;
    D3DSURFACE_DESC target;
    status = backBuffer->GetDesc(&target);
    backBuffer->Release();
    if (FAILED(status)) return status;
    if (InterlockedCompareExchange(&activeOsd, 1, 0)) return HRESULT_FROM_WIN32(ERROR_BUSY);
    void* storage = malloc(sizeof(disc360_dvd_osd));
    if (!storage)
    {
        InterlockedExchange(&activeOsd, 0);
        return E_OUTOFMEMORY;
    }
    auto* osd = new (storage) disc360_playback_osd();
    osd->device = device;
    osd->cd = cd;
    device->AddRef();
    D3DXMatrixScaling(&osd->view, float(target.Width) / PlaybackOsd::SceneWidth,
                      float(target.Height) / PlaybackOsd::SceneHeight, 1.0f);
    const char* stage = NULL;
    const HRESULT result = osd->panel.OpenStock(device, present, stage);
    if (FAILED(result) || (cd && !osd->panel.CdReady()))
    {
        if (stage) OutputDebugStringA(stage);
        disc360_dvd_osd_close(osd);
        return FAILED(result) ? result : E_FAIL;
    }
    *out = osd;
    return S_OK;
}

disc360_result disc360_dvd_osd_open(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS* present,
                                   disc360_dvd_osd** out)
{
    return OpenOsd(device, present, false, out);
}

void disc360_dvd_osd_close(disc360_dvd_osd* osd)
{
    if (!osd) return;
    auto* device = osd->device;
    osd->~disc360_playback_osd();
    free(osd);
    device->Release();
    InterlockedExchange(&activeOsd, 0);
}

disc360_dvd_osd_action disc360_dvd_osd_update(disc360_dvd_osd* osd, uint32_t pressed,
                                             double elapsed, int paused, const disc360_dvd_state* state)
{
    if (!osd || osd->cd || !_finite(elapsed) || elapsed < 0) return DISC360_OSD_NONE;
    const disc360_dvd_osd_action actions[] = {
        DISC360_OSD_NONE, DISC360_OSD_TOGGLE_PAUSE, DISC360_OSD_DISPLAY_MODE,
        DISC360_OSD_SUBTITLE_TRACK, DISC360_OSD_TOGGLE_ZOOM, DISC360_OSD_NEXT_AUDIO,
        DISC360_OSD_STOP, DISC360_OSD_PREVIOUS_CHAPTER, DISC360_OSD_NEXT_CHAPTER,
        DISC360_OSD_SEEK_BACKWARD, DISC360_OSD_SEEK_FORWARD,
        DISC360_OSD_DISC_UP, DISC360_OSD_DISC_DOWN, DISC360_OSD_DISC_LEFT, DISC360_OSD_DISC_RIGHT,
        DISC360_OSD_DISC_ACTIVATE, DISC360_OSD_ROOT_MENU, DISC360_OSD_TITLE_MENU, DISC360_OSD_CONTINUE
    };
    static_assert(PlaybackOsd::DiscContinue + 1 == ARRAYSIZE(actions), "DVD OSD action mapping");
    const auto action = osd->panel.UpdateButtons(pressed, elapsed, paused != 0,
                                                 state && state->menu_buttons, state && state->still_seconds);
    if (action == PlaybackOsd::NextAngle) return DISC360_OSD_NEXT_ANGLE;
    if (action == PlaybackOsd::RepeatAB) return DISC360_OSD_REPEAT_AB;
    return unsigned(action) < ARRAYSIZE(actions) ? actions[action] : DISC360_OSD_NONE;
}

void disc360_dvd_osd_draw(disc360_dvd_osd* osd, int paused, double elapsed, double position,
                          double duration, const char* audio_language, const char* subtitle_language,
                          unsigned subtitle)
{
    if (!osd || osd->cd || !_finite(elapsed) || elapsed < 0) return;
    osd->panel.DrawStock(paused != 0, elapsed, position, duration,
                         audio_language, subtitle_language, subtitle, &osd->view);
}

void disc360_dvd_osd_show_track(disc360_dvd_osd* osd, int subtitle, unsigned track,
                                const char* language)
{
    if (osd && !osd->cd) osd->panel.ShowTrackPopup(subtitle != 0, track, language);
}

disc360_result disc360_cd_osd_open(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS* present,
                                  disc360_cd_osd** out)
{
    return OpenOsd(device, present, true, out);
}

void disc360_cd_osd_close(disc360_cd_osd* osd)
{
    disc360_dvd_osd_close(osd);
}

disc360_cd_osd_action disc360_cd_osd_update(disc360_cd_osd* osd, uint32_t pressed)
{
    if (!osd || !osd->cd) return DISC360_CD_OSD_NONE;
    switch (osd->panel.UpdateCdButtons(pressed))
    {
    case PlaybackOsd::TogglePause: return DISC360_CD_OSD_TOGGLE_PAUSE;
    case PlaybackOsd::PreviousChapter: return DISC360_CD_OSD_PREVIOUS;
    case PlaybackOsd::NextChapter: return DISC360_CD_OSD_NEXT;
    default: return DISC360_CD_OSD_NONE;
    }
}

void disc360_cd_osd_draw(disc360_cd_osd* osd, double elapsed, const disc360_cdda_state* state)
{
    if (!osd || !osd->cd || !state || !_finite(elapsed) || elapsed < 0) return;
    const unsigned position = state->position_sectors / DISC360_CDDA_SECTORS_PER_SECOND;
    const unsigned duration = state->duration_sectors / DISC360_CDDA_SECTORS_PER_SECOND;
    char label[64];
    sprintf_s(label, sizeof(label), "Track %02u   %u:%02u / %u:%02u%s", state->track,
              position / 60, position % 60, duration / 60, duration % 60,
              state->ended ? "   End of disc" : "");
    const char* text = *osd->cdMessage ? osd->cdMessage : label;
    if (strcmp(text, osd->cdLabel))
    {
        osd->panel.SetCdRipStatus(text);
        strcpy_s(osd->cdLabel, sizeof(osd->cdLabel), text);
    }
    osd->panel.DrawCd(state->paused || state->ended, elapsed, &osd->view);
}

void disc360_cd_osd_set_message(disc360_cd_osd* osd, const char* text)
{
    if (!osd || !osd->cd) return;
    if (!text) text = "";
    size_t bytes = 0;
    while (bytes < sizeof(osd->cdMessage) - 1 && text[bytes]) ++bytes;
    while (bytes && (static_cast<unsigned char>(text[bytes]) & 0xc0) == 0x80) --bytes;
    memcpy(osd->cdMessage, text, bytes);
    osd->cdMessage[bytes] = '\0';
}
