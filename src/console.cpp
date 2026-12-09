#include "console.h"

#ifdef _WIN32
#include <cstdio>
#include <windows.h>

namespace smt {
namespace {
bool hasStderr() {
    const HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
    return handle && handle != INVALID_HANDLE_VALUE;
}
}

void attachConsole(bool open) {
    static bool attached = false;
    if (attached || hasStderr())
        return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && !(open && AllocConsole()))
        return;
    attached = true;
    std::freopen("CONOUT$", "w", stderr);
    std::freopen("CONOUT$", "w", stdout);
}
}
#else
namespace smt {
void attachConsole(bool) {}
}
#endif
