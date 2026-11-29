#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <lib360disc/dvd_session.h>

namespace
{
    struct PcmClock
    {
        CRITICAL_SECTION lock;
        uint64_t played;
        uint32_t lengths[32], head, queued, rate, remainder;
        DWORD updated;
        bool paused;

        void Advance()
        {
            const DWORD now = GetTickCount();
            if (!paused)
            {
                const uint64_t scaled = uint64_t(now - updated) * rate + remainder;
                uint64_t ready = scaled / 1000;
                remainder = scaled % 1000;
                while (queued && ready)
                {
                    const uint32_t used = ready < lengths[head] ? uint32_t(ready) : lengths[head];
                    lengths[head] -= used;
                    played += used;
                    ready -= used;
                    if (!lengths[head])
                    {
                        head = (head + 1) % ARRAYSIZE(lengths);
                        --queued;
                    }
                }
            }
            updated = now;
        }
    };

    struct Stats
    {
        unsigned pictures, width, height;
        volatile LONG audioBuffers;
    };

    struct MixerStream
    {
        PcmClock clock;
        Stats* stats;
    };

    disc360_result OpenPcm(void* context, uint32_t rate, void** stream)
    {
        auto* mixer = static_cast<MixerStream*>(calloc(1, sizeof(MixerStream)));
        if (!mixer) return E_OUTOFMEMORY;
        InitializeCriticalSection(&mixer->clock.lock);
        mixer->clock.rate = rate;
        mixer->clock.updated = GetTickCount();
        mixer->clock.paused = true;
        mixer->stats = static_cast<Stats*>(context);
        *stream = mixer;
        return S_OK;
    }

    disc360_result SubmitPcm(void* stream, const int16_t* samples, uint32_t frames)
    {
        if (!samples || !frames) return E_INVALIDARG;
        auto& mixer = *static_cast<MixerStream*>(stream);
        auto& clock = mixer.clock;
        EnterCriticalSection(&clock.lock);
        clock.Advance();
        HRESULT result = E_FAIL;
        if (clock.queued < ARRAYSIZE(clock.lengths))
        {
            clock.lengths[(clock.head + clock.queued) % ARRAYSIZE(clock.lengths)] = frames;
            ++clock.queued;
            InterlockedIncrement(&mixer.stats->audioBuffers);
            result = S_OK;
        }
        LeaveCriticalSection(&clock.lock);
        return result;
    }

    void PlaybackState(void* stream, uint64_t* played, uint32_t* queued)
    {
        auto& clock = static_cast<MixerStream*>(stream)->clock;
        EnterCriticalSection(&clock.lock);
        clock.Advance();
        *played = clock.played;
        *queued = clock.queued;
        LeaveCriticalSection(&clock.lock);
    }

    disc360_result Pause(void* stream, int paused)
    {
        auto& clock = static_cast<MixerStream*>(stream)->clock;
        EnterCriticalSection(&clock.lock);
        clock.Advance();
        clock.paused = paused != 0;
        LeaveCriticalSection(&clock.lock);
        return S_OK;
    }

    void ClosePcm(void* stream)
    {
        auto* mixer = static_cast<MixerStream*>(stream);
        DeleteCriticalSection(&mixer->clock.lock);
        free(mixer);
    }

    void Video(void* context, const disc360_dvd_video_frame* frame)
    {
        auto& stats = *static_cast<Stats*>(context);
        if (!frame->planes[0]) return;
        ++stats.pictures;
        stats.width = frame->width;
        stats.height = frame->height;
    }
}

int main()
{
    Stats stats = {};
    const disc360_pcm_output pcm = {&stats, OpenPcm, SubmitPcm, PlaybackState, Pause, ClosePcm};
    disc360_dvd_session* session = NULL;
    auto result = disc360_dvd_session_open_sinks(0, 0, Video, &stats, &pcm, &session);
    const DWORD start = GetTickCount();
    DWORD previous = start;
    while (result == S_OK && stats.pictures < 120 && GetTickCount() - start < 10000)
    {
        Sleep(5);
        const DWORD now = GetTickCount();
        result = disc360_dvd_session_update(session, (now - previous) / 1000.0, 0, NULL, NULL, NULL);
        previous = now;
    }
    disc360_dvd_session_close(session);
    char message[128];
    sprintf_s(message, sizeof(message), "Decoded DVD: %u pictures (%ux%u), %ld PCM buffers, result 0x%08X\n",
              stats.pictures, stats.width, stats.height, stats.audioBuffers, unsigned(result));
    OutputDebugStringA(message);
    return result;
}
