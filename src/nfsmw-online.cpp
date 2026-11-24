#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

static const uintptr_t kLobbyHost = 0x008F42C8;
static const uintptr_t kLobbyPort = 0x008F42E8;
static const size_t kHostSize = 32;

static const uintptr_t kMangleHost = 0x008C7ADC;
static const size_t kMangleSize = 17;

static char g_log[MAX_PATH];

static void Log(const char* fmt, ...)
{
    FILE* f = fopen(g_log, "a");
    if (!f) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static bool WriteMem(uintptr_t addr, const void* data, size_t size)
{
    DWORD old;
    if (!VirtualProtect((void*)addr, size, PAGE_READWRITE, &old)) return false;
    memcpy((void*)addr, data, size);
    VirtualProtect((void*)addr, size, old, &old);
    return true;
}

static void Apply(HMODULE self)
{
    char ini[MAX_PATH];
    GetModuleFileNameA(self, ini, MAX_PATH);
    char* dot = strrchr(ini, '.');
    if (dot) *dot = 0;
    snprintf(g_log, sizeof(g_log), "%s.log", ini);
    strcat_s(ini, ".ini");

    char host[kHostSize] = {};
    GetPrivateProfileStringA("Server", "Host", "nfsmw.swordsong.ru", host, sizeof(host), ini);
    int port = GetPrivateProfileIntA("Server", "Port", 30920, ini);

    const char* cur = (const char*)kLobbyHost;
    if (IsBadReadPtr(cur, kHostSize) || strcmp(cur, "*pcnfs06.ea.com") != 0)
    {
        Log("unsupported speed.exe build (lobby host mismatch), nothing patched");
        return;
    }

    char buf[kHostSize] = {};
    strncpy_s(buf, host, _TRUNCATE);
    unsigned short p = (unsigned short)port;
    if (!WriteMem(kLobbyHost, buf, kHostSize) || !WriteMem(kLobbyPort, &p, sizeof(p)))
    {
        Log("VirtualProtect failed");
        return;
    }
    Log("lobby -> %s:%d", buf, port);

    char mangle[64] = {};
    GetPrivateProfileStringA("Server", "Demangler", "144.31.181.93", mangle, sizeof(mangle), ini);
    const char* curm = (const char*)kMangleHost;
    if (IsBadReadPtr(curm, kMangleSize) || strcmp(curm, "demangler.ea.com") != 0)
        Log("demangler literal not found, NAT helper not patched");
    else if (strlen(mangle) >= kMangleSize)
        Log("Demangler=%s is longer than 16 chars, not patched", mangle);
    else
    {
        char mbuf[kMangleSize] = {};
        strncpy_s(mbuf, mangle, _TRUNCATE);
        if (WriteMem(kMangleHost, mbuf, kMangleSize)) Log("demangler -> %s", mbuf);
        else Log("VirtualProtect failed for demangler");
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(inst);
        Apply(inst);
    }
    return TRUE;
}
