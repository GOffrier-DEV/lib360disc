#include <xtl.h>
#include <stdio.h>

namespace
{
    void (*legacySink)(const char*, HRESULT);
}

void SetCdDiagnosticSink(void (*sink)(const char*, HRESULT))
{
    legacySink = sink;
}

void LogCdDiagnostic(const char* message, HRESULT status)
{
    if (legacySink)
    {
        legacySink(message, status);
        return;
    }
    char line[384];
    sprintf_s(line, sizeof(line), "%.340s (0x%08X)\n", message, unsigned(status));
    OutputDebugStringA(line);
}
