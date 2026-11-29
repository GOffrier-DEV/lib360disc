#include "config.h"
#include <dvdnav/dvdnav.h>
#include "vm/decoder.h"
#include "vm/vm.h"
#include "dvdnav_internal.h"

/* Called by the DVD reader thread. Describe a title only when the current
 * PGC's clock runs through all its chapters once, in order. The IFO is
 * already loaded by the VM; this does not open the drive or read from it. */
unsigned dvdnav_xbox_chapter_ends(dvdnav_t *nav, unsigned title, uint64_t *ends, unsigned capacity)
{
    const vm_t *vm = nav->vm;
    const dvd_state_t *state = &vm->state;
    const pgc_t *pgc = state->pgc;
    if (state->domain != DVD_DOMAIN_VTSTitle || !vm->vmgi || !vm->vmgi->tt_srpt ||
        !vm->vtsi || !vm->vtsi->vts_ptt_srpt || !pgc || !pgc->program_map ||
        !pgc->cell_playback || pgc->pg_playback_mode ||
        !title || title > vm->vmgi->tt_srpt->nr_of_srpts)
        return 0;

    const title_info_t *entry = &vm->vmgi->tt_srpt->title[title - 1];
    const vts_ptt_srpt_t *table = vm->vtsi->vts_ptt_srpt;
    if (entry->title_set_nr != state->vtsN || !entry->vts_ttn ||
        entry->vts_ttn > table->nr_of_srpts)
        return 0;
    const ttu_t *parts = &table->title[entry->vts_ttn - 1];
    const unsigned count = parts->nr_of_ptts;
    if (!count || count > capacity || count != entry->nr_of_ptts || count != pgc->nr_of_programs ||
        !parts->ptt || pgc->program_map[0] != 1)
        return 0;

    uint64_t elapsed = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (parts->ptt[i].pgcn != state->pgcN || parts->ptt[i].pgn != i + 1)
            return 0;
        const unsigned start = pgc->program_map[i];
        const unsigned end = i + 1 < count ? pgc->program_map[i + 1] : pgc->nr_of_cells + 1;
        if (!start || start >= end || end > pgc->nr_of_cells + 1)
            return 0;
        uint64_t duration = 0;
        for (unsigned j = start; j < end; ++j) {
            const cell_playback_t *cell = &pgc->cell_playback[j - 1];
            if (cell->block_type != BLOCK_TYPE_ANGLE_BLOCK || cell->block_mode == BLOCK_MODE_FIRST_CELL)
                duration += dvdnav_convert_time(&cell->playback_time);
        }
        if (!duration)
            return 0;
        elapsed += duration;
        ends[i] = elapsed;
    }
    return count;
}
