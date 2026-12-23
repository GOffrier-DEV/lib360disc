#include "XboxOpticalDrive.h"
#include <limits.h>
#include <new>
#include <stdlib.h>
#include <string.h>

extern "C" void NTAPI HalSendSMCMessage(void* command, void* reply);

struct disc360_drive
{
    XboxOpticalDrive optical;
};

disc360_result disc360_drive_open(disc360_drive** out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    void* storage = malloc(sizeof(disc360_drive));
    if (!storage) return E_OUTOFMEMORY;
    disc360_drive* drive = new (storage) disc360_drive;
    if (!drive->optical.Open())
    {
        const LONG status = drive->optical.LastStatus();
        disc360_drive_close(drive);
        return status ? HRESULT_FROM_NT(status) : E_FAIL;
    }
    *out = drive;
    return S_OK;
}

void disc360_drive_close(disc360_drive* drive)
{
    if (!drive) return;
    drive->~disc360_drive();
    free(drive);
}

disc360_result disc360_drive_media_present(uint32_t* present)
{
    return present ? XboxOpticalDrive::MediaPresent(*present) : E_INVALIDARG;
}

disc360_result disc360_drive_cd_read_offset(const disc360_drive_info* info, int32_t* offset)
{
    if (!info || !offset) return E_INVALIDARG;
    *offset = 0;
    static const struct { const char* vendor; const char* product; const char* revision; int32_t frames; } table[] = {
        {"PLDS", "DG-16D4S", "0401", 6},
        {"PBDS", "VAD6038-64930C", NULL, 6}
    };
    for (const auto& entry : table)
    {
        if (_strnicmp(info->vendor, entry.vendor, sizeof(info->vendor)) ||
            _strnicmp(info->product, entry.product, sizeof(info->product)) ||
            (entry.revision && _strnicmp(info->revision, entry.revision, sizeof(info->revision)))) continue;
        *offset = entry.frames;
        return S_OK;
    }
    return S_FALSE;
}

struct disc360_media_watch
{
    HANDLE notifications;
    DWORD checked;
    disc360_media_state state;
};

disc360_result disc360_drive_get_tray_state(disc360_tray_state* out)
{
    if (!out) return E_INVALIDARG;
    BYTE command[16] = {0x0a}; // SMC query tray, read-only.
    BYTE reply[16] = {};
    HalSendSMCMessage(command, reply);
    switch (reply[1])
    {
    case 0x60: *out = DISC360_TRAY_OPEN; break;
    case 0x61:
    case 0x63: *out = DISC360_TRAY_OPENING; break;
    case 0x64: *out = DISC360_TRAY_CLOSING; break;
    case 0x62: *out = DISC360_TRAY_CLOSED; break;
    case 0x66: *out = DISC360_TRAY_SPINNING_UP; break;
    default: *out = DISC360_TRAY_UNKNOWN; return S_FALSE;
    }
    return S_OK;
}

disc360_result disc360_drive_error(disc360_result status)
{
    if (status == S_OK || !(status & 0x10000000)) return status;        // HRESULT_FROM_NT sets this one
    switch (DWORD(status) & ~0x10000000u)
    {
    case 0x80000016: case 0x8000001C:                                   // verify required, media changed
    case 0xC0000012: case 0xC0000013: case 0xC0000014: case 0xC00000A3: // wrong volume, no media, unrecognized media, not ready
    case 0xC000009D: case 0xC00002B6: case 0xC000026E:                  // not connected, removed, volume dismounted (tray opened)
        return HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
    }
    disc360_tray_state tray;
    if (disc360_drive_get_tray_state(&tray) == S_OK && (tray == DISC360_TRAY_OPENING || tray == DISC360_TRAY_OPEN))
        return HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
    switch (DWORD(status) & ~0x10000000u)
    {
    case 0xC0000015: case 0xC000003E: case 0xC000003F: case 0xC0000185: case 0xC000009C: case 0xC00000B5:   // sector, data, CRC, I/O, time
        return HRESULT_FROM_WIN32(ERROR_CRC);
    }
    return status;
}

disc360_result disc360_media_watch_open(disc360_media_watch** out)
{
    if (!out) return E_INVALIDARG;
    *out = new disc360_media_watch();
    if (!*out) return E_OUTOFMEMORY;
    auto& watch = **out;
    watch.notifications = XNotifyCreateListener(XNOTIFY_SYSTEM);
    watch.state.notifications_available = watch.notifications && watch.notifications != INVALID_HANDLE_VALUE;
    disc360_media_state initial;
    disc360_media_watch_poll(&watch, &initial);
    watch.state.generation = 1;
    watch.state.presence_result = disc360_drive_media_present(&watch.state.present);
    disc360_drive_get_tray_state(&watch.state.tray);
    watch.checked = GetTickCount();
    return S_OK;
}

disc360_result disc360_media_watch_poll(disc360_media_watch* watch, disc360_media_state* out)
{
    if (!watch || !out) return E_INVALIDARG;
    bool changed = false;
    DWORD id;
    ULONG_PTR value;
    if (watch->state.notifications_available)
    {
        while (XNotifyGetNext(watch->notifications, 0x8000000D, &id, &value))
        {
            ++watch->state.notification_count;
            watch->state.last_notification = static_cast<uint32_t>(value);
            changed = true;
        }
    }
    const DWORD now = GetTickCount();
    if (changed || now - watch->checked >= 500)
    {
        uint32_t present = 0;
        const auto result = disc360_drive_media_present(&present);
        if (result == S_OK && watch->state.presence_result == S_OK && present != watch->state.present)
            changed = true;
        if (result != watch->state.presence_result) changed = true;
        watch->state.present = present;
        watch->state.presence_result = result;
        disc360_tray_state tray;
        if (disc360_drive_get_tray_state(&tray) == S_OK && tray != watch->state.tray &&
            (tray == DISC360_TRAY_OPENING || tray == DISC360_TRAY_OPEN || tray == DISC360_TRAY_CLOSING ||
             watch->state.tray == DISC360_TRAY_CLOSING)) changed = true;
        watch->state.tray = tray;
        watch->checked = now;
    }
    if (changed) ++watch->state.generation;
    *out = watch->state;
    return S_OK;
}

void disc360_media_watch_close(disc360_media_watch* watch)
{
    if (!watch) return;
    if (watch->notifications && watch->notifications != INVALID_HANDLE_VALUE)
        CloseHandle(watch->notifications);
    delete watch;
}

namespace
{
    template <size_t N> void InquiryField(char (&out)[N], const BYTE* field)
    {
        size_t end = N - 1;
        while (end && field[end - 1] == ' ') --end;
        for (size_t i = 0; i < end; ++i)
            out[i] = field[i] >= 32 && field[i] < 127 ? char(field[i]) : '?';
    }
}

disc360_result disc360_drive_get_info(disc360_drive* drive, disc360_drive_info* out)
{
    if (!drive || !out) return E_INVALIDARG;
    *out = {};
    const BYTE inquiry[] = { 0x12, 0, 0, 0, 36, 0xc0 };
    __declspec(align(16)) BYTE data[36] = {};
    BYTE sense[18];
    unsigned bytes = 0;
    const HRESULT result = drive->optical.ReadOpticalInfo(inquiry, sizeof(inquiry),
                                                          data, sizeof(data), bytes, sense);
    if (result != S_OK) return result;
    if (bytes < sizeof(data) || data[4] < sizeof(data) - 5) return E_FAIL;
    InquiryField(out->vendor, data + 8);
    InquiryField(out->product, data + 16);
    InquiryField(out->revision, data + 32);
    return S_OK;
}

disc360_result disc360_drive_get_profile(disc360_drive* drive, uint32_t* profile)
{
    if (!drive || !profile) return E_INVALIDARG;
    *profile = 0;
    const BYTE command[] = { 0x46, 0, 0, 0, 0, 0, 0, 0, 8, 0xc0 };
    __declspec(align(16)) BYTE data[8] = {};
    BYTE sense[18];
    unsigned bytes = 0;
    const HRESULT result = drive->optical.ReadOpticalInfo(command, sizeof(command),
                                                          data, sizeof(data), bytes, sense);
    if (result != S_OK) return result;
    if (bytes < sizeof(data) || !(data[0] || data[1] || data[2] || data[3] >= 4)) return E_FAIL;
    *profile = (uint32_t(data[6]) << 8) | data[7];
    return S_OK;
}

disc360_result disc360_drive_read_toc(disc360_drive* drive, disc360_toc* out)
{
    if (!drive || !out) return E_INVALIDARG;
    return drive->optical.ReadToc(*out);
}

namespace
{
    unsigned Be16(const BYTE* data)
    {
        return (unsigned(data[0]) << 8) | data[1];
    }

    bool ValidCdTextPack(const BYTE* pack)
    {
        uint16_t crc = 0;
        for (unsigned i = 0; i < 16; ++i)
        {
            crc ^= uint16_t(pack[i]) << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
        }
        return (crc ^ 0xFFFF) == Be16(pack + 16);
    }

    bool DecodeCdText(const BYTE* first, const BYTE* end, BYTE type,
                      char (&out)[DISC360_MAX_TRACKS + 1][128])
    {
        char value[128] = {};
        unsigned length = 0, track = 0;
        bool found = false;
        for (const BYTE* pack = first; pack < end; pack += 18)
        {
            if (pack[0] != type || (pack[3] & 0x70)) continue;
            if ((pack[3] & 0x80) || !ValidCdTextPack(pack)) return false;
            const unsigned offset = pack[3] & 15;
            if (offset)
            {
                if (pack[1] != track || offset != (length < 15 ? length : 15)) return false;
            }
            else
            {
                track = pack[1];
                length = 0;
            }
            for (unsigned i = 4; i < 16 && track <= DISC360_MAX_TRACKS; ++i)
            {
                const BYTE ch = pack[i];
                if (ch)
                {
                    if ((ch < 32 && ch != '\t') || ch == 127 || (ch >= 128 && ch < 160))
                        return false;
                    if (length < sizeof(value) - 1) value[length++] = char(ch);
                }
                else
                {
                    if (length)
                    {
                        value[length] = '\0';
                        if (track && length == 1 && value[0] == '\t')
                            memcpy(out[track], out[track - 1], sizeof(out[track]));
                        else if (!strchr(value, '\t'))
                            memcpy(out[track], value, length + 1);
                        found = found || out[track][0] != '\0';
                    }
                    length = 0;
                    ++track;
                }
            }
        }
        return found;
    }

    HRESULT ReadCdSubchannelId(disc360_drive* drive, unsigned track, char* out, unsigned length)
    {
        if (!drive || !out || track > DISC360_MAX_TRACKS) return E_INVALIDARG;
        out[0] = '\0';
        const BYTE format = track ? 3 : 2;
        __declspec(align(16)) BYTE data[24] = {};
        const BYTE command[] = {0x42, 0, 0x40, format, 0, 0, BYTE(track), 0, sizeof(data), 0};
        BYTE sense[18];
        unsigned bytes = 0;
        const HRESULT hr = drive->optical.ReadOpticalInfo(command, sizeof(command), data, sizeof(data), bytes, sense);
        if (hr != S_OK) return hr;
        if (bytes < 9 + length || Be16(data + 2) < 5 + length || data[4] != format ||
            !(data[8] & 0x80) || (track && data[6] != track)) return S_FALSE;
        bool nonzero = false;
        for (unsigned i = 0; i < length; ++i)
        {
            const BYTE ch = data[9 + i];
            const bool digit = ch >= '0' && ch <= '9';
            if (!digit && !(track && i < 5 && ch >= 'A' && ch <= 'Z')) return S_FALSE;
            nonzero = nonzero || ch != '0';
        }
        if (!nonzero) return S_FALSE;
        memcpy(out, data + 9, length);
        out[length] = '\0';
        return S_OK;
    }
}

disc360_result disc360_drive_read_cd_text(disc360_drive* drive, disc360_cd_text* out)
{
    if (!drive || !out) return E_INVALIDARG;
    memset(out, 0, sizeof(*out));
    // One request is enough for the first language block (up to 256 packs).
    __declspec(align(16)) BYTE data[4 + 256 * 18] = {};
    const BYTE command[] = {0x43, 0, 5, 0, 0, 0, 0, BYTE(sizeof(data) >> 8), BYTE(sizeof(data)), 0};
    BYTE sense[18];
    unsigned bytes = 0;
    const HRESULT hr = drive->optical.ReadOpticalInfo(command, sizeof(command), data, sizeof(data), bytes, sense);
    if (hr != S_OK) return hr;
    const unsigned declared = Be16(data) + 2;
    const unsigned size = declared < bytes ? declared : bytes;
    if (size < 22) return S_FALSE;
    const BYTE* end = data + 4 + ((size - 4) / 18) * 18;
    const bool title = DecodeCdText(data + 4, end, 0x80, out->titles);
    const bool performer = DecodeCdText(data + 4, end, 0x81, out->performers);
    if (!title) memset(out->titles, 0, sizeof(out->titles));
    if (!performer) memset(out->performers, 0, sizeof(out->performers));
    return title || performer ? S_OK : S_FALSE;
}

disc360_result disc360_drive_read_cd_mcn(disc360_drive* drive, char out[14])
{
    return ReadCdSubchannelId(drive, 0, out, 13);
}

disc360_result disc360_drive_read_cd_isrc(disc360_drive* drive, uint32_t track, char out[13])
{
    return track ? ReadCdSubchannelId(drive, track, out, 12) : E_INVALIDARG;
}

disc360_result disc360_drive_read_sectors(disc360_drive* drive, uint64_t lba,
    uint32_t sectors, void* data, uint32_t capacity, uint32_t* bytes_read)
{
    if (!bytes_read) return E_INVALIDARG;
    *bytes_read = 0;
    if (!drive || !data || !sectors || sectors > INT_MAX / DISC360_COOKED_SECTOR_BYTES ||
        lba > INT64_MAX / DISC360_COOKED_SECTOR_BYTES)
        return E_INVALIDARG;
    const uint32_t size = sectors * DISC360_COOKED_SECTOR_BYTES;
    if (capacity < size || !drive->optical.Seek(lba * DISC360_COOKED_SECTOR_BYTES))
        return E_INVALIDARG;
    const int read = drive->optical.Read(data, size);
    if (read > 0) *bytes_read = read;
    if (*bytes_read == size) return S_OK;
    const LONG status = drive->optical.LastStatus();
    return status ? HRESULT_FROM_NT(status) : E_FAIL;
}

disc360_result disc360_drive_read_cdda(disc360_drive* drive, uint32_t lba,
    uint32_t sectors, void* data, uint32_t capacity, uint32_t* bytes_read)
{
    if (!bytes_read) return E_INVALIDARG;
    *bytes_read = 0;
    if (!drive || !data || (reinterpret_cast<uintptr_t>(data) & 15) ||
        !sectors || sectors > DISC360_CDDA_MAX_SECTORS ||
        lba > UINT32_MAX - (sectors - 1) || capacity < sectors * DISC360_CDDA_SECTOR_BYTES)
        return E_INVALIDARG;
    unsigned read = 0;
    const HRESULT result = drive->optical.ReadCdAudio(lba, sectors, data, read);
    if (read <= sectors * DISC360_CDDA_SECTOR_BYTES) *bytes_read = read;
    return result;
}
