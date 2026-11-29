#include <lib360disc/cdda.h>

disc360_result disc360_cdda_open(uint32_t first_track, disc360_cdda** out)
{
    return disc360_cdda_open_with_output(first_track, disc360_xaudio2_output(), out);
}
