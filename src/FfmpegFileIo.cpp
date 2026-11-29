#include "FfmpegFileIo.h"
#include <errno.h>

extern "C" {
#include <libavformat/avio.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

namespace
{
    disc360_dvd_nav* Input(AVIOContext* io)
    {
        return io ? static_cast<disc360_dvd_nav*>(io->opaque) : NULL;
    }

    int ReadPacket(void* input, uint8_t* data, int size)
    {
        const int result = ReadDvdNavInput(static_cast<disc360_dvd_nav*>(input), data, size);
        return result == DvdNavEnd ? AVERROR_EOF : result == DvdNavIoError ? AVERROR(EIO) : result;
    }
}

AVIOContext* CreateFfmpegDiscIo(FfmpegReadStats* stats, HRESULT& status, int32_t title, int32_t chapter)
{
    status = E_OUTOFMEMORY;
    auto* buffer = static_cast<uint8_t*>(av_malloc(DvdNavChunkSize));
    if (!buffer) return NULL;
    auto* input = CreateDvdNavInput(stats, status, title, chapter);
    if (!input)
    {
        av_free(buffer);
        return NULL;
    }
    auto* io = avio_alloc_context(buffer, DvdNavChunkSize, 0, input, ReadPacket, NULL, NULL);
    if (!io)
    {
        DestroyDvdNavInput(input);
        av_free(buffer);
        status = E_OUTOFMEMORY;
    }
    return io;
}

void FfmpegDiscLocation(AVIOContext* io, unsigned& title, unsigned& chapter)
{
    ReadDvdNavLocation(Input(io), title, chapter);
}

bool FfmpegDiscTimeline(AVIOContext* io, int64_t videoPts, disc360_dvd_timeline& out)
{
    return ReadDvdNavTimeline(Input(io), videoPts, out);
}

bool ResumeFfmpegDiscWait(AVIOContext* io, bool acknowledge)
{
    if (!ResumeDvdNavWait(Input(io), acknowledge)) return false;
    if (acknowledge)
    {
        avio_flush(io);
        io->eof_reached = io->error = 0;
    }
    return true;
}

bool FfmpegDiscBoundaryPending(AVIOContext* io)
{
    return DvdNavBoundaryPending(Input(io));
}

bool FfmpegDiscUserJumpPending(AVIOContext* io)
{
    return DvdNavUserJumpPending(Input(io));
}

DvdMenuState FfmpegDiscMenuState(AVIOContext* io, int64_t videoPts)
{
    return ReadDvdNavMenu(Input(io), videoPts);
}

bool QueueFfmpegDiscMenu(AVIOContext* io, DvdMenuCommand command, int64_t videoPts)
{
    return QueueDvdNavMenu(Input(io), command, videoPts);
}

double FfmpegDiscDuration(AVIOContext* io)
{
    return ReadDvdNavDuration(Input(io));
}

unsigned FfmpegDiscLanguage(AVIOContext* io, bool subtitle, unsigned physical)
{
    return ReadDvdNavLanguage(Input(io), subtitle, physical);
}

int FfmpegDiscAudioStream(AVIOContext* io)
{
    return ReadDvdNavAudioStream(Input(io));
}

bool FfmpegDiscSubtitlePalette(AVIOContext* io, uint32_t (&palette)[16])
{
    return ReadDvdNavSubtitlePalette(Input(io), palette);
}

void DestroyFfmpegFileIo(AVIOContext** io)
{
    if (!io || !*io)
        return;

    // FFmpeg may have replaced the original buffer during probing.
    DestroyDvdNavInput(Input(*io));
    av_freep(&(*io)->buffer);
    avio_context_free(io);
}
