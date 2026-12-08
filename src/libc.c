/* Natives of game functions whose names libc or the OS also defines (printf, puts, putchar, EnterCriticalSection). Plain C without libc headers, so
   the IDB names can be defined here; SMT_GAME_SYMBOL gives them their own linker symbols. */
#include "compiler.h"

typedef unsigned char u8;
typedef unsigned int u32;
typedef int s32;

void smtLogFormat(u32 format, const u32 *words);
void smtLogText(u32 text, _Bool newline);
void smtLogChar(u8 c);

/* The PS1 callee reads at most this many argument words after the format (asm2c's variadic calls pass them). */
enum { variadicWords = 15 };

void smtEnterCriticalSection(void);

void EnterCriticalSection(void) SMT_GAME_SYMBOL(EnterCriticalSection);
void EnterCriticalSection(void) { smtEnterCriticalSection(); }

s32 printf(u32 p0, ...) SMT_GAME_SYMBOL(printf);
s32 printf(u32 p0, ...)
{
    SMT_VA_LIST list;
    SMT_VA_START(list, p0);
    u32 words[variadicWords];
    for (u32 i = 0; i < variadicWords; i++)
        words[i] = SMT_VA_ARG(list, u32);
    SMT_VA_END(list);
    smtLogFormat(p0, words);
    return 0;
}

s32 puts(u32 p0) SMT_GAME_SYMBOL(puts);
s32 puts(u32 p0)
{
    smtLogText(p0, 1);
    return 0;
}

s32 putchar(s32 p0) SMT_GAME_SYMBOL(putchar);
s32 putchar(s32 p0)
{
    smtLogChar((u8)p0);
    return p0 & 0xFF;
}
