#include "CdRip.h"
#include <lib360disc/cd_extract.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>

struct disc360_cd_extract
{
    disc360_toc toc;
    XboxOpticalDrive::CdAudioProbe disc;
    CdMetadata metadata;
    disc360_accuraterip_crc crc[DISC360_MAX_TRACKS];
    disc360_accuraterip_id discId;
    unsigned totalFrames;
    unsigned count, selection[DISC360_MAX_TRACKS];
    char paths[DISC360_MAX_TRACKS][MAX_PATH];
    bool flac;
    int offset;
    char directory[MAX_PATH];
    HANDLE cancel, thread;
    volatile LONG completed, progress;
    HRESULT result;
};

namespace
{
    const unsigned SamplesPerSector = DISC360_CDDA_SECTOR_BYTES / 4;
    const int MaxOffset = 10 * SamplesPerSector;
    volatile LONG activeExtract;

    template <size_t N>
    void CopyTagField(char (&to)[N], const char (&from)[N])
    {
        memcpy(to, from, N);
        to[N - 1] = '\0';
    }

    bool ValidBasename(const char* name, size_t directoryLength)
    {
        const size_t length = strlen(name);
        if (!length || directoryLength + length + sizeof("\\.part") > MAX_PATH ||
            name[length - 1] == '.' || name[length - 1] == ' ' ||
            (length >= 5 && !_stricmp(name + length - 5, ".part")))
            return false;
        for (const unsigned char* c = reinterpret_cast<const unsigned char*>(name); *c; ++c)
            if (*c < 32 || strchr("\\/:*?\"<>|", *c)) return false;
        return true;
    }

    HRESULT Extract(disc360_cd_extract& job)
    {
        disc360_media_watch* rawWatch = NULL;
        HRESULT status = disc360_media_watch_open(&rawWatch);
        if (status != S_OK) return status;
        std::unique_ptr<disc360_media_watch, decltype(&disc360_media_watch_close)>
            watch(rawWatch, disc360_media_watch_close);
        disc360_media_state baseline;
        disc360_media_watch_poll(watch.get(), &baseline);
        XboxOpticalDrive drive;
        if (!drive.Open()) return E_FAIL;
        disc360_toc current = {};
        const HRESULT read = drive.ReadToc(current);
        if (read != S_OK) return read;
        if (current.count != job.toc.count ||
            memcmp(current.tracks, job.toc.tracks, current.count * sizeof(current.tracks[0])))
            return HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
        if (WaitForSingleObject(job.cancel, 0) == WAIT_OBJECT_0) return S_FALSE;
        if (!CreateDirectoryA(job.directory, NULL))
        {
            const DWORD failure = GetLastError();
            const DWORD attrs = GetFileAttributesA(job.directory);
            if (attrs == static_cast<DWORD>(-1) || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
                return HRESULT_FROM_WIN32(failure);
        }

        unsigned framesCompleted = 0;
        for (unsigned i = 0; i < job.count; ++i)
        {
            if (WaitForSingleObject(job.cancel, 0) == WAIT_OBJECT_0) return S_FALSE;
            const auto& track = job.disc.tracks[job.selection[i]];
            const HRESULT result = RipFlacTrack(drive, job.disc, job.selection[i], job.offset, job.cancel,
                job.paths[i], job.crc[i], framesCompleted, job.totalFrames, job.progress, job.metadata,
                job.flac, watch.get(), baseline.generation);
            if (result != S_OK)
                return WaitForSingleObject(job.cancel, 0) == WAIT_OBJECT_0 ? S_FALSE : result;
            framesCompleted += (track.end - track.start) * SamplesPerSector;
            InterlockedExchange(&job.progress,
                (track.number << 16) | (100 << 8) | (uint64_t(framesCompleted) * 100 / job.totalFrames));
            InterlockedExchange(&job.completed, i + 1);
        }
        return S_OK;
    }

    DWORD WINAPI Worker(void* context)
    {
        auto& job = *static_cast<disc360_cd_extract*>(context);
        job.result = Extract(job);
        return 0;
    }
}

disc360_result disc360_cd_extract_open_plan(const disc360_toc* toc,
                                            const disc360_cd_extract_plan* plan,
                                            disc360_cd_extract** out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!plan || (plan->format != DISC360_EXTRACT_FLAC && plan->format != DISC360_EXTRACT_WAV) ||
        (plan->track_count && !plan->tracks) || plan->track_count > DISC360_MAX_TRACKS)
        return E_INVALIDARG;
    const auto* options = &plan->options;
    if (!toc || !options || !options->directory || !*options->directory ||
        !toc->count || toc->count > DISC360_MAX_TRACKS ||
        options->sample_offset < -MaxOffset || options->sample_offset > MaxOffset ||
        strlen(options->directory) >= MAX_PATH - sizeof("\\track99.flac.part"))
        return E_INVALIDARG;
    for (unsigned i = 0; i < toc->count; ++i)
    {
        const auto& track = toc->tracks[i];
        if (!track.number || track.number > DISC360_MAX_TRACKS || track.start_lba >= track.end_lba ||
            track.end_lba > (INT32_MAX - MaxOffset - 55 * SamplesPerSector) / SamplesPerSector ||
            (i && (track.number <= toc->tracks[i - 1].number || track.start_lba < toc->tracks[i - 1].end_lba)))
            return E_INVALIDARG;
    }
    if (InterlockedCompareExchange(&activeExtract, 1, 0)) return HRESULT_FROM_WIN32(ERROR_BUSY);
    auto* job = static_cast<disc360_cd_extract*>(calloc(1, sizeof(disc360_cd_extract)));
    if (!job)
    {
        InterlockedExchange(&activeExtract, 0);
        return E_OUTOFMEMORY;
    }
    job->toc = *toc;
    job->offset = options->sample_offset;
    strcpy_s(job->directory, sizeof(job->directory), options->directory);
    for (unsigned i = 0; i < toc->count; ++i)
    {
        const auto& track = toc->tracks[i];
        if (track.is_data) ++job->disc.dataTracks;
        else
        {
            job->disc.tracks[job->disc.audioTracks++] = {track.start_lba, track.end_lba, track.number};
        }
    }
    if (!job->disc.audioTracks)
    {
        disc360_cd_extract_close(job);
        return E_INVALIDARG;
    }
    if (!job->disc.dataTracks) job->discId = IdentifyAccurateRip(job->disc);
    job->flac = plan->format == DISC360_EXTRACT_FLAC;
    job->count = plan->track_count ? plan->track_count : job->disc.audioTracks;
    bool used[DISC360_MAX_TRACKS] = {};
    for (unsigned i = 0; i < job->count; ++i)
    {
        unsigned index = i;
        const char* name = NULL;
        if (plan->track_count)
        {
            index = 0;
            while (index < job->disc.audioTracks &&
                   job->disc.tracks[index].number != plan->tracks[i].number) ++index;
            name = plan->tracks[i].filename;
        }
        if (index >= job->disc.audioTracks || used[index] ||
            (name && !ValidBasename(name, strlen(job->directory))))
        {
            disc360_cd_extract_close(job);
            return E_INVALIDARG;
        }
        used[index] = true;
        job->selection[i] = index;
        const auto& track = job->disc.tracks[index];
        job->totalFrames += (track.end - track.start) * SamplesPerSector;
        if (name) sprintf_s(job->paths[i], MAX_PATH, "%s\\%s", job->directory, name);
        else sprintf_s(job->paths[i], MAX_PATH, "%s\\track%02u.%s", job->directory,
                       track.number, job->flac ? "flac" : "wav");
        for (unsigned previous = 0; previous < i; ++previous)
        {
            if (_stricmp(job->paths[previous], job->paths[i])) continue;
            disc360_cd_extract_close(job);
            return E_INVALIDARG;
        }
    }
    if (const auto* metadata = options->metadata)
    {
        if (metadata->track_count != job->disc.audioTracks)
        {
            disc360_cd_extract_close(job);
            return E_INVALIDARG;
        }
        CopyTagField(job->metadata.album, metadata->album);
        CopyTagField(job->metadata.artist, metadata->artist);
        CopyTagField(job->metadata.date, metadata->date);
        CopyTagField(job->metadata.label, metadata->label);
        CopyTagField(job->metadata.catalog, metadata->catalog);
        CopyTagField(job->metadata.releaseId, metadata->release_id);
        CopyTagField(job->metadata.barcode, metadata->barcode);
        CopyTagField(job->metadata.country, metadata->country);
        CopyTagField(job->metadata.status, metadata->status);
        CopyTagField(job->metadata.media, metadata->media);
        CopyTagField(job->metadata.releaseGroupId, metadata->release_group_id);
        CopyTagField(job->metadata.packaging, metadata->packaging);
        CopyTagField(job->metadata.language, metadata->language);
        CopyTagField(job->metadata.script, metadata->script);
        CopyTagField(job->metadata.disambiguation, metadata->disambiguation);
        CopyTagField(job->metadata.genre, metadata->genre);
        CopyTagField(job->metadata.metadataSource, metadata->metadata_source);
        CopyTagField(job->metadata.cddbId, metadata->cddb_id);
        CopyTagField(job->metadata.album_artist_ids, metadata->album_artist_ids);
        CopyTagField(job->metadata.album_artist_sort, metadata->album_artist_sort);
        CopyTagField(job->metadata.album_sort, metadata->album_sort);
        CopyTagField(job->metadata.original_date, metadata->original_date);
        CopyTagField(job->metadata.release_type, metadata->release_type);
        CopyTagField(job->metadata.disc_subtitle, metadata->disc_subtitle);
        CopyTagField(job->metadata.labels, metadata->labels);
        CopyTagField(job->metadata.catalogs, metadata->catalogs);
        job->metadata.disc_total = metadata->disc_total;
        if (metadata->cover && metadata->cover_bytes && metadata->cover_bytes <= 8 * 1024 * 1024)
        {
            job->metadata.cover = static_cast<BYTE*>(malloc(metadata->cover_bytes));
            if (!job->metadata.cover)
            {
                disc360_cd_extract_close(job);
                return E_OUTOFMEMORY;
            }
            memcpy(job->metadata.cover, metadata->cover, metadata->cover_bytes);
            job->metadata.coverSize = metadata->cover_bytes;
            job->metadata.coverPng = metadata->cover_is_png != 0;
        }
        job->metadata.discNumber = metadata->disc_number;
        for (unsigned i = 0; i < metadata->track_count; ++i)
        {
            auto& to = job->metadata.tracks[i];
            const auto& from = metadata->tracks[i];
            CopyTagField(to.title, from.title);
            CopyTagField(to.artist, from.artist);
            CopyTagField(to.isrc, from.isrc);
            CopyTagField(to.track_id, from.track_id);
            CopyTagField(to.recording_id, from.recording_id);
            CopyTagField(to.artist_ids, from.artist_ids);
            CopyTagField(to.artists, from.artists);
            CopyTagField(to.artist_sort, from.artist_sort);
            CopyTagField(to.isrcs, from.isrcs);
            CopyTagField(to.composers, from.composers);
            CopyTagField(to.lyricists, from.lyricists);
            CopyTagField(to.producers, from.producers);
            CopyTagField(to.performers, from.performers);
            CopyTagField(to.writers, from.writers);
        }
    }
    job->cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (job->cancel) job->thread = CreateThread(NULL, 0, Worker, job, 0, NULL);
    if (!job->thread)
    {
        disc360_cd_extract_close(job);
        return E_FAIL;
    }
    *out = job;
    return S_OK;
}

disc360_result disc360_cd_extract_open(const disc360_toc* toc,
                                        const disc360_cd_extract_options* options,
                                        disc360_cd_extract** out)
{
    if (!options) return disc360_cd_extract_open_plan(toc, NULL, out);
    const disc360_cd_extract_plan plan = {*options, DISC360_EXTRACT_FLAC, NULL, 0};
    return disc360_cd_extract_open_plan(toc, &plan, out);
}

disc360_result disc360_cd_extract_get_state(disc360_cd_extract* job, disc360_cd_extract_state* state)
{
    if (!job || !state) return E_INVALIDARG;
    const bool finished = WaitForSingleObject(job->thread, 0) == WAIT_OBJECT_0;
    const unsigned completed = InterlockedCompareExchange(&job->completed, 0, 0);
    const unsigned progress = InterlockedCompareExchange(&job->progress, 0, 0);
    *state = {progress >> 16, (progress >> 8) & 255, progress & 255,
              completed, job->count, finished, finished ? job->result : E_PENDING};
    return S_OK;
}

disc360_result disc360_cd_extract_get_crc(disc360_cd_extract* job, uint32_t index,
                                          disc360_accuraterip_crc* crc)
{
    if (!job || !crc || index >= job->count) return E_INVALIDARG;
    if (index >= unsigned(InterlockedCompareExchange(&job->completed, 0, 0))) return S_FALSE;
    *crc = job->crc[index];
    return S_OK;
}

disc360_result disc360_cd_extract_get_track_report(disc360_cd_extract* job, uint32_t index,
                                                    disc360_cd_extract_track_report* report)
{
    if (!report) return E_INVALIDARG;
    disc360_accuraterip_crc crc;
    const auto result = disc360_cd_extract_get_crc(job, index, &crc);
    if (result != S_OK) return result;
    const unsigned audioIndex = job->selection[index];
    *report = {job->disc.tracks[audioIndex].number, audioIndex, job->offset, crc,
               !job->disc.dataTracks, job->discId};
    return S_OK;
}

void disc360_cd_extract_cancel(disc360_cd_extract* job)
{
    if (job && job->cancel) SetEvent(job->cancel);
}

void disc360_cd_extract_close(disc360_cd_extract* job)
{
    if (!job) return;
    disc360_cd_extract_cancel(job);
    if (job->thread)
    {
        WaitForSingleObject(job->thread, INFINITE);
        CloseHandle(job->thread);
    }
    if (job->cancel) CloseHandle(job->cancel);
    free(job->metadata.cover);
    free(job);
    InterlockedExchange(&activeExtract, 0);
}
