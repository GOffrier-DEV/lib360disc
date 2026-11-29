#include "../include/lib360disc/xam.h"
#include <xtl.h>
#include <stdio.h>

extern "C" HRESULT __stdcall XexGetModuleHandle(char* moduleName, HANDLE* module);
extern "C" HRESULT __stdcall XexGetProcedureAddress(HANDLE module, DWORD ordinal,
                                                      void* procedure);

namespace
{
    // XAM normally responds to an optical-tray removal by launching its
    // dashboard fallback, which terminates the current title. We retain
    // XAM's media-change broadcast (360DVD consumes that to enter No Disc)
    // and suppress only that fallback launch call.
    //
    // This is deliberately build-locked.  Never write a guessed address:
    // XAM's image base comes from its loaded-module entry and the instruction
    // and neighboring instructions must match a known XAM image.
    typedef HRESULT (*DmSetMemoryFn)(void* destination, DWORD size,
                                     const void* source, DWORD* written);
    struct LdrDataTableEntryPrefix
    {
        DWORD ignored[7];
        void* imageBase;
        DWORD imageSize;
    };
}

extern "C" int disc360_xam_install_eject_patch(disc360_xam_log log, void* context)
{
    const auto Report = [=](const char* message, HRESULT status = S_OK) {
        if (log) log(context, message, status);
    };
    static const struct
    {
        DWORD offset, call, after;
        bool directWrite;
        const char* build;
    } candidates[] = {
        {0x17DCDCu, 0x4BFF11F5u, 0x48000094u, false, "17489-dev"},
        {0x0BE448u, 0x4BFF2929u, 0x48000094u, true, "17559"}
    };
    static const DWORD kPowerPcNop = 0x60000000u;
    static const DWORD kDmSetMemoryOrdinal = 40;

    HANDLE xam = NULL;
    char xamName[] = "xam.xex";
    if (XexGetModuleHandle(xamName, &xam) != 0 || !xam)
    {
        Report("Eject patch: xam.xex module unavailable", E_FAIL);
        return false;
    }

    const auto* entry = static_cast<const LdrDataTableEntryPrefix*>(xam);
    char diagnostic[160];
    sprintf_s(diagnostic, sizeof(diagnostic), "Eject patch: XAM base=%08X size=%08X",
              static_cast<unsigned>(reinterpret_cast<ULONG_PTR>(entry->imageBase)),
              static_cast<unsigned>(entry->imageSize));
    Report(diagnostic);
    volatile DWORD* site = NULL;
    DWORD instruction = 0;
    bool directWrite = false;
    for (const auto& candidate : candidates)
    {
        if (!entry->imageBase || entry->imageSize < candidate.offset + 8)
            continue;
        auto* address = reinterpret_cast<volatile DWORD*>(
            static_cast<BYTE*>(entry->imageBase) + candidate.offset);
        const DWORD word = *address;
        sprintf_s(diagnostic, sizeof(diagnostic),
                  "Eject patch: %s +%06X words=%08X %08X %08X %08X",
                  candidate.build, static_cast<unsigned>(candidate.offset),
                  static_cast<unsigned>(address[-2]), static_cast<unsigned>(address[-1]),
                  static_cast<unsigned>(word), static_cast<unsigned>(address[1]));
        Report(diagnostic);
        if (address[-2] != 0x38A00000u || address[-1] != 0x38800000u ||
            address[1] != candidate.after ||
            (word != candidate.call && word != kPowerPcNop))
            continue;
        site = address;
        instruction = word;
        directWrite = candidate.directWrite;
        char message[96];
        sprintf_s(message, sizeof(message), "Eject patch: matched XAM %s", candidate.build);
        Report(message);
        break;
    }
    if (!site)
    {
        Report("Eject patch: unrecognized XAM build", E_FAIL);
        return false;
    }
    if (instruction == kPowerPcNop)
    {
        Report("Eject patch: XAM tray fallback launch already disabled");
        return true;
    }

    // Retail/RGH 17559's small XBDM does not export DmSetMemory. Its XAM
    // image has already been identified by the exact surrounding code, so
    // write only the single, verified instruction directly. Clear the
    // instruction cache range before this code can be reached on eject.
    if (directWrite)
    {
        Report("Eject patch: directly writing verified 17559 XAM site");
        *site = kPowerPcNop;
        // RXDK's clang runtime does not provide __clear_cache.  Perform
        // the PPC data-to-instruction-cache handoff explicitly.
        __asm__ volatile(
            "dcbst 0, %0\n\t"
            "sync\n\t"
            "icbi 0, %0\n\t"
            "sync\n\t"
            "isync"
            : : "r"(site) : "memory");
        if (*site != kPowerPcNop)
        {
            Report("Eject patch: direct XAM write verification failed", E_FAIL);
            return false;
        }
        Report("Eject patch: XAM tray fallback launch disabled");
        return true;
    }

    HANDLE xbdm = NULL;
    void* procedure = NULL;
    char xbdmName[] = "xbdm.xex";
    const HRESULT moduleStatus = XexGetModuleHandle(xbdmName, &xbdm);
    if (moduleStatus != 0)
    {
        Report("Eject patch: xbdm.xex lookup failed", moduleStatus);
        return false;
    }
    if (!xbdm)
    {
        Report("Eject patch: xbdm.xex lookup returned a null handle", E_FAIL);
        return false;
    }
    const HRESULT exportStatus = XexGetProcedureAddress(xbdm, kDmSetMemoryOrdinal, &procedure);
    if (exportStatus != 0)
    {
        Report("Eject patch: XBDM ordinal 40 lookup failed", exportStatus);
        return false;
    }
    if (!procedure)
    {
        Report("Eject patch: XBDM ordinal 40 resolved to a null pointer", E_FAIL);
        return false;
    }

    DWORD written = 0;
    const HRESULT result = reinterpret_cast<DmSetMemoryFn>(procedure)(
        const_cast<DWORD*>(site),
        sizeof(kPowerPcNop), &kPowerPcNop, &written);
    if (FAILED(result) || written != sizeof(kPowerPcNop) || *site != kPowerPcNop)
    {
        Report("Eject patch: XAM write verification failed",
                FAILED(result) ? result : E_FAIL);
        return false;
    }

    Report("Eject patch: XAM tray fallback launch disabled");
    return true;
}
