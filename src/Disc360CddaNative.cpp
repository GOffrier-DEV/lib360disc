#include <xtl.h>
#include "Disc360CddaInternal.h"

disc360_result disc360_cdda_open(uint32_t first_track, disc360_cdda** out)
{
    return OpenCdda(first_track, NULL, disc360_xaudio2_output(), out);
}

disc360_result disc360_cdda_open_checked(uint32_t first_track, const disc360_toc* expected,
                                        disc360_cdda** out)
{
    if (!expected || !expected->count || expected->count > DISC360_MAX_TRACKS)
    {
        if (out) *out = NULL;
        return E_INVALIDARG;
    }
    return OpenCdda(first_track, expected, disc360_xaudio2_output(), out);
}
