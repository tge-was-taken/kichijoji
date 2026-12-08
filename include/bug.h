#pragma once
/* Original game bugs (docs/bugs.md): FIX_BUG(id) is true when the settings fix bug `id` of src/bugs.tsv. A matching
   build defines it as 0, so the original code compiles to the original bytes. C units include a2c.h first. */
#include "bug_ids.h"

#ifdef __cplusplus
#include "types.h"
extern "C" smt::s32 smtIsBugFixed(smt::u32 id);
namespace smt {
struct PlaySettings;
/// Sets which bugs FIX_BUG reports fixed; any thread.
void applyBugSettings(const PlaySettings &play);
}
#else
s32 smtIsBugFixed(u32 id);
#endif

#define FIX_BUG(id) smtIsBugFixed(BUG_##id)
