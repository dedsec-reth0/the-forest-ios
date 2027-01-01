// The sound device of FMOD (the game's fmod.dll) and of nothing else: WinMM's waveOut over an SDL audio device.
#include "guest.h"
#include "win.h"

#ifdef FOREST_GRAPHICS
#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace native {
void SignalEventHandle(uint32_t handle);  // kernel32.cpp
namespace {
enum : uint32_t { kNoError = 0, kBadHandle = 5, kNoDriver = 6, kBadFormat = 32, kStillPlaying = 33, kUnprepared = 34 };
enum : uint32_t { kDone = 1, kPrepared = 2, kBeginLoop = 4, kEndLoop = 8, kQueued = 16 };  // WAVEHDR flags
constexpr uint32_t kHandle = 0x00d50000u;
struct Out {
    SDL_AudioDeviceID device = 0;
    uint32_t event = 0, frame = 4, rate = 48000;
    uint64_t played = 0;           // bytes the device has taken from the game's blocks
    std::deque<uint32_t> blocks;   // WAVEHDRs
    uint32_t at = 0, loops = 0;    // of the first: bytes used, times left to play
    uint8_t silence = 0, bits = 16;
    uint64_t late = 0, told = 0;   // frames the mixer did not write in time
};
constexpr uint32_t kPlayed = 0xffff0001u;  // marks a frame of the ring that has been played (1, -1: not to be heard)
std::mutex g_mutex;
Out g_out;

void Play(void*, Uint8* to, int bytes) {
    Uint8* const start = to;
    const int all = bytes;
    bool signal = false;
    uint32_t event = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Out& o = g_out;
        while (bytes > 0 && !o.blocks.empty()) {
            const uint32_t h = o.blocks.front(), size = R32(h + 4), n = std::min<uint32_t>(uint32_t(bytes), size - o.at);
            // Played once: when the mixer comes late (a long frame), there is a short silence, not the same piece again and again.
            uint8_t* from = Ptr<uint8_t>(R32(h)) + o.at;
            if (R32(h + 16) & kBeginLoop && o.bits == 16) {
                uint32_t late = 0;
                for (uint32_t i = 0; i + 4 <= n; i += 4) {
                    uint32_t v;
                    memcpy(&v, from + i, 4);
                    if (v == kPlayed) { v = 0; ++late; }
                    memcpy(to + i, &v, 4);
                    memcpy(from + i, &kPlayed, 4);
                }
                o.late += late;
            } else {
                memcpy(to, from, n);
            }
            to += n; bytes -= int(n); o.at += n; o.played += n;
            if (o.at < size) break;
            o.at = 0;
            // FMOD plays one block round and round and writes into it behind the position.
            if ((R32(h + 16) & (kBeginLoop | kEndLoop)) == (kBeginLoop | kEndLoop) && o.loops > 1) {
                if (o.loops != ~0u) --o.loops;
                continue;
            }
            o.blocks.pop_front();
            o.loops = o.blocks.empty() ? 0 : R32(o.blocks.front() + 20);
            __atomic_store_n(Ptr<uint32_t>(h + 16), (R32(h + 16) & ~kQueued) | kDone, __ATOMIC_RELEASE);
            signal = true;
        }
        if (bytes > 0) memset(to, o.silence, size_t(bytes));
        event = o.event;
        if (o.late > o.told + o.rate / 10) {  // a tenth of a second more
            Log("sound: %.2f s of silence so far, the mixer came late", double(o.late) / o.rate);
            o.told = o.late;
        }
    }
    static FILE* const copy = getenv("FOREST_SOUND_COPY") ? fopen(getenv("FOREST_SOUND_COPY"), "wb") : nullptr;  // what is heard, raw
    if (copy) fwrite(start, 1, size_t(all), copy);
    if (signal && event) SignalEventHandle(event);
}
void Drop(Out& o) {  // every block back to the game
    for (uint32_t h : o.blocks) W32(h + 16, (R32(h + 16) & ~kQueued) | kDone);
    o.blocks.clear();
    o.at = 0;
}

#define K(name) void k_##name(Ctx* c)
// Unity has an FMOD of its own inside the player, which this game does not use: it gets no device, so it costs nothing.
K(waveOutGetNumDevs) { Return(c, R32(c->esp) >= 0x10000000u ? 1 : 0, 0); }
K(waveOutGetDevCapsW) {
    const uint32_t p = Arg(c, 1), n = std::min(Arg(c, 2), 84u);
    uint8_t caps[84] = {};
    const char* name = "iPhone";
    for (int i = 0; name[i]; ++i) caps[8 + 2 * i] = uint8_t(name[i]);
    const uint32_t formats = 0xfffff, channels = 2, support = 0x20;  // sample accurate position
    memcpy(caps + 72, &formats, 4); memcpy(caps + 76, &channels, 2); memcpy(caps + 80, &support, 4);
    memcpy(Ptr<void>(p), caps, n);
    Return(c, kNoError, 3);
}
K(waveOutOpen) {
    const uint32_t f = Arg(c, 2), flags = Arg(c, 5), callback = flags & 0x70000;
    uint16_t tag = R16(f), channels = R16(f + 2), bits = R16(f + 14);
    if (tag == 0xfffe) tag = R16(f + 24);  // WAVEFORMATEXTENSIBLE
    SDL_AudioSpec want = {};
    want.freq = int(R32(f + 4)); want.channels = uint8_t(channels); want.samples = 512; want.callback = Play;
    want.format = tag == 3 && bits == 32 ? AUDIO_F32SYS : tag == 1 && bits == 16 ? AUDIO_S16SYS : tag == 1 && bits == 32 ? AUDIO_S32SYS : tag == 1 && bits == 8 ? AUDIO_U8 : 0;
    Log("sound: waveOutOpen %d Hz, %d channels, %d bits, format %d, flags %x", want.freq, channels, bits, tag, flags);
    if (!want.format || channels > 8) return Return(c, kBadFormat, 6);
    if (flags & 1) return Return(c, kNoError, 6);  // WAVE_FORMAT_QUERY
    if (callback && callback != 0x50000) { Log("sound: callback type %x is not provided", callback); return Return(c, kNoDriver, 6); }
    if (g_out.device) return Return(c, 4, 6);  // MMSYSERR_ALLOCATED
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) { Log("sound: %s", SDL_GetError()); return Return(c, kNoDriver, 6); }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_out = Out();
        g_out.event = callback ? Arg(c, 3) : 0;
        g_out.frame = channels * bits / 8u; g_out.rate = uint32_t(want.freq); g_out.silence = bits == 8 ? 128 : 0; g_out.bits = uint8_t(bits);
    }
    SDL_AudioSpec got;
    g_out.device = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
    if (!g_out.device) { Log("sound: %s", SDL_GetError()); return Return(c, kNoDriver, 6); }
    Log("sound: %s, %d samples at a time", SDL_GetCurrentAudioDriver(), got.samples);
    SDL_PauseAudioDevice(g_out.device, 0);
    if (Arg(c, 0)) W32(Arg(c, 0), kHandle);
    Return(c, kNoError, 6);
}
K(waveOutPrepareHeader) { W32(Arg(c, 1) + 16, R32(Arg(c, 1) + 16) | kPrepared); Return(c, kNoError, 3); }
K(waveOutUnprepareHeader) {
    const uint32_t flags = R32(Arg(c, 1) + 16);
    if (flags & kQueued) return Return(c, kStillPlaying, 3);
    W32(Arg(c, 1) + 16, flags & ~kPrepared);
    Return(c, kNoError, 3);
}
K(waveOutWrite) {
    const uint32_t h = Arg(c, 1);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_out.device) return Return(c, kBadHandle, 3);
    if (!(R32(h + 16) & kPrepared)) return Return(c, kUnprepared, 3);
    if (R32(h + 16) & kQueued) return Return(c, kStillPlaying, 3);
    static const bool trace = getenv("FOREST_TRACE_SOUND");
    if (trace) {
        static uint32_t n = 0, loud = 0;
        const uint8_t* d = Ptr<uint8_t>(R32(h));
        loud += std::any_of(d, d + R32(h + 4), [](uint8_t v) { return v != 0; });
        if (n++ < 6 || n % 200 == 0) Log("sound: block %u: %08x, %u bytes at %08x, flags %x, loops %u; %u not silent, %zu waiting", n, h, R32(h + 4), R32(h), R32(h + 16), R32(h + 20), loud, g_out.blocks.size());
    }
    W32(h + 16, (R32(h + 16) & ~kDone) | kQueued);
    if (g_out.blocks.empty()) g_out.loops = R32(h + 20);
    g_out.blocks.push_back(h);
    Return(c, kNoError, 3);
}
K(waveOutGetPosition) {
    const uint32_t t = Arg(c, 1);
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint64_t frames = g_out.played / g_out.frame;
    switch (R32(t)) {
        case 1: W32(t + 4, uint32_t(frames * 1000 / g_out.rate)); break;
        case 2: W32(t + 4, uint32_t(frames)); break;
        default: W32(t, 4); W32(t + 4, uint32_t(g_out.played)); break;  // TIME_BYTES
    }
    Return(c, kNoError, 3);
}
K(waveOutReset) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Drop(g_out);
    g_out.played = 0;
    Return(c, kNoError, 1);
}
K(waveOutClose) {
    if (const SDL_AudioDeviceID d = g_out.device) SDL_CloseAudioDevice(d);  // waits for Play, so without the lock
    std::lock_guard<std::mutex> lock(g_mutex);
    Drop(g_out);
    g_out = Out();
    Return(c, kNoError, 1);
}
#define E(name) {"winmm.dll", #name, k_##name}
const ImportDef kDefs[] = {E(waveOutGetNumDevs), E(waveOutGetDevCapsW), E(waveOutOpen), E(waveOutPrepareHeader), E(waveOutUnprepareHeader),
                           E(waveOutWrite), E(waveOutGetPosition), E(waveOutReset), E(waveOutClose)};
ImportRegistrar g_reg(kDefs);
}  // namespace
}  // namespace native
#else  // no graphics, no sound
namespace native {
namespace {
void k_waveOutGetNumDevs(Ctx* c) { Return(c, 0, 0); }
const ImportDef kDefs[] = {{"winmm.dll", "waveOutGetNumDevs", k_waveOutGetNumDevs}};
ImportRegistrar g_reg(kDefs);
}  // namespace
}  // namespace native
#endif

// fmod.dll's automatic choice of an output, void(FMOD_OUTPUTTYPE*), as C: WinMM (7). kernel32.cpp patches the machine code alike.
extern "C" void Native_1009d8b0(Ctx* c) {
    W32(native::Arg(c, 0), 7);
    native::Return(c, 0, 0);
}
