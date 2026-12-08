#include "log.h"
#include "functions.h"
#include "table.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace smt {
namespace {
u32 lookUp(const std::vector<u32> &table, u32 start, u32 address, u32 step) {
    const u32 offset = address - start;
    if (offset % step || offset / step >= table.size())
        return 0;
    return table[offset / step];
}

void fill(std::vector<u32> &table, u32 start, u32 address, u32 step, u32 value) {
    const u32 index = (address - start) / step;
    if (index >= table.size())
        table.resize(index + 1);
    table[index] = value;
}
}

FunctionIndex::FunctionIndex() {
    exeStart = windowStart = hostStart = UINT32_MAX;
    for (u32 i = 0; i < smtTable_functionCount; i++) {
        const GameFunction &f = smtTable_functions[i];
        (f.overlay < 0 ? exeStart : windowStart) = std::min(f.overlay < 0 ? exeStart : windowStart, f.game);
        if (f.host)
            hostStart = std::min(hostStart, f.host);
    }
    for (u32 i = 0; i < smtTable_functionCount; i++) {
        const GameFunction &f = smtTable_functions[i];
        if (!f.host)
            continue;
        if ((f.host - hostStart) % hostStep) {
            logError("%s: %s at host %08X is not %u bytes on from %08X", __func__, getName(f.name), f.host,
                hostStep, hostStart);
            std::abort();
        }
        if (f.overlay < 0)
            fill(exe, exeStart, f.game, 4, f.host);
        else
            fill(overlays.at(static_cast<std::size_t>(f.overlay)), windowStart, f.game, 4, f.host);
        fill(hosts, hostStart, f.host, hostStep, f.game);
        fill(calls, hostStart, f.host, hostStep, f.call);
        fill(flags, hostStart, f.host, hostStep, f.flags);
    }
}

u32 FunctionIndex::getHost(u32 game, s32 overlay) const {
    if (u32 host = lookUp(exe, exeStart, game, 4))
        return host;
    if (overlay < 0 || overlay >= static_cast<s32>(overlays.size()))
        return 0;
    return lookUp(overlays[static_cast<std::size_t>(overlay)], windowStart, game, 4);
}

u32 FunctionIndex::getGame(u32 host) const { return lookUp(hosts, hostStart, host, hostStep); }

u32 FunctionIndex::getCall(u32 host) const { return lookUp(calls, hostStart, host, hostStep); }

u32 FunctionIndex::getFlags(u32 host) const { return lookUp(flags, hostStart, host, hostStep); }

std::size_t FunctionIndex::getSize() const {
    std::size_t words = exe.size() + hosts.size() + calls.size() + flags.size();
    for (const auto &o : overlays)
        words += o.size();
    return words * sizeof(u32);
}

const FunctionIndex &getFunctionIndex() {
    static const FunctionIndex index;
    return index;
}
}
