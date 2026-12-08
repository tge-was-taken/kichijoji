#pragma once
#include "types.h"
#include <string_view>

namespace smt {
/// Sets the user name and computer name that scrubPersonalData removes (names under 3 characters are ignored).
void setScrubNames(std::string_view userName, std::string_view computerName);
/// Takes the user name and computer name of this machine from the environment, once at startup.
void readScrubNames(std::string_view userName);
/// Copies `text` to `out` (NUL ended, cut to `outSize`) with home paths (C:\Users\NAME, /home/NAME, /Users/NAME) changed
/// to "~", email addresses to "<email>", the user name to "<user>" and the computer name to "<host>". Does not
/// allocate, so crash handlers may call it. @return the length written
u32 scrubPersonalData(const char *text, u32 length, char *out, u32 outSize);
}
