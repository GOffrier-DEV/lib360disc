#include <xtl.h>
#include "Disc360CddaInternal.h"
#include <stdlib.h>
#include <string.h>

struct disc360_cdda
{
    disc360_drive* drive;
    disc360_pcm_output output;
    disc360_toc toc;
    disc360_cdda_state state;
    CRITICAL_SECTION lock;
    HANDLE stop, wake, thread;
    HRESULT result;
    unsigned target, sector;
    bool seek, paused;
    unsigned gain;              // 0..256
    bool shuffle, repeat;
    bool played[DISC360_MAX_TRACKS];
    unsigned random;
    // PCM as read, before gain, by its frame number since open: queued up to
    // written, heard up to heard. streamBase is the current stream's first.
    int16_t* history;
    uint64_t written, heard, streamBase;
};

namespace
{
    const unsigned Batch = 12, Slots = 4, SamplesPerSector = DISC360_CDDA_SECTOR_BYTES / 4;
    const unsigned History = 65536; // frames; more than the queued buffers hold

    unsigned NextAudio(const disc360_toc& toc, unsigned index)
    {
        while (index < toc.count &&
               (toc.tracks[index].is_data || toc.tracks[index].end_lba <= toc.tracks[index].start_lba))
            ++index;
        return index;
    }

    bool SameToc(const disc360_toc& left, const disc360_toc& right)
    {
        if (left.count != right.count) return false;
        for (unsigned i = 0; i < left.count; ++i)
        {
            const auto& a = left.tracks[i];
            const auto& b = right.tracks[i];
            if (a.number != b.number || a.start_lba != b.start_lba ||
                a.end_lba != b.end_lba || a.is_data != b.is_data) return false;
        }
        return true;
    }

    // The track after `current`; toc.count at the end of the disc. The caller
    // holds the lock.
    unsigned Following(disc360_cdda& player, unsigned current)
    {
        const disc360_toc& toc = player.toc;
        if (!player.shuffle)
        {
            const unsigned next = NextAudio(toc, current + 1);
            return next == toc.count && player.repeat ? NextAudio(toc, 0) : next;
        }
        player.played[current] = true;
        for (int pass = 0; pass < 2; ++pass)
        {
            unsigned left[DISC360_MAX_TRACKS], count = 0;
            for (unsigned i = NextAudio(toc, 0); i < toc.count; i = NextAudio(toc, i + 1))
                if (!player.played[i]) left[count++] = i;
            if (count)
            {
                player.random = player.random * 1664525u + 1013904223u;
                return left[(player.random >> 16) % count];
            }
            if (!player.repeat) break;
            memset(player.played, 0, sizeof(player.played));
            player.played[current] = true;
        }
        // A one-track disc on repeat has nothing else to pick.
        return player.repeat ? current : toc.count;
    }

    HRESULT Play(disc360_cdda& player)
    {
        const auto& output = player.output;
        void* stream = NULL;
        bool streamOpen = false;
        HRESULT result = S_OK;
        const unsigned bufferBytes = Batch * DISC360_CDDA_SECTOR_BYTES;
        BYTE* storage = static_cast<BYTE*>(malloc(Slots * bufferBytes + 15));
        if (!storage && SUCCEEDED(result)) result = E_OUTOFMEMORY;
        BYTE* pcm = reinterpret_cast<BYTE*>((reinterpret_cast<uintptr_t>(storage) + 15) & ~uintptr_t(15));
        unsigned track = 0, readLba = 0, startSector = 0, next = 0;
        UINT64 sampleBase = 0, lastSamples = 0;
        DWORD lastProgress = GetTickCount();
        DWORD lastTrayCheck = lastProgress;
        unsigned restarts = 0;
        bool started = false, ended = false;
        HANDLE wait[] = {player.stop, player.wake};

        while (SUCCEEDED(result) && WaitForSingleObject(player.stop, 0) != WAIT_OBJECT_0)
        {
            const DWORD tick = GetTickCount();
            if (tick - lastTrayCheck >= 250)
            {
                lastTrayCheck = tick;
                disc360_tray_state tray;
                if (disc360_drive_get_tray_state(&tray) == S_OK &&
                    (tray == DISC360_TRAY_OPENING || tray == DISC360_TRAY_OPEN ||
                     tray == DISC360_TRAY_CLOSING))
                {
                    result = HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
                    break;
                }
            }
            EnterCriticalSection(&player.lock);
            const bool seek = player.seek;
            const bool paused = player.paused;
            if (seek)
            {
                track = player.target;
                startSector = player.sector;
                player.seek = false;
            }
            LeaveCriticalSection(&player.lock);
            if (seek)
            {
                if (streamOpen) output.close(stream);
                stream = NULL;
                result = output.open(output.context, 44100, &stream);
                streamOpen = result == S_OK;
                if (!streamOpen) { if (SUCCEEDED(result)) result = E_FAIL; break; }
                readLba = player.toc.tracks[track].start_lba + startSector;
                // What the old stream had queued is never heard.
                EnterCriticalSection(&player.lock);
                player.streamBase = player.heard = player.written;
                LeaveCriticalSection(&player.lock);
                sampleBase = lastSamples = next = restarts = 0;
                started = ended = false;
            }
            if (!streamOpen) break; // Open always queues an initial seek.
            const auto& range = player.toc.tracks[track];
            uint64_t samples = 0;
            uint32_t queued = 0;
            output.get_state(stream, &samples, &queued);
            const unsigned duration = range.end_lba - range.start_lba;
            const UINT64 position = startSector + (samples - sampleBase) / SamplesPerSector;
            EnterCriticalSection(&player.lock);
            player.heard = player.streamBase + samples < player.written ? player.streamBase + samples
                                                                       : player.written;
            player.state = {range.number, position < duration ? unsigned(position) : duration,
                            duration, paused, ended};
            LeaveCriticalSection(&player.lock);
            if (paused && started)
            {
                result = output.set_paused(stream, 1);
                started = false;
            }
            if (FAILED(result)) break;
            if (paused || ended)
            {
                WaitForMultipleObjects(ARRAYSIZE(wait), wait, FALSE, 500);
                continue;
            }
            if (!started && queued)
            {
                result = output.set_paused(stream, 0);
                if (FAILED(result)) break;
                started = true;
                lastProgress = GetTickCount();
                restarts = 0;
            }
            const DWORD now = GetTickCount();
            if (!queued || samples != lastSamples)
            {
                lastSamples = samples;
                lastProgress = now;
                restarts = 0;
            }
            else if (started && now - lastProgress >= (restarts ? 750u : 250u))
            {
                if (restarts == 3)
                {
                    result = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
                    break;
                }
                result = output.set_paused(stream, 1);
                if (SUCCEEDED(result)) result = output.set_paused(stream, 0);
                if (FAILED(result)) break;
                ++restarts;
                lastProgress = now;
            }
            if (readLba == range.end_lba && !queued)
            {
                EnterCriticalSection(&player.lock);
                const unsigned following = Following(player, track);
                LeaveCriticalSection(&player.lock);
                ended = following == player.toc.count;
                if (!ended)
                {
                    track = following;
                    startSector = 0;
                    sampleBase = samples;
                    readLba = player.toc.tracks[track].start_lba;
                }
                continue;
            }
            if (readLba == range.end_lba || queued >= Slots)
            {
                WaitForMultipleObjects(ARRAYSIZE(wait), wait, FALSE, 5);
                continue;
            }
            const unsigned remaining = range.end_lba - readLba;
            const unsigned sectors = remaining < Batch ? remaining : Batch;
            BYTE* buffer = pcm + next * bufferBytes;
            uint32_t bytes = 0;
            result = disc360_drive_read_cdda(player.drive, readLba, sectors, buffer, bufferBytes, &bytes);
            if (result != S_OK) { if (SUCCEEDED(result)) result = E_FAIL; break; }
            for (unsigned i = 0; i < bytes; i += 2)
            {
                const BYTE first = buffer[i];
                buffer[i] = buffer[i + 1];
                buffer[i + 1] = first;
            }
            EnterCriticalSection(&player.lock);
            const int gain = int(player.gain);
            for (unsigned i = 0; i < bytes / 4; ++i)
                memcpy(player.history + 2 * unsigned(player.written++ % History), buffer + 4 * i, 4);
            LeaveCriticalSection(&player.lock);
            if (gain < 256)
            {
                int16_t* values = reinterpret_cast<int16_t*>(buffer);
                for (unsigned i = 0; i < bytes / 2; ++i)
                    values[i] = int16_t((values[i] * gain) >> 8);
            }
            result = output.submit(stream, reinterpret_cast<const int16_t*>(buffer), bytes / 4);
            if (result != S_OK) { if (SUCCEEDED(result)) result = E_FAIL; break; }
            readLba += sectors;
            next = (next + 1) % Slots;
        }
        if (streamOpen) output.close(stream);
        free(storage);
        return result;
    }

    DWORD WINAPI Worker(void* context)
    {
        auto& player = *static_cast<disc360_cdda*>(context);
        const HRESULT result = Play(player);
        EnterCriticalSection(&player.lock);
        player.result = result;
        LeaveCriticalSection(&player.lock);
        return 0;
    }
}

disc360_result OpenCdda(uint32_t first_track, const disc360_toc* expected,
                        const disc360_pcm_output* output, disc360_cdda** out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!output || !output->open || !output->submit || !output->get_state ||
        !output->set_paused || !output->close) return E_INVALIDARG;
    auto* player = static_cast<disc360_cdda*>(calloc(1, sizeof(disc360_cdda)));
    if (!player) return E_OUTOFMEMORY;
    InitializeCriticalSection(&player->lock);
    player->output = *output;
    player->gain = 256;
    player->random = GetTickCount();
    player->history = static_cast<int16_t*>(malloc(History * 4));
    HRESULT result = player->history ? disc360_drive_open(&player->drive) : E_OUTOFMEMORY;
    if (result == S_OK) result = disc360_drive_read_toc(player->drive, &player->toc);
    if (result == S_OK && expected)
    {
        disc360_tray_state tray = DISC360_TRAY_UNKNOWN;
        disc360_drive_get_tray_state(&tray);
        if (!SameToc(*expected, player->toc) ||
            (tray != DISC360_TRAY_UNKNOWN && tray != DISC360_TRAY_CLOSED))
            result = HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
    }
    if (result == S_OK)
    {
        unsigned index = NextAudio(player->toc, 0);
        if (index == player->toc.count) result = S_FALSE;
        else
        {
            while (first_track && index < player->toc.count && player->toc.tracks[index].number != first_track)
                index = NextAudio(player->toc, index + 1);
            if (index == player->toc.count) result = E_INVALIDARG;
            else
            {
                const auto& range = player->toc.tracks[index];
                player->state = {range.number, 0, range.end_lba - range.start_lba, 0, 0};
                player->target = index;
                player->seek = true;
                player->stop = CreateEvent(NULL, TRUE, FALSE, NULL);
                if (player->stop) player->wake = CreateEvent(NULL, FALSE, FALSE, NULL);
                if (player->stop && player->wake)
                    player->thread = CreateThread(NULL, 0, Worker, player, 0, NULL);
                if (!player->thread) result = E_FAIL;
            }
        }
    }
    if (result == S_OK) *out = player;
    else disc360_cdda_close(player);
    return result;
}

disc360_result disc360_cdda_open_with_output(uint32_t first_track, const disc360_pcm_output* output,
                                              disc360_cdda** out)
{
    return OpenCdda(first_track, NULL, output, out);
}

void disc360_cdda_close(disc360_cdda* player)
{
    if (!player) return;
    if (player->thread)
    {
        SetEvent(player->stop);
        WaitForSingleObject(player->thread, INFINITE);
        CloseHandle(player->thread);
    }
    if (player->stop) CloseHandle(player->stop);
    if (player->wake) CloseHandle(player->wake);
    disc360_drive_close(player->drive);
    DeleteCriticalSection(&player->lock);
    free(player->history);
    free(player);
}

disc360_result disc360_cdda_get_toc(disc360_cdda* player, disc360_toc* toc)
{
    if (!player || !toc) return E_INVALIDARG;
    *toc = player->toc;
    return S_OK;
}

disc360_result disc360_cdda_get_state(disc360_cdda* player, disc360_cdda_state* state)
{
    if (!player || !state) return E_INVALIDARG;
    EnterCriticalSection(&player->lock);
    *state = player->state;
    const HRESULT result = player->result;
    LeaveCriticalSection(&player->lock);
    return result;
}

disc360_result disc360_cdda_pause(disc360_cdda* player, int paused)
{
    if (!player) return E_INVALIDARG;
    EnterCriticalSection(&player->lock);
    player->paused = paused != 0;
    const HRESULT result = player->result;
    LeaveCriticalSection(&player->lock);
    SetEvent(player->wake);
    return result;
}

disc360_result disc360_cdda_seek(disc360_cdda* player, uint32_t track, uint32_t sector)
{
    if (!player || !track) return E_INVALIDARG;
    for (unsigned i = NextAudio(player->toc, 0); i < player->toc.count; i = NextAudio(player->toc, i + 1))
    {
        const auto& range = player->toc.tracks[i];
        if (range.number != track) continue;
        if (sector >= range.end_lba - range.start_lba) return E_INVALIDARG;
        EnterCriticalSection(&player->lock);
        player->target = i;
        player->sector = sector;
        player->seek = true;
        const HRESULT result = player->result;
        LeaveCriticalSection(&player->lock);
        SetEvent(player->wake);
        return result;
    }
    return E_INVALIDARG;
}

disc360_result disc360_cdda_set_volume(disc360_cdda* player, float volume)
{
    if (!player || !(volume >= 0.0f && volume <= 1.0f)) return E_INVALIDARG;
    EnterCriticalSection(&player->lock);
    player->gain = unsigned(volume * 256.0f + 0.5f);
    LeaveCriticalSection(&player->lock);
    return S_OK;
}

uint32_t disc360_cdda_read_played(disc360_cdda* player, uint64_t* cursor, int16_t* stereo,
                                  uint32_t max_frames)
{
    if (!player || !cursor || !stereo) return 0;
    if (max_frames > History) max_frames = History;
    EnterCriticalSection(&player->lock);
    const uint64_t end = player->heard;
    const uint64_t oldest = player->written > History ? player->written - History : 0;
    uint64_t from = *cursor < end ? *cursor : end;
    if (from < oldest) from = oldest < end ? oldest : end;
    if (end - from > max_frames) from = end - max_frames;
    const uint32_t frames = uint32_t(end - from);
    for (uint32_t i = 0; i < frames; ++i)
        memcpy(stereo + 2 * i, player->history + 2 * unsigned((from + i) % History), 4);
    *cursor = end;
    LeaveCriticalSection(&player->lock);
    return frames;
}

disc360_result disc360_cdda_set_mode(disc360_cdda* player, int shuffle, int repeat)
{
    if (!player) return E_INVALIDARG;
    EnterCriticalSection(&player->lock);
    if (player->shuffle != (shuffle != 0)) memset(player->played, 0, sizeof(player->played));
    player->shuffle = shuffle != 0;
    player->repeat = repeat != 0;
    LeaveCriticalSection(&player->lock);
    return S_OK;
}
