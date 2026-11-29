#pragma once

#include <lib360disc/cdda.h>

disc360_result OpenCdda(uint32_t first_track, const disc360_toc* expected,
                        const disc360_pcm_output* output, disc360_cdda** out);
