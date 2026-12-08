// Natives of libetc (vblank), the BIOS and libc output: replace.tsv rows "vblank service", "bios service" and
// "debug output".
#include "game.h"
#include "native_cpp.h"
#include "runtime.h"
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <string>

using namespace smt;

namespace {
Runtime &runtime() { return getRuntime(); }

constexpr u32 variadicWords = 15;

// Formats a PS1 printf call: the format is argument 0, the values follow as argument words.
std::string formatGame(u32 first, const u32 (&words)[variadicWords]) {
    const std::string_view format = getGameString(first, 1024);
    std::string out;
    u32 argument = 0;
    auto next = [&] {
        return argument < variadicWords ? words[argument++] : 0u;
    };
    for (std::size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%') {
            out += format[i];
            continue;
        }
        std::string spec = "%";
        while (++i < format.size() && std::string_view("-+ #0123456789.l").find(format[i]) != std::string_view::npos)
            spec += format[i] == 'l' ? "" : std::string(1, format[i]);
        if (i >= format.size())
            break;
        const char conversion = format[i];
        char text[512];
        switch (conversion) {
        case 'd': case 'i':
            std::snprintf(text, sizeof text, (spec + "d").c_str(), static_cast<s32>(next()));
            break;
        case 'u': case 'x': case 'X': case 'o': case 'c':
            std::snprintf(text, sizeof text, (spec + conversion).c_str(), next());
            break;
        case 's':
            std::snprintf(text, sizeof text, (spec + "s").c_str(), std::string(getGameString(next())).c_str());
            break;
        case 'p':
            std::snprintf(text, sizeof text, "%08x", next());
            break;
        default:
            std::snprintf(text, sizeof text, "%%");
            break;
        }
        out += text;
    }
    return out;
}
}

// A frame's place on the display's timeline is the vblank its VSync waited for: the count when the frame is set can
// be later, as audio vblanks come in bursts.
extern "C" s32 VSync(s32 p0) {
    Runtime &state = runtime();
    const u32 lines = state.vblank.vsync(p0);
    if (p0 == 0 || p0 > 1)
        state.display.vblanks.store(state.vblank.lastWait, std::memory_order_relaxed);
    return static_cast<s32>(lines);
}

extern "C" u32 VSyncCallbacks(s32 p0, u32 p1) { return runtime().vblank.setCallback(p0, p1); }

extern "C" s32 VSyncCallback(s32 p0) { return static_cast<s32>(runtime().vblank.setCallback(4, p0)); }

extern "C" s32 ResetCallback(void) { return 0; }

extern "C" s32 StartRCnt(u32 p0) {
    (void)p0;
    return 1;
}


extern "C" void smtEnterCriticalSection(void) { runtime().interruptMask.enterCritical(); }

extern "C" void ExitCriticalSection(void) { runtime().interruptMask.exitCritical(); }

extern "C" void FlushCache(void) {}

extern "C" void InitHeap(u32 p0, s32 p1) {
    (void)p0, (void)p1;
}

extern "C" void smtLogFormat(u32 format, const u32 *words) {
    u32 copy[variadicWords];
    std::copy_n(words, variadicWords, copy);
    const std::string text = formatGame(format, copy);
    std::fwrite(text.data(), 1, text.size(), stderr);
}

extern "C" void smtLogText(u32 text, bool newline) {
    const std::string_view view = getGameString(text, 1024);
    std::fwrite(view.data(), 1, view.size(), stderr);
    if (newline)
        std::fputc('\n', stderr);
}

extern "C" void smtLogChar(u8 c) { std::fputc(c, stderr); }

extern "C" s32 _putchar(s32 p0) {
    smtLogChar(static_cast<u8>(p0));
    return p0 & 0xFF;
}

extern "C" s32 _putchar_flash(void) { return 0; }
