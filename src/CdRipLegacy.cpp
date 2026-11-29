#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <string>
#include <vector>
#include "CdRip.h"
extern "C" {
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
}
struct RipDeviceName
{
    USHORT length, maximumLength;
    const char* buffer;
};
extern "C" LONG NTAPI ObCreateSymbolicLink(const RipDeviceName*, const RipDeviceName*);
extern "C" LONG NTAPI ObDeleteSymbolicLink(const RipDeviceName*);

namespace
{
    const unsigned framesPerSector = 588;
    const unsigned offsetSearchSectors = 10;
    const unsigned offsetSearchFrames = offsetSearchSectors * framesPerSector;
    const char offsetTablePath[] = "game:\\drive-offsets.json";
    const char defaultOffsetTable[] =
        "{\r\n"
        "  \"PLDS / DG-16D4S / 0401\": 6,\r\n"
        "  \"PBDS / VAD6038-64930C / *\": 6\r\n"
        "}\r\n";

    bool ReadCdOffset(const CdDriveInfo& drive, int& offset)
    {
        if (!drive.vendor[0] || !drive.model[0]) return false;
        FILE* file = fopen(offsetTablePath, "rb");
        char text[8192];
        size_t size = sizeof(defaultOffsetTable) - 1;
        if (file)
        {
            size = fread(text, 1, sizeof(text) - 1, file);
            const bool complete = feof(file) && !ferror(file);
            fclose(file);
            if (!complete || memchr(text, 0, size)) return false;
            text[size] = '\0';
        }
        else
            memcpy(text, defaultOffsetTable, sizeof(defaultOffsetTable));
        char exact[40], wildcard[40];
        sprintf_s(exact, sizeof(exact), "%s / %s / %s", drive.vendor, drive.model, drive.revision);
        sprintf_s(wildcard, sizeof(wildcard), "%s / %s / *", drive.vendor, drive.model);
        char* cursor = text;
        if (size >= 3 && !memcmp(cursor, "\xef\xbb\xbf", 3)) cursor += 3;
        cursor += strspn(cursor, " \t\r\n");
        if (*cursor++ != '{') return false;
        cursor += strspn(cursor, " \t\r\n");
        if (*cursor == '}') return false;
        int priority = 0, selected = 0;
        for (;;)
        {
            if (*cursor++ != '"') return false;
            char* key = cursor;
            cursor += strcspn(cursor, "\"\\\r\n\t");
            if (*cursor != '"') return false;
            *cursor++ = '\0';
            cursor += strspn(cursor, " \t\r\n");
            if (*cursor++ != ':') return false;
            cursor += strspn(cursor, " \t\r\n");
            const char* digits = *cursor == '-' ? cursor + 1 : cursor;
            if (*digits < '0' || *digits > '9' ||
                (*digits == '0' && digits[1] >= '0' && digits[1] <= '9'))
                return false;
            char* end;
            const long value = strtol(cursor, &end, 10);
            if (value < -long(offsetSearchFrames) || value > long(offsetSearchFrames)) return false;
            const int rank = !_stricmp(key, exact) ? 2 : !_stricmp(key, wildcard) ? 1 : 0;
            if (rank && rank == priority) return false;
            if (rank > priority)
            {
                priority = rank;
                selected = int(value);
            }
            cursor = end + strspn(end, " \t\r\n");
            if (*cursor == '}') break;
            if (*cursor++ != ',') return false;
            cursor += strspn(cursor, " \t\r\n");
        }
        cursor += 1 + strspn(cursor + 1, " \t\r\n");
        if (*cursor || !priority) return false;
        offset = selected;
        return true;
    }
    // Raw reads allow up to 55 sectors. Leave one for a shifted read window.
    __attribute__((optnone)) void PublishProgress(volatile LONG& progress, LONG value)
    {
        InterlockedExchange(&progress, value);
    }

    class RipDrive
    {
    public:
        bool Mount()
        {
            const char device[] = "\\Device\\Harddisk0\\Partition1";
            const RipDeviceName partition = {sizeof(device) - 1, sizeof(device), device};
            mounted = ObCreateSymbolicLink(&alias, &partition) >= 0;
            return mounted;
        }
        ~RipDrive() { if (mounted) ObDeleteSymbolicLink(&alias); }

    private:
        const RipDeviceName alias = {sizeof("\\??\\DvdRip:") - 1, sizeof("\\??\\DvdRip:"), "\\??\\DvdRip:"};
        bool mounted = false;
    };

    bool Cancelled(HANDLE stop, HANDLE cancel)
    {
        return WaitForSingleObject(stop, 0) == WAIT_OBJECT_0 ||
               WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0;
    }
    using DiscId = disc360_accuraterip_id;
    using Checksum = disc360_accuraterip_crc;
    void CopyInquiryField(char* out, const BYTE* data, unsigned size)
    {
        while (size && (data[size - 1] == ' ' || !data[size - 1])) --size;
        for (unsigned i = 0; i < size; ++i)
            out[i] = data[i] >= 32 && data[i] <= 126 ? char(data[i]) : '?';
        out[size] = '\0';
    }

    bool CalibrateOffset(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc,
                         const AccurateRipLookup& lookup, HANDLE stop, HANDLE cancel, int& offset)
    {
        if (!lookup.size || disc.audioTracks < 2) return false;
        const unsigned candidates = 2 * offsetSearchFrames + 1;
        const unsigned maxTracks = 8;
        const unsigned probeSectors = 2 * offsetSearchSectors + 1;
        unsigned tracks[maxTracks];
        uint32_t (*checksums)[candidates] =
            static_cast<uint32_t (*)[candidates]>(malloc(maxTracks * candidates * sizeof(uint32_t)));
        if (!checksums) return false;
        unsigned used = 0;
        BYTE* pcm = static_cast<BYTE*>(av_malloc(probeSectors * 2352));
        if (!pcm)
        {
            free(checksums);
            return false;
        }
        for (unsigned track = 0; track < disc.audioTracks && used < maxTracks; ++track)
        {
            if (Cancelled(stop, cancel)) break;
            const auto& range = disc.tracks[track];
            if (range.end - range.start < 450 + offsetSearchSectors + 1) continue;
            unsigned bytes;
            const HRESULT status = stream.ReadCdAudio(range.start + 450 - offsetSearchSectors,
                                                      probeSectors, pcm, bytes);
            char line[96];
            sprintf_s(line, sizeof(line), "AccurateRip frame450 probe: track %02u, bytes=%u",
                      range.number, bytes);
            LogCdDiagnostic(line, status);
            if (status == S_OK)
            {
                const unsigned frames = framesPerSector;
                uint32_t sum = 0, weighted = 0;
                for (unsigned i = 0; i < frames; ++i)
                {
                    const uint32_t sample = AV_RL32(pcm + i * 4);
                    sum += sample;
                    weighted += sample * (i + 1);
                }
                checksums[used][0] = weighted;
                for (unsigned i = 0; i + 1 < candidates; ++i)
                {
                    const uint32_t incoming = AV_RL32(pcm + (i + frames) * 4);
                    weighted += incoming * frames - sum;
                    sum += incoming - AV_RL32(pcm + i * 4);
                    checksums[used][i + 1] = weighted;
                }
                tracks[used++] = track;
            }
        }
        av_free(pcm);
        const DiscId id = IdentifyAccurateRip(disc);
        const unsigned recordSize = 13 + 9 * disc.audioTracks;
        const char* body = strstr(lookup.response, "\r\n\r\n") + 4;
        int match = -1;
        bool ambiguous = false;
        for (; used >= 2 && body < lookup.response + lookup.size && !ambiguous &&
               !Cancelled(stop, cancel); body += recordSize)
        {
            const BYTE* record = reinterpret_cast<const BYTE*>(body);
            if (record[0] != disc.audioTracks || AV_RL32(record + 1) != id.first ||
                AV_RL32(record + 5) != id.second || AV_RL32(record + 9) != id.cddb)
                continue;
            for (unsigned candidate = 0; candidate < candidates; ++candidate)
            {
                unsigned matches = 0;
                for (unsigned t = 0; t < used; ++t)
                {
                    const BYTE* entry = record + 13 + 9 * tracks[t];
                    if (entry[0] && checksums[t][candidate] && AV_RL32(entry + 5) == checksums[t][candidate])
                        ++matches;
                }
                if (matches < 2) continue;
                char line[128];
                sprintf_s(line, sizeof(line), "AccurateRip frame450 candidate: %+d samples, %u tracks",
                          int(candidate) - int(offsetSearchFrames), matches);
                LogCdDiagnostic(line);
                if (match >= 0 && match != int(candidate))
                {
                    ambiguous = true;
                    break;
                }
                match = int(candidate);
            }
        }
        free(checksums);
        if (match < 0 || ambiguous || Cancelled(stop, cancel))
        {
            LogCdDiagnostic(ambiguous ? "AccurateRip frame450: ambiguous correction" :
                            "AccurateRip frame450: no unique multi-track correction");
            return false;
        }
        offset = match - int(offsetSearchFrames);
        return true;
    }

    void Verify(const DiscId& id, unsigned tracks, const Checksum* crc, unsigned* confidence,
                const AccurateRipLookup& lookup, char (&summary)[96])
    {
        if (!lookup.size)
        {
            sprintf_s(summary, sizeof(summary), "WAVs saved; %s", lookup.status);
            return;
        }
        const char* body = strstr(lookup.response, "\r\n\r\n") + 4;
        const char* end = lookup.response + lookup.size;
        const unsigned recordSize = 13 + 9 * tracks;
        for (; body < end; body += recordSize)
        {
            const BYTE* record = reinterpret_cast<const BYTE*>(body);
            if (record[0] != tracks || AV_RL32(record + 1) != id.first ||
                AV_RL32(record + 5) != id.second || AV_RL32(record + 9) != id.cddb)
                continue;
            for (unsigned i = 0; i < tracks; ++i)
            {
                const BYTE* entry = record + 13 + 9 * i;
                const uint32_t expected = AV_RL32(entry + 1);
                if ((expected == crc[i].v1 || expected == crc[i].v2) && entry[0] > confidence[i])
                    confidence[i] = entry[0];
            }
        }
        unsigned matched = 0;
        for (unsigned i = 0; i < tracks; ++i) if (confidence[i]) ++matched;
        sprintf_s(summary, sizeof(summary), "WAVs saved; AccurateRip matched %u/%u tracks", matched, tracks);
    }
}

void InstallCdOffsetTable()
{
    if (GetFileAttributesA(offsetTablePath) != static_cast<DWORD>(-1)) return;
    const char staging[] = "game:\\drive-offsets.json.part";
    HANDLE file = CreateFileA(staging, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    const DWORD size = sizeof(defaultOffsetTable) - 1;
    DWORD written = 0;
    const bool complete = WriteFile(file, defaultOffsetTable, size, &written, NULL) &&
                          written == size && FlushFileBuffers(file);
    CloseHandle(file);
    if (!complete || !MoveFile(staging, offsetTablePath)) DeleteFile(staging);
}

void ProbeCdDrive(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc, CdDriveInfo& drive)
{
    enum { Inquiry, Capabilities, Configuration };
    const struct
    {
        unsigned kind;
        const char* name;
        unsigned capacity;
        unsigned cdbSize;
        BYTE cdb[10];
    } probes[] = {
        // The Xbox kernel's optical initialization uses 36 bytes and control 0xC0.
        {Inquiry, "INQUIRY", 36, 6, {0x12, 0, 0, 0, 36, 0xc0}},
        {Capabilities, "MODE SENSE(10) 2A", 64, 10, {0x5a, 0, 0x2a, 0, 0, 0, 0, 0, 64, 0}},
        {Capabilities, "MODE SENSE(10) 2A DBD", 64, 10, {0x5a, 8, 0x2a, 0, 0, 0, 0, 0, 64, 0}},
        // Xbox pass-through requires even lengths, so use 254 instead of 255.
        {Capabilities, "MODE SENSE(10) all pages", 254, 10, {0x5a, 0, 0x3f, 0, 0, 0, 0, 0, 254, 0}},
        {Capabilities, "MODE SENSE(6) 2A", 64, 6, {0x1a, 0, 0x2a, 0, 64, 0}},
        {Configuration, "GET CONFIGURATION (C0)", 4096, 10, {0x46, 0, 0, 0, 0, 0, 0, 16, 0, 0xc0}},
        // If the full list is rejected, ask only for the CD Read feature.
        {Configuration, "GET CONFIGURATION CD Read (C0)", 16, 10, {0x46, 2, 0, 0x1e, 0, 0, 0, 0, 16, 0xc0}},
        {Configuration, "GET CONFIGURATION CD Read (standard)", 16, 10, {0x46, 2, 0, 0x1e, 0, 0, 0, 0, 16, 0}},
    };
    __declspec(align(16)) BYTE data[4096];
    char line[192];
    bool received[3] = {};
    for (const auto& probe : probes)
    {
#ifndef DVD360_LOGGING
        if (probe.kind != Inquiry) break;
#endif
        if (received[probe.kind]) continue;
        // This firmware rejects the capability pages. Test the read path directly.
        if (probe.kind != Inquiry && !_stricmp(drive.vendor, "PLDS") &&
            !_stricmp(drive.model, "DG-16D4S") && !_stricmp(drive.revision, "0401"))
            continue;
        memset(data, 0, probe.capacity);
        unsigned bytes;
        BYTE sense[18];
        const HRESULT status = stream.ReadOpticalInfo(probe.cdb, probe.cdbSize,
                                                      data, probe.capacity, bytes, sense);
        const unsigned format = sense[0] & 0x7f;
        const bool descriptor = format == 0x72 || format == 0x73;
        const unsigned key = sense[descriptor ? 1 : 2] & 0x0f;
        sprintf_s(line, sizeof(line), "CD drive %s: buffer bytes %u, sense %02x/%02x/%02x (format %02x)",
                  probe.name, bytes, key, unsigned(sense[descriptor ? 2 : 12]),
                  unsigned(sense[descriptor ? 3 : 13]), format);
        LogCdDiagnostic(line, status);
        if (format)
        {
            int pos = sprintf_s(line, sizeof(line), "CD drive %s raw sense:", probe.name);
            for (unsigned i = 0; i < sizeof(sense); ++i)
                pos += sprintf_s(line + pos, sizeof(line) - pos, " %02x", unsigned(sense[i]));
            LogCdDiagnostic(line);
        }
        if (status != S_OK) continue;
        if (probe.kind == Inquiry && bytes >= 5) bytes = min(bytes, 5u + data[4]);
        if (probe.kind == Capabilities && bytes >= 2)
            bytes = min(bytes, probe.cdbSize == 6 ? 1u + data[0] : 2u + AV_RB16(data));
        if (probe.kind == Configuration && bytes >= 4)
            bytes = min(bytes - 4, AV_RB32(data)) + 4;
        for (unsigned i = 0; i < bytes; i += 32)
        {
            int pos = sprintf_s(line, sizeof(line), "CD drive %s %04x:", probe.name, i);
            for (unsigned j = i; j < min(i + 32, bytes); ++j)
                pos += sprintf_s(line + pos, sizeof(line) - pos, " %02x", unsigned(data[j]));
            LogCdDiagnostic(line);
        }
        if (probe.kind == Inquiry && bytes >= 36)
        {
            CopyInquiryField(drive.vendor, data + 8, 8);
            CopyInquiryField(drive.model, data + 16, 16);
            CopyInquiryField(drive.revision, data + 32, 4);
            sprintf_s(line, sizeof(line), "CD drive: %s / %s / %s", drive.vendor, drive.model, drive.revision);
            LogCdDiagnostic(line);
        }
        const bool shortModeSense = probe.cdbSize == 6;
        const unsigned modeHeader = shortModeSense ? 4 : 8;
        if (probe.kind == Capabilities && bytes >= modeHeader)
        {
            unsigned page = modeHeader + (shortModeSense ? data[3] : AV_RB16(data + 6));
            while (page + 2 <= bytes)
            {
                const bool subpage = (data[page] & 0x40) != 0;
                const unsigned header = subpage ? 4 : 2;
                if (page + header > bytes) break;
                const unsigned length = subpage ? AV_RB16(data + page + 2) : data[page + 1];
                if (page + header + length > bytes) break;
                if (!subpage && (data[page] & 0x3f) == 0x2a && length >= 4)
                {
                    received[Capabilities] = true;
                    const unsigned flags = data[page + 5];
                    sprintf_s(line, sizeof(line), "CD drive advertised: CDDA=%u Accurate Stream=%u C2=%u",
                              flags & 1, (flags >> 1) & 1, (flags >> 4) & 1);
                    LogCdDiagnostic(line);
                    break;
                }
                page += header + length;
            }
        }
        if (probe.kind == Configuration && bytes >= 8)
        {
            received[Configuration] = true;
            sprintf_s(line, sizeof(line), "CD drive current media profile: %04x", AV_RB16(data + 6));
            LogCdDiagnostic(line);
            for (unsigned i = 8; i + 4 <= bytes && i + 4 + data[i + 3] <= bytes; i += 4 + data[i + 3])
            {
                sprintf_s(line, sizeof(line), "CD drive advertised feature: %04x (current=%u)",
                          AV_RB16(data + i), unsigned(data[i + 2] & 1));
                LogCdDiagnostic(line);
            }
        }
    }
#ifdef DVD360_LOGGING
    if (disc.endLba - disc.startLba >= 12)
    {
        __declspec(align(16)) BYTE first[3 * 2352], second[3 * 2352];
        const unsigned lba = disc.startLba + 8;
        unsigned bytes;
        const HRESULT a = stream.ReadCdAudio(lba, 3, first, bytes);
        const HRESULT b = stream.ReadCdAudio(lba + 1, 3, second, bytes);
        const char* result = "CD drive overlapping CDDA reads: unknown";
        if (a == S_OK && b == S_OK)
        {
            bool nonzero = false;
            for (unsigned i = 2352; i < sizeof(first) && !nonzero; ++i) nonzero = first[i] != 0;
            if (nonzero)
                result = memcmp(first + 2352, second, 2 * 2352) == 0
                    ? "CD drive overlapping CDDA reads: identical on this disc"
                    : "CD drive overlapping CDDA reads: mismatch";
        }
        LogCdDiagnostic(result);
        BYTE cdb[12] = {0xbe, 0x04, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0};
        AV_WB32(cdb + 2, lba);
        BYTE sense[18];
        const unsigned sizes[] = {2352, 2646, 2648};
        for (unsigned format = 0; format < ARRAYSIZE(sizes); ++format)
        {
            const unsigned size = sizes[format];
            cdb[9] = BYTE(0x10 + 2 * format);
            memset(data, 0xa5, size);
            const HRESULT status = stream.ReadOpticalInfo(cdb, sizeof(cdb), data, size, bytes, sense);
            unsigned changed = 0, flagged = 0;
            for (unsigned i = 2352; i < size; ++i)
            {
                if (data[i] != 0xa5) ++changed;
                if (data[i]) ++flagged;
            }
            const bool audioMatch = status == S_OK && a == S_OK && !memcmp(data, first, 2352);
            sprintf_s(line, sizeof(line),
                      "CD drive READ CD %02x: audio match=%u, tail overwritten=%u/%u, nonzero tail=%u, sense %02x/%02x/%02x",
                      unsigned(cdb[9]), unsigned(audioMatch), changed, size - 2352, flagged,
                      unsigned(sense[2] & 15), unsigned(sense[12]), unsigned(sense[13]));
            LogCdDiagnostic(line, status);
        }

        if (!disc.dataTracks)
        {
            const int leadout = int(disc.tracks[disc.audioTracks - 1].end);
            const int boundaries[] = {-3, -2, -1, 0, 1, leadout - 1, leadout, leadout + 1, leadout + 2};
            cdb[9] = 0x10;
            for (int sector : boundaries)
            {
                AV_WB32(cdb + 2, uint32_t(sector));
                memset(data, 0xa5, 2352);
                const HRESULT status = stream.ReadOpticalInfo(cdb, sizeof(cdb), data, 2352, bytes, sense);
                unsigned overwritten = 0;
                bool nonzero = false;
                if (status == S_OK)
                    for (unsigned i = 0; i < 2352; ++i)
                        if (data[i] != 0xa5)
                        {
                            ++overwritten;
                            nonzero |= data[i] != 0;
                        }
                sprintf_s(line, sizeof(line),
                          "CD drive boundary LBA %d: changed=%u/2352, nonzero=%u, sense %02x/%02x/%02x",
                          sector, overwritten, unsigned(nonzero),
                          unsigned(sense[2] & 15), unsigned(sense[12]), unsigned(sense[13]));
                LogCdDiagnostic(line, status);
            }
        }
    }
#endif
}

#ifdef DVD360_LOGGING
static void ProbeCdCache(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc,
                         HANDLE stop, HANDLE cancel)
{
    if (disc.dataTracks) return;
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart < 1000) return;
    const unsigned start = disc.tracks[0].start;
    const unsigned end = disc.tracks[disc.audioTracks - 1].end;
    if (end - start < 2048) return;
    const unsigned anchor = start + 32;
    const unsigned distant = start + (end - start) / 2;
    const unsigned batchSize = 32;
    BYTE* storage = static_cast<BYTE*>(malloc(2 * batchSize * 2352 + 15));
    if (!storage) return;
    BYTE* reference = reinterpret_cast<BYTE*>((reinterpret_cast<uintptr_t>(storage) + 15) &
                                              ~static_cast<uintptr_t>(15));
    BYTE* scratch = reference + batchSize * 2352;
    unsigned bytes;
    const unsigned evictionSizes[] = {0, 32, 64, 128, 256, 512, 1024, 2048, 4096};
    if (stream.ReadCdAudio(anchor, batchSize, reference, bytes) == S_OK)
        for (unsigned sectors : evictionSizes)
        {
            if (sectors > end - distant || Cancelled(stop, cancel)) break;
            unsigned done = 0;
            while (done < sectors && !Cancelled(stop, cancel))
            {
                const unsigned count = min(batchSize, sectors - done);
                if (stream.ReadCdAudio(distant + done, count, scratch, bytes) != S_OK) break;
                done += count;
            }
            if (done != sectors || Cancelled(stop, cancel)) break;
            LARGE_INTEGER before, after;
            QueryPerformanceCounter(&before);
            const HRESULT status = stream.ReadCdAudio(anchor, batchSize, scratch, bytes);
            QueryPerformanceCounter(&after);
            const unsigned micros = unsigned((after.QuadPart - before.QuadPart) * 1000000 / frequency.QuadPart);
            char line[128];
            sprintf_s(line, sizeof(line), "CD drive cache timing: distant sectors=%u, reread=%u us, match=%u",
                      sectors, micros, unsigned(status == S_OK && !memcmp(reference, scratch, bytes)));
            LogCdDiagnostic(line, status);
        }
    free(storage);
}
#endif

HRESULT RipAudioCd(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc,
                   HANDLE stop, HANDLE cancel, HANDLE lookupDone, const AccurateRipLookup& lookup,
                   const CdDriveInfo& driveInfo, HANDLE metadataDone, const CdMetadata& metadata,
                   volatile LONG& progress, char (&summary)[96])
{
    strcpy_s(summary, sizeof(summary), "CD rip failed: HDD unavailable");
    RipDrive drive;
    if (!drive.Mount()) return E_FAIL;
    const char ripRoot[] = "DvdRip:\\360DVD-Rips";
    if (!CreateDirectory(ripRoot, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return E_FAIL;
    int offset = 0;
    const char* offsetSource = "uncalibrated";
    FILE* config = fopen("DvdRip:\\360DVD-Rips\\drive-offset.txt", "r");
    const bool manualOffset = config != NULL;
    if (config)
    {
        char text[32] = {};
        const bool read = fgets(text, sizeof(text), config) != NULL;
        fclose(config);
        char* end;
        const long value = strtol(text, &end, 10);
        if (!read || end == text || value < -long(offsetSearchFrames) || value > long(offsetSearchFrames) ||
            end[strspn(end, " \t\r\n")])
        {
            strcpy_s(summary, sizeof(summary), "CD rip failed: invalid drive-offset.txt");
            return E_INVALIDARG;
        }
        offset = int(value);
        offsetSource = "manual";
    }

    const DiscId id = IdentifyAccurateRip(disc);
    bool calibrated = false;
    bool haveProfile = false;
    unsigned previousDisc = 0;
    int previousOffset = 0, confirmed = 0;
    char profile[MAX_PATH] = {};
    if (!manualOffset && driveInfo.vendor[0] && driveInfo.model[0] && driveInfo.revision[0])
    {
        int pos = sprintf_s(profile, sizeof(profile), "%s\\offset-", ripRoot);
        const char* identity[] = {driveInfo.vendor, driveInfo.model, driveInfo.revision};
        for (unsigned i = 0; i < ARRAYSIZE(identity); ++i)
        {
            for (const char* p = identity[i]; *p; ++p)
                pos += sprintf_s(profile + pos, sizeof(profile) - pos, "%02x", unsigned(BYTE(*p)));
            profile[pos++] = '-';
        }
        strcpy_s(profile + pos, sizeof(profile) - pos, "v1.txt");
        FILE* saved = fopen(profile, "r");
        if (saved)
        {
            haveProfile = fscanf(saved, "%d %x %d", &previousOffset, &previousDisc, &confirmed) == 3 &&
                          previousOffset >= -int(offsetSearchFrames) && previousOffset <= int(offsetSearchFrames) &&
                          (confirmed == 0 || confirmed == 1);
            fclose(saved);
        }
    }
    const bool tableOffset = !manualOffset && ReadCdOffset(driveInfo, offset);
    if (tableOffset)
        offsetSource = "drive-offsets.json";
    else if (!manualOffset && haveProfile && confirmed)
    {
        offset = previousOffset;
        offsetSource = "confirmed on two discs";
    }
    else if (!manualOffset && !disc.dataTracks && lookupDone)
    {
        PublishProgress(progress, CdRipCalibrating);
        HANDLE events[] = {stop, cancel, lookupDone};
        if (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE) == WAIT_OBJECT_0 + 2)
            calibrated = CalibrateOffset(stream, disc, lookup, stop, cancel, offset);
        if (calibrated) offsetSource = "matched frame450 references on this disc";
    }
    if (Cancelled(stop, cancel))
    {
        strcpy_s(summary, sizeof(summary), "CD rip cancelled");
        return S_FALSE;
    }
#ifdef DVD360_LOGGING
    if (!tableOffset)
        ProbeCdCache(stream, disc, stop, cancel);
#endif
    if (Cancelled(stop, cancel))
    {
        strcpy_s(summary, sizeof(summary), "CD rip cancelled");
        return S_FALSE;
    }
    char directory[MAX_PATH];
    for (unsigned attempt = 1;; ++attempt)
    {
        sprintf_s(directory, sizeof(directory), "%s\\%08x-%08x-%08x-%u",
                  ripRoot, id.first, id.second, id.cddb, attempt);
        if (CreateDirectory(directory, NULL)) break;
        if (GetLastError() != ERROR_ALREADY_EXISTS || attempt == 999) return E_FAIL;
    }

    Checksum crc[99] = {};
    unsigned confidence[99] = {};
    HRESULT status = S_OK;
    unsigned completed = 0;
    unsigned framesCompleted = 0;
    unsigned discFrames = 0;
    for (unsigned i = 0; i < disc.audioTracks; ++i)
        discFrames += (disc.tracks[i].end - disc.tracks[i].start) * framesPerSector;
    static const CdMetadata empty = {};
    const CdMetadata* tags = &empty;
    if (metadataDone)
    {
        HANDLE events[] = {stop, cancel, metadataDone};
        if (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 3000) == WAIT_OBJECT_0 + 2)
            tags = &metadata;
    }
    for (; completed < disc.audioTracks && status == S_OK;)
    {
        char path[MAX_PATH];
        sprintf_s(path, sizeof(path), "%s\\Track %02u.wav", directory, disc.tracks[completed].number);
        status = RipCdTrack(stream, disc, completed, offset, stop, cancel, path, crc[completed],
                          framesCompleted, discFrames, progress, *tags);
        if (status == S_OK)
        {
            framesCompleted += (disc.tracks[completed].end - disc.tracks[completed].start) * framesPerSector;
            ++completed;
        }
    }
    if (status == S_OK)
    {
        if (disc.dataTracks)
            strcpy_s(summary, sizeof(summary), "WAVs saved; mixed-mode AccurateRip lookup unsupported");
        else if (lookupDone)
        {
            PublishProgress(progress, CdRipVerifying);
            HANDLE events[] = {stop, cancel, lookupDone};
            if (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE) == WAIT_OBJECT_0 + 2)
                Verify(id, disc.audioTracks, crc, confidence, lookup, summary);
            else
                strcpy_s(summary, sizeof(summary), "WAVs saved; AccurateRip lookup unavailable");
        }
        else
            strcpy_s(summary, sizeof(summary), "WAVs saved; AccurateRip lookup unavailable");
        if (Cancelled(stop, cancel))
            strcpy_s(summary, sizeof(summary), "WAVs saved; AccurateRip lookup cancelled");
        else if (calibrated && profile[0] && (!haveProfile || previousDisc != id.cddb || previousOffset != offset))
        {
            unsigned matched = 0;
            for (unsigned i = 0; i < completed; ++i) if (confidence[i]) ++matched;
            if (matched >= 2)
            {
                char temporary[MAX_PATH];
                sprintf_s(temporary, sizeof(temporary), "%s.part", profile);
                FILE* saved = fopen(temporary, "w");
                if (saved)
                {
                    const bool verified = haveProfile && previousDisc != id.cddb && previousOffset == offset;
                    const bool written = fprintf(saved, "%d %08x %d\n", offset, id.cddb, int(verified)) > 0;
                    const bool closed = fclose(saved) == 0;
                    if (!written || !closed || !MoveFileEx(temporary, profile, MOVEFILE_REPLACE_EXISTING))
                        DeleteFile(temporary);
                }
            }
        }
    }
    else
    {
        strcpy_s(summary, sizeof(summary), status == S_FALSE ? "CD rip cancelled" : "CD rip failed: read or write error");
        if (!completed) RemoveDirectory(directory);
    }
    if (completed)
    {
        char path[MAX_PATH];
        sprintf_s(path, sizeof(path), "%s\\rip.txt", directory);
        FILE* report = fopen(path, "w");
        if (report)
        {
            fprintf(report, "%s\nDrive sample offset: %+d\n", summary, offset);
            fprintf(report, "Offset source: %s\nCD drive: %s / %s / %s\n", offsetSource,
                    driveInfo.vendor, driveInfo.model, driveInfo.revision);
            fprintf(report, "AccurateRip disc ID: %03u-%08x-%08x-%08x\n",
                    disc.audioTracks, id.first, id.second, id.cddb);
            for (unsigned i = 0; i < completed; ++i)
                fprintf(report, "Track %02u: ARv1 %08x ARv2 %08x confidence %u\n",
                        disc.tracks[i].number, crc[i].v1, crc[i].v2, confidence[i]);
            if (lookupDone && WaitForSingleObject(lookupDone, 0) == WAIT_OBJECT_0 && lookup.size)
            {
                const char* body = strstr(lookup.response, "\r\n\r\n") + 4;
                const char* end = lookup.response + lookup.size;
                const unsigned recordSize = 13 + 9 * disc.audioTracks;
                unsigned index = 0;
                for (; body < end; body += recordSize)
                {
                    const BYTE* record = reinterpret_cast<const BYTE*>(body);
                    fprintf(report, "Database record %u: %03u-%08x-%08x-%08x\n",
                            ++index, unsigned(record[0]), AV_RL32(record + 1),
                            AV_RL32(record + 5), AV_RL32(record + 9));
                    for (unsigned i = 0; i < disc.audioTracks; ++i)
                    {
                        const BYTE* entry = record + 13 + 9 * i;
                        fprintf(report, "  Track %02u: CRC %08x frame450 %08x confidence %u\n",
                                disc.tracks[i].number, AV_RL32(entry + 1),
                                AV_RL32(entry + 5), unsigned(entry[0]));
                    }
                }
            }
            fclose(report);
        }
    }
    return status;
}
