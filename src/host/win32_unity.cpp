// The Win32 functions Unity 5.6's mono.dll and player import that the Mafia II host did not have. Functions missing
// here stop the process with their name when they are called (imports.cpp), so gaps show themselves.
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <ctime>
#include <random>

#include "guest.h"
#include "win.h"

namespace native {
void PerfHintAddThread(int) {}
void RegisterGuestThread() {}

static std::string ManagedName(uint32_t ip) {  // the method Mono's JIT compiled at ip
    static const uint32_t pmip = MonoExport("mono_pmip");
    if (!pmip || ip < 0x20000000u || ip >= 0xf0000000u) return "";
    const uint32_t s = GuestCall(pmip, {ip});
    return s ? std::string(" ") + Str(s) : "";
}
void LogGuestStack(Ctx* c, bool name_managed) {  // frames linked by ebp, with their first arguments
    uint32_t f = c->ebp;
    for (int i = 0; i < 24 && f > c->esp && f < c->esp + 0x400000 && !(f & 3); ++i, f = R32(f))
        Log("  guest frame %08x: return %08x args %08x %08x %08x %08x%s", f, R32(f + 4), R32(f + 8), R32(f + 12), R32(f + 16), R32(f + 20),
            name_managed ? ManagedName(R32(f + 4)).c_str() : "");
}

namespace {
#define K(name) void k_##name(Ctx* c)
#define CONST(name, value, args) K(name) { Return(c, uint32_t(value), args); }

// ---- kernel32 ----
CONST(IsValidCodePage, Arg(c, 0) == 1252 || Arg(c, 0) == 65001 || Arg(c, 0) == 437, 1)
CONST(GetOEMCP, 1252, 0)
CONST(GetConsoleCP, 1252, 0)
CONST(SetHandleCount, Arg(c, 0), 1)
CONST(IsProcessorFeaturePresent, Arg(c, 0) == 6 || Arg(c, 0) == 10 || Arg(c, 0) == 3 || Arg(c, 0) == 2, 1)  // SSE, SSE2, MMX, cmpxchg8b
CONST(HeapCreate, 0x00ee0000u, 3)
CONST(HeapDestroy, 1, 1)
CONST(HeapSetInformation, 1, 4)
CONST(HeapSize, HeapSize(Arg(c, 2)), 3)
CONST(EncodePointer, Arg(c, 0), 1)
CONST(DecodePointer, Arg(c, 0), 1)
CONST(SetStdHandle, 1, 2)
CONST(GetConsoleMode, 0, 2)
CONST(SetConsoleCtrlHandler, 1, 2)
CONST(FreeConsole, 1, 0)
CONST(GetUserDefaultLCID, 0x409, 0)
CONST(IsValidLocale, Arg(c, 0) == 0x409 || Arg(c, 0) == 0x7f, 2)
CONST(FlushInstructionCache, 1, 3)
CONST(FreeEnvironmentStringsW, (HeapFree(Arg(c, 0)), 1), 1)
CONST(SetProcessWorkingSetSize, 1, 3)
CONST(GetDriveTypeW, 3, 1)
CONST(GetSystemDirectoryA, (strcpy(Str(Arg(c, 0)), "C:\\Windows\\System32"), 19), 2)
CONST(SetHandleInformation, 1, 3)
CONST(LocalFileTimeToFileTime, (W64(Arg(c, 1), R64(Arg(c, 0))), 1), 2)  // the host reports UTC as local time
CONST(FileTimeToLocalFileTime, (W64(Arg(c, 1), R64(Arg(c, 0))), 1), 2)
CONST(OpenMutexW, (SetLastError(2), 0), 3)
CONST(OpenEventW, (SetLastError(2), 0), 3)
CONST(OpenSemaphoreW, (SetLastError(2), 0), 3)
K(VirtualProtect) { if (Arg(c, 3)) W32(Arg(c, 3), 0x04); Return(c, 1, 4); }
K(HeapReAlloc) {
    const uint32_t old = Arg(c, 2), size = Arg(c, 3), had = HeapSize(old);
    const uint32_t r = (Arg(c, 1) & 0x10) && size > had ? 0 : HeapRealloc(old, size ? size : 1);
    if (r && (Arg(c, 1) & 8) && size > had) memset(Ptr<uint8_t>(r) + had, 0, size - had);
    Return(c, r, 4);
}
K(ExitProcess) { if (Arg(c, 0)) LogGuestStack(c); Log("ExitProcess(%u)", Arg(c, 0)); fflush(stdout); _exit(int(Arg(c, 0))); }
K(DebugBreak) {
    LogGuestStack(c);
    Fatal("DebugBreak from %08x", R32(c->esp)); }
K(OutputDebugStringW) { Log("debug: %s", WideToUtf8(Arg(c, 0)).c_str()); Return(c, 0, 1); }
K(WriteConsoleW) {
    std::string s = WideToUtf8(Arg(c, 1), int32_t(Arg(c, 2)));
    fwrite(s.data(), 1, s.size(), stdout);
    if (Arg(c, 3)) W32(Arg(c, 3), Arg(c, 2));
    Return(c, 1, 5);
}
K(GetCPInfo) {
    memset(Ptr<void>(Arg(c, 1)), 0, 20);
    W32(Arg(c, 1), Arg(c, 0) == 65001 ? 4 : 1);
    W8(Arg(c, 1) + 4, '?');
    Return(c, 1, 2);
}
K(GetStartupInfoW) { memset(Ptr<void>(Arg(c, 0)), 0, 68); W32(Arg(c, 0), 68); Return(c, 0, 1); }
K(GetStringTypeW) {  // CT_CTYPE1 for the Latin-1 range
    const uint32_t src = Arg(c, 1), out = Arg(c, 3);
    int32_t n = int32_t(Arg(c, 2));
    if (n < 0) for (n = 1; R16(src + 2 * uint32_t(n - 1)); ++n) {}
    for (uint32_t i = 0; i < uint32_t(n); ++i) {
        const uint32_t w = R16(src + 2 * i);
        uint32_t t = 0x200;  // C1_DEFINED
        if (w < 128) {
            if (isupper(int(w))) t |= 1;
            if (islower(int(w))) t |= 2;
            if (isdigit(int(w))) t |= 4;
            if (isspace(int(w))) t |= 8;
            if (ispunct(int(w))) t |= 0x10;
            if (iscntrl(int(w))) t |= 0x20;
            if (w == ' ' || w == '\t') t |= 0x40;
            if (isxdigit(int(w))) t |= 0x80;
            if (isalpha(int(w))) t |= 0x100;
        } else if (w >= 0xc0 && w != 0xd7 && w != 0xf7) t |= 0x100 | (w < 0xdf ? 1 : 2);
        W16(out + 2 * i, uint16_t(Arg(c, 0) == 1 ? t : 0));
    }
    Return(c, 1, 4);
}
K(FileTimeToSystemTime) {
    const uint64_t ft = R64(Arg(c, 0));
    const time_t s = time_t(ft / 10000000u) - 11644473600ll;
    struct tm t;
    gmtime_r(&s, &t);
    const uint32_t o = Arg(c, 1);
    const int v[8] = {t.tm_year + 1900, t.tm_mon + 1, t.tm_wday, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, int(ft / 10000 % 1000)};
    for (uint32_t i = 0; i < 8; ++i) W16(o + 2 * i, uint16_t(v[i]));
    Return(c, 1, 2);
}
K(GetLogicalDriveStringsW) { Return(c, PutWideString(Arg(c, 1), Arg(c, 0), std::string("C:\\\0", 4)), 2); }
K(GetComputerNameW) { W32(Arg(c, 1), PutWideString(Arg(c, 0), R32(Arg(c, 1)), "IPHONE")); Return(c, 1, 2); }
K(GetProcessWorkingSetSize) { W32(Arg(c, 1), 0x32000); W32(Arg(c, 2), 0x20000000); Return(c, 1, 3); }
K(FormatMessageW) {
    const std::string m = "Win32 error " + std::to_string(Arg(c, 2));
    if (Arg(c, 0) & 0x100) {
        const uint32_t a = HeapAlloc(uint32_t(m.size() + 1) * 2);
        PutWideString(a, uint32_t(m.size() + 1), m);
        W32(Arg(c, 4), a);
    } else PutWideString(Arg(c, 4), Arg(c, 5), m);
    Return(c, uint32_t(m.size()), 7);
}

// ---- user32 ----
K(MessageBoxA) { Log("MessageBox: %s: %s", Arg(c, 2) ? Str(Arg(c, 2)) : "", Arg(c, 1) ? Str(Arg(c, 1)) : ""); Return(c, 1, 4); }

// ---- winmm, ws2_32 ----
CONST(timeBeginPeriod, 0, 1)
CONST(timeEndPeriod, 0, 1)
K(timeGetDevCaps) { W32(Arg(c, 0), 1); W32(Arg(c, 0) + 4, 1000000); Return(c, 0, 2); }
K(timeGetTime) { Return(c, uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count())); }
K(WSAStartup) { memset(Ptr<void>(Arg(c, 1)), 0, 400); W16(Arg(c, 1), 0x202); W16(Arg(c, 1) + 2, 0x202); Return(c, 0, 2); }
CONST(WSACleanup, 0, 0)
CONST(WSAGetLastError, 10050, 0)  // WSAENETDOWN: no network in this stage
CONST(WSACreateEvent, NewHandle(new KObject(KType::Module)), 0)

// ---- ole32, oleaut32 ----
CONST(CoInitialize, 0, 1)
CONST(CoInitializeEx, 0, 2)
CONST(CoUninitialize, 0, 0)
CONST(CoTaskMemAlloc, HeapAlloc(Arg(c, 0)), 1)
CONST(CoTaskMemRealloc, HeapRealloc(Arg(c, 0), Arg(c, 1)), 2)
CONST(CoTaskMemFree, (HeapFree(Arg(c, 0)), 0), 1)
K(SysAllocStringLen) {
    const uint32_t n = Arg(c, 1) * 2, a = HeapAlloc(n + 6);
    W32(a, n);
    if (Arg(c, 0)) memcpy(Ptr<void>(a + 4), Ptr<void>(Arg(c, 0)), n);
    W16(a + 4 + n, 0);
    Return(c, a + 4, 2);
}
CONST(SysStringLen, Arg(c, 0) ? R32(Arg(c, 0) - 4) / 2 : 0, 1)
K(SysFreeString) { if (Arg(c, 0)) HeapFree(Arg(c, 0) - 4); Return(c, 0, 1); }

// ---- advapi32, shell32, version, psapi ----
K(CryptAcquireContextW) { W32(Arg(c, 0), 0x00c10000u); Return(c, 1, 5); }
CONST(CryptReleaseContext, 1, 2)
K(CryptGenRandom) { arc4random_buf(Ptr<void>(Arg(c, 2)), Arg(c, 1)); Return(c, 1, 3); }
K(SHGetFolderPathW) { PutWideString(Arg(c, 4), 260, "C:\\Users\\Player\\AppData"); Return(c, 0, 5); }
CONST(GetFileVersionInfoSizeW, 0, 2)
CONST(GetFileVersionInfoW, 0, 4)
CONST(VerQueryValueW, 0, 4)
K(EnumProcessModules) { if (Arg(c, 2) >= 4) W32(Arg(c, 1), kEngineBase); W32(Arg(c, 3), 4); Return(c, 1, 4); }

#undef K
#undef CONST
#define E(dll, name) {dll, #name, k_##name}
const ImportDef kDefs[] = {
#define N(name) E("kernel32.dll", name)
    N(IsValidCodePage), N(GetOEMCP), N(GetConsoleCP), N(SetHandleCount), N(IsProcessorFeaturePresent), N(HeapCreate), N(HeapDestroy),
    N(HeapSetInformation), N(HeapSize), N(EncodePointer), N(DecodePointer), N(SetStdHandle), N(GetConsoleMode), N(SetConsoleCtrlHandler), N(FreeConsole),
    N(GetUserDefaultLCID), N(IsValidLocale), N(FlushInstructionCache), N(FreeEnvironmentStringsW), N(SetProcessWorkingSetSize), N(GetDriveTypeW),
    N(GetSystemDirectoryA), N(SetHandleInformation), N(LocalFileTimeToFileTime), N(FileTimeToLocalFileTime), N(OpenMutexW), N(OpenEventW), N(OpenSemaphoreW),
    N(VirtualProtect), N(HeapReAlloc), N(ExitProcess), N(DebugBreak), N(OutputDebugStringW), N(WriteConsoleW), N(GetCPInfo), N(GetStartupInfoW), N(GetStringTypeW),
    N(FileTimeToSystemTime), N(GetLogicalDriveStringsW), N(GetComputerNameW), N(GetProcessWorkingSetSize), N(FormatMessageW),
#undef N
    E("user32.dll", MessageBoxA),
    E("winmm.dll", timeBeginPeriod), E("winmm.dll", timeEndPeriod), E("winmm.dll", timeGetDevCaps), E("winmm.dll", timeGetTime),
    E("ws2_32.dll", WSAStartup), E("ws2_32.dll", WSACleanup), E("ws2_32.dll", WSAGetLastError), E("ws2_32.dll", WSACreateEvent),
    {"ws2_32.dll", "#115", k_WSAStartup}, {"ws2_32.dll", "#116", k_WSACleanup}, {"ws2_32.dll", "#111", k_WSAGetLastError},  // imported by ordinal
    E("ole32.dll", CoInitialize), E("ole32.dll", CoInitializeEx), E("ole32.dll", CoUninitialize), E("ole32.dll", CoTaskMemAlloc), E("ole32.dll", CoTaskMemRealloc), E("ole32.dll", CoTaskMemFree),
    E("oleaut32.dll", SysAllocStringLen), E("oleaut32.dll", SysStringLen), E("oleaut32.dll", SysFreeString),
    E("advapi32.dll", CryptAcquireContextW), E("advapi32.dll", CryptReleaseContext), E("advapi32.dll", CryptGenRandom), E("shell32.dll", SHGetFolderPathW),
    E("version.dll", GetFileVersionInfoSizeW), E("version.dll", GetFileVersionInfoW), E("version.dll", VerQueryValueW), E("psapi.dll", EnumProcessModules),
};
ImportRegistrar g_reg(kDefs);
}  // namespace
}  // namespace native
