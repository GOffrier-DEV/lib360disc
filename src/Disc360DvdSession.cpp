#include "Disc360DvdSessionInternal.h"
#include <float.h>
#include <new>
#include <stdlib.h>

namespace
{
    volatile LONG activeSession;
}

HRESULT OpenDvdSession(int32_t title, int32_t chapter, disc360_dvd_video_sink video,
                       void* context, const disc360_dvd_pcm_output* audio, IDirect3DDevice9* device,
                       void (*attach)(disc360_dvd_session&), disc360_dvd_session** out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (title < 0 || chapter < 0 || (title == 0) != (chapter == 0) ||
        (audio && (!audio->open || !audio->submit || !audio->get_state ||
                   !audio->set_paused || !audio->close))) return E_INVALIDARG;
    if (InterlockedCompareExchange(&activeSession, 1, 0)) return HRESULT_FROM_WIN32(ERROR_BUSY);

    void* storage = malloc(sizeof(disc360_dvd_session));
    if (!storage)
    {
        InterlockedExchange(&activeSession, 0);
        return E_OUTOFMEMORY;
    }
    auto* session = new (storage) disc360_dvd_session();
    session->device = device;
    if (attach) attach(*session);
    HRESULT status = disc360_media_watch_open(&session->media);
    if (status == S_OK)
    {
        disc360_media_state media;
        disc360_media_watch_poll(session->media, &media);
        session->generation = media.generation;
        status = session->frame.Open(title, chapter, video, context, audio, device);
    }
    if (status == S_OK)
    {
        session->segment = session->frame.DiscSegment();
        status = session->frame.StartEmbeddedAudio();
        session->audio = status == S_OK;
        if (SUCCEEDED(status))
        {
            *out = session;
            return S_OK;
        }
    }
    disc360_dvd_session_close(session);
    return status;
}

disc360_result disc360_dvd_session_open_sinks(int32_t title, int32_t chapter,
    disc360_dvd_video_sink video, void* video_context, const disc360_dvd_pcm_output* audio,
    disc360_dvd_session** out)
{
    return OpenDvdSession(title, chapter, video, video_context, audio, NULL, NULL, out);
}

void disc360_dvd_session_close(disc360_dvd_session* session)
{
    if (!session) return;
    IDirect3DDevice9* device = session->device;
    auto releaseDevice = session->releaseDevice;
    if (session->releaseOverlay) session->releaseOverlay(session->overlay);
    disc360_media_watch_close(session->media);
    session->~disc360_dvd_session();
    free(session);
    if (releaseDevice) releaseDevice(device);
    InterlockedExchange(&activeSession, 0);
}

disc360_result disc360_dvd_session_update(disc360_dvd_session* session, double elapsed,
                                         unsigned subtitle_track, disc360_dvd_bitmap_sink sink,
                                         void* context, disc360_dvd_state* state)
{
    if (state) *state = {};
    if (!session || !_finite(elapsed) || elapsed < 0) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    disc360_media_state media;
    if (disc360_media_watch_poll(session->media, &media) == S_OK && media.generation != session->generation)
    {
        session->frame.Stop();
        session->status = HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
        return session->status;
    }

    auto& frame = session->frame;
    const double videoElapsed = session->paused || session->switchingAudio ? 0 :
        session->audio ? frame.AdvanceEmbeddedAudio(elapsed) : elapsed;
    if (!frame.DiscMenuState().stillSeconds) session->seconds += videoElapsed;
    if (!session->switchingAudio && (!session->paused || frame.DiscTransitionPending()))
        session->status = frame.Advance(session->device, videoElapsed, session->audio,
                                         session->paused ? 0 : elapsed);
    if (session->status != S_OK) return session->status;

    if (session->segment != frame.DiscSegment())
    {
        session->segment = frame.DiscSegment();
        session->seconds = 0;
        double milliseconds;
        unsigned buffers;
        const HRESULT audio = session->paused ?
            (frame.EmbeddedAudioState(milliseconds, buffers) ? S_OK : S_FALSE) :
            frame.StartEmbeddedAudio();
        session->audio = audio == S_OK;
        if (FAILED(audio))
        {
            session->status = audio;
            return audio;
        }
    }
    const auto menu = frame.DiscMenuState();
    if (state)
    {
        frame.DiscLocation(state->title, state->chapter);
        state->segment = session->segment;
        state->still_seconds = menu.stillSeconds;
        state->menu_buttons = menu.buttons;
        state->highlight = menu.highlight;
        state->subtitle_tracks = frame.SubtitleCount();
        state->position_seconds = session->seconds;
        state->duration_seconds = frame.DurationSeconds();
    }
    frame.VisitSubtitles(subtitle_track, session->seconds, sink, context);
    return S_OK;
}

disc360_result disc360_dvd_session_pause(disc360_dvd_session* session, int paused)
{
    if (!session) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    if (session->paused == (paused != 0)) return S_OK;
    if (session->switchingAudio || session->frame.DiscTransitionPending()) return S_FALSE;
    if (session->audio)
    {
        const HRESULT status = session->frame.SetEmbeddedAudioPaused(paused != 0);
        if (FAILED(status)) return status;
    }
    session->paused = paused != 0;
    return S_OK;
}

disc360_result disc360_dvd_session_get_timeline(disc360_dvd_session* session, disc360_dvd_timeline* out)
{
    if (!session || !out) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    return session->frame.DiscTimeline(*out) ? S_OK : S_FALSE;
}

disc360_result disc360_dvd_session_next_audio(disc360_dvd_session* session)
{
    if (!session) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    if (session->switchingAudio || session->frame.DiscTransitionPending()) return S_FALSE;
    session->switchingAudio = session->frame.RequestNextAudioTrack();
    return session->switchingAudio ? S_OK : S_FALSE;
}

disc360_result disc360_dvd_session_poll_audio(disc360_dvd_session* session)
{
    if (!session) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    if (!session->switchingAudio) return S_FALSE;
    const HRESULT result = session->frame.PollAudioTrack(session->paused);
    if (result != E_PENDING)
    {
        session->switchingAudio = false;
        if (result == S_OK) session->audio = true;
        if (FAILED(result)) session->status = result;
    }
    return result;
}

const char* disc360_dvd_session_track_language(disc360_dvd_session* session,
                                              int subtitle, unsigned track)
{
    return session && session->status == S_OK ? session->frame.TrackLanguage(subtitle != 0, track) : NULL;
}

disc360_result disc360_dvd_session_set_display_mode(disc360_dvd_session* session,
                                                    disc360_dvd_display_mode mode)
{
    if (!session || unsigned(mode) > DISC360_DVD_STOCK_ZOOM) return E_INVALIDARG;
    session->displayMode = mode;
    return S_OK;
}

disc360_result disc360_dvd_session_command(disc360_dvd_session* session, disc360_dvd_command command)
{
    const DvdMenuCommand commands[] = {
        DvdMenuUp, DvdMenuDown, DvdMenuLeft, DvdMenuRight, DvdMenuActivate,
        DvdMenuRoot, DvdMenuTitle, DvdMenuContinue, DvdMenuPreviousChapter, DvdMenuNextChapter,
        DvdMenuSeekBackward, DvdMenuSeekForward, DvdMenuNextAngle, DvdMenuRepeatAB
    };
    const unsigned index = static_cast<unsigned>(command);
    if (!session || index >= ARRAYSIZE(commands)) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    if (session->switchingAudio) return S_FALSE;
    return session->frame.DiscMenuInput(commands[index]) ? S_OK : S_FALSE;
}
