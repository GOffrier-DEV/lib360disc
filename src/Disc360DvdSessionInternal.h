#pragma once

#include "DvdFrameProbe.h"

struct disc360_dvd_session
{
    IDirect3DDevice9* device;
    void (*releaseDevice)(IDirect3DDevice9*);
    DvdFrameProbe frame;
    unsigned segment;
    double seconds;
    bool audio, paused, switchingAudio;
    HRESULT status;
    PlaybackOsd* overlay;
    void (*releaseOverlay)(PlaybackOsd*);
    disc360_dvd_display_mode displayMode;
    disc360_media_watch* media;
    uint32_t generation;
};

HRESULT OpenDvdSession(int32_t title, int32_t chapter, disc360_dvd_video_sink video,
                       void* context, const disc360_dvd_pcm_output* audio, IDirect3DDevice9* device,
                       void (*attach)(disc360_dvd_session&), disc360_dvd_session** out);
