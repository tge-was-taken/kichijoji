#pragma once
#include <string>

namespace smt {
/// In a public release, starts sending crash reports: a minidump with the crash report and the log for a fault, the
/// report alone for a terminate or a hang. The crashpad database goes in `logDir`. @return whether it started
bool startCrashUpload(const std::string &logDir);
/// Ends the crash upload at a normal exit.
void stopCrashUpload();
}
