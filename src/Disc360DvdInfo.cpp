#include "XboxDvdStream.h"
#include <lib360disc/dvd_info.h>
#include <dvdread/ifo_read.h>

namespace
{
    unsigned Bcd(unsigned value)
    {
        return (value >> 4) * 10 + (value & 15);
    }

    void Language(char (&out)[3], unsigned code)
    {
        const unsigned first = code >> 8, second = code & 255;
        if (first >= 'a' && first <= 'z' && second >= 'a' && second <= 'z')
        {
            out[0] = char(first);
            out[1] = char(second);
        }
    }

    bool ReadTitle(const ifo_handle_t& vts, const title_info_t& title, disc360_dvd_info& info)
    {
        if (!vts.vtsi_mat || !vts.vts_ptt_srpt || !vts.vts_pgcit || !title.vts_ttn ||
            title.vts_ttn > vts.vts_ptt_srpt->nr_of_srpts)
            return false;
        const auto& parts = vts.vts_ptt_srpt->title[title.vts_ttn - 1];
        if (!parts.nr_of_ptts || !parts.ptt) return false;

        unsigned duration = 0, audioMask = 0, subtitleMask = 0;
        bool valid = false;
        for (unsigned i = 0; i < parts.nr_of_ptts; ++i)
        {
            const unsigned chain = parts.ptt[i].pgcn;
            if (!chain || chain > vts.vts_pgcit->nr_of_pgci_srp) continue;
            const pgc_t* pgc = vts.vts_pgcit->pgci_srp[chain - 1].pgc;
            if (!pgc) continue;
            bool seen = false;
            for (unsigned earlier = 0; earlier < i; ++earlier)
                if (parts.ptt[earlier].pgcn == chain) { seen = true; break; }
            if (seen) continue;
            valid = true;
            const dvd_time_t& time = pgc->playback_time;
            duration += Bcd(time.hour) * 3600 + Bcd(time.minute) * 60 + Bcd(time.second);
            for (unsigned j = 0; j < DISC360_DVD_MAX_AUDIO; ++j)
                if (pgc->audio_control[j] & 0x8000) audioMask |= 1u << j;
            for (unsigned j = 0; j < DISC360_DVD_MAX_SUBTITLES; ++j)
                if (pgc->subp_control[j] & 0x80000000u) subtitleMask |= 1u << j;
        }
        if (!valid) return false;

        info.chapters = parts.nr_of_ptts;
        info.angles = title.nr_of_angles;
        info.duration_seconds = duration;
        const auto& mat = *vts.vtsi_mat;
        const auto& video = mat.vts_video_attr;
        const unsigned widths[] = {720, 704, 352, 352};
        info.pal = video.video_format == 1;
        info.widescreen = video.display_aspect_ratio == 3;
        info.mpeg_version = video.mpeg_version + 1;
        info.width = widths[video.picture_size];
        info.height = (info.pal ? 576 : 480) / (video.picture_size == 3 ? 2 : 1);
        for (unsigned i = 0; i < mat.nr_of_vts_audio_streams && i < DISC360_DVD_MAX_AUDIO; ++i)
        {
            if (!(audioMask & (1u << i))) continue;
            auto& stream = info.audio[info.audio_count++];
            const auto& attr = mat.vts_audio_attr[i];
            stream.slot = i + 1;
            stream.codec = attr.audio_format;
            stream.channels = attr.channels + 1;
            if (attr.lang_type) Language(stream.language, attr.lang_code);
        }
        for (unsigned i = 0; i < mat.nr_of_vts_subp_streams && i < DISC360_DVD_MAX_SUBTITLES; ++i)
        {
            if (!(subtitleMask & (1u << i))) continue;
            auto& stream = info.subtitles[info.subtitle_count++];
            stream.slot = i + 1;
            Language(stream.language, mat.vts_subp_attr[i].lang_code);
        }
        return true;
    }
}

disc360_result disc360_dvd_probe(void)
{
    XboxDvdStream drive;
    if (!drive.Open()) return E_FAIL;
    dvd_reader_t* reader = DVDOpenStream(&drive, drive.ReaderCallbacks());
    if (!reader) return E_FAIL;
    ifo_handle_t* vmg = ifoOpen(reader, 0);
    const bool recognized = vmg && vmg->vmgi_mat && vmg->tt_srpt;
    if (vmg) ifoClose(vmg);
    DVDClose(reader);
    return recognized ? S_OK : S_FALSE;
}

disc360_result disc360_dvd_read_titles(disc360_dvd_info* info, uint32_t first_title,
                                     uint32_t count, disc360_dvd_info* entries)
{
    if (!info || !first_title || (count && !entries)) return E_INVALIDARG;
    *info = {};
    for (uint32_t i = 0; i < count; ++i) entries[i] = {};
    XboxDvdStream drive;
    if (!drive.Open()) return E_FAIL;
    dvd_reader_t* reader = DVDOpenStream(&drive, drive.ReaderCallbacks());
    if (!reader) return E_FAIL;
    ifo_handle_t* vmg = ifoOpen(reader, 0);
    if (!vmg || !vmg->tt_srpt)
    {
        if (vmg) ifoClose(vmg);
        DVDClose(reader);
        return E_FAIL;
    }
    info->titles = vmg->tt_srpt->nr_of_srpts;
    // Open each title set only once, even if VMG interleaves its titles.
    for (unsigned set = 1; set <= 99; ++set)
    {
        ifo_handle_t* vts = NULL;
        for (unsigned i = 0; i < info->titles; ++i)
        {
            const auto& title = vmg->tt_srpt->title[i];
            if (title.title_set_nr != set) continue;
            if (!vts) vts = ifoOpen(reader, set);
            if (!vts) break;
            disc360_dvd_info candidate = {};
            if (!ReadTitle(*vts, title, candidate)) continue;
            candidate.titles = info->titles;
            candidate.main_title = i + 1;
            if (candidate.main_title >= first_title && candidate.main_title - first_title < count)
                entries[candidate.main_title - first_title] = candidate;
            if (!info->main_title || candidate.duration_seconds > info->duration_seconds ||
                (candidate.duration_seconds == info->duration_seconds && i + 1 < info->main_title))
            {
                *info = candidate;
            }
        }
        if (vts) ifoClose(vts);
    }
    ifoClose(vmg);
    DVDClose(reader);
    return S_OK;
}

disc360_result disc360_dvd_read_info(disc360_dvd_info* info)
{
    return disc360_dvd_read_titles(info, 1, 0, NULL);
}
