#pragma once

namespace smt {
/// Windows: when the process has no stderr (a GUI program started from a terminal), attaches to the parent's console
/// so the log prints there. With open, also creates a console window when there is none. Does nothing elsewhere.
void attachConsole(bool open);
}
