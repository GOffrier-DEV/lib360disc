#include "CdRip.h"

disc360_accuraterip_id IdentifyAccurateRip(const XboxOpticalDrive::CdAudioProbe& disc)
{
    const unsigned leadout = disc.tracks[disc.audioTracks - 1].end;
    disc360_accuraterip_id id = {leadout, leadout * (disc.audioTracks + 1), 0};
    unsigned digits = 0;
    for (unsigned i = 0; i < disc.audioTracks; ++i)
    {
        const unsigned lba = disc.tracks[i].start;
        id.first += lba;
        id.second += (lba ? lba : 1) * (i + 1);
        for (unsigned seconds = (lba + 150) / 75; seconds; seconds /= 10)
            digits += seconds % 10;
    }
    const unsigned duration = (leadout + 150) / 75 - (disc.tracks[0].start + 150) / 75;
    id.cddb = ((digits % 255) << 24) | (duration << 8) | disc.audioTracks;
    return id;
}

HANDLE StartCdThread(DWORD (WINAPI* function)(void*), void* context, unsigned processor, unsigned stack)
{
    // The size is given because the default is the host title's.
    HANDLE thread = CreateThread(NULL, stack, function, context, CREATE_SUSPENDED, NULL);
    if (!thread) return NULL;
    if (processor) XSetThreadProcessor(thread, processor);
    ResumeThread(thread);
    return thread;
}
