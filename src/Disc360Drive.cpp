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
