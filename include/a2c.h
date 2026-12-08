/* Helpers for the marked C that tools/asm2c.cs writes. Every pointer here is __ptr32 __uptr
   after marking, so a u32 register local holds a host address of game memory. R3000 semantics as Redux runs them. */
#pragma once

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef long long s64;
typedef __UINTPTR_TYPE__ uptr;
typedef _Bool a2c_bool;
/* Set at start (game.cpp): the game runs the English patch's code and data. */
extern a2c_bool smtEnglishText;
/* The interrupt mask around the functions src/threading.tsv lists (asm2c's wrappers); nothing outside a game run. */
void smtMaskInterrupts(void);
void smtUnmaskInterrupts(void);

#include "compiler.h"

/* The IDB's struct types, in the marked layout the game data uses. */
#include "game_types.h"

/* Locals the translation sets for the PS1's sake (saved registers, ra) may never be read again. */
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-but-set-parameter"

/* An entry of the function table: game address, IDB address, overlay index (-1: the EXE), flags, host body, and the
   integer entry that calls it with argument words (a0-a3, then the stack words) and returns v0 (0 without a body). */
enum {
    A2C_TRANSLATED = 1,
    A2C_REPLACED = 2,
    A2C_MISSING = 4,
    A2C_USES_GTE = 8,
    A2C_RETURNS_VALUE = 16,
    A2C_EXACT = 32,
};
struct A2cFunction {
    u32 game;
    u32 ida;
    s32 overlay;
    u32 flags;
    void (*host)(void);
    u32 (*call)(const u32 *words);
    const char *name;
};
/* A data block: game start, size, overlay index (-1: always present), host start. */
struct A2cBlock {
    u32 game;
    u32 size;
    s32 overlay;
    u8 *host;
    const char *name;
};

/* A jump table: game start, size in bytes, overlay index (-1: the EXE). */
struct A2cJumpTable {
    u32 game;
    u32 size;
    s32 overlay;
};

/* Native runtime, integers only. */
u32 smtGteRead(u32 reg);
void smtGteWrite(u32 reg, u32 value);
void smtGteCommand(u32 word);
/* SWC2: data register reg stored at a host address (SXY points also go to the screen table). */
void smtGteStore(u32 address, u32 reg);
SMT_NORETURN void a2cBreak(u32 pc);
SMT_NORETURN void a2cBadJump(u32 value, u32 pc);
SMT_BAD_READ_NORETURN void a2cBadRead(u32 address, u32 pc);
typedef enum { A2C_READ, A2C_WRITE } A2cAccess;
/* Aborts naming the range unless address..address + size is game memory: the smt_data section or the game thread's
   stack, and for a read also the executable's image. pc: the IDB address of the checking function. */
void a2cCheckRange(u32 address, u32 size, A2cAccess access, u32 pc);
/* Access check build: the host address to access for base + disp (a zeroed scratch word where the address is in no
   game block or frame), logging each PS1 pc (IDB address) once per kind. */
u32 a2cCheckAccess(u32 base, s32 disp, u32 size, u32 pc, u32 write);
/* The frame array's range, registered while its function runs. */
u32 a2cEnterFrame(u32 frame, u32 size);
void a2cLeaveFrame(u32 *frame);
u32 a2cCheckFunc(u32 address, u32 pc);

/* The host address of a data label, block or function. */
#define A2C_ADDR(sym) ((u32)(uptr)(sym))
/* A game pointer value (host addresses, as the data blocks hold them) as the host pointer it is. */
#define A2C_PTR(v) ((uptr)(u32)(v))
/* Game memory at a host address plus a displacement (the displacement folds into the access). */
#define A2C_MEM(T, base, disp) (*(T *)((u8 *)(uptr)(u32)(base) + (disp)))
/* A2C_MEM through the access check (asm2c translate ... check). */
#define A2C_MEM_CHECKED(T, base, disp, pc, write) \
    (*(T *)(uptr)a2cCheckAccess((u32)(base), (s32)(disp), sizeof(T), (pc), (write)))
#define A2C_FRAME_CHECK(frame) u32 a2c_frame SMT_CLEANUP(a2cLeaveFrame) = a2cEnterFrame(A2C_ADDR(frame), sizeof(frame))
/* A byte or halfword of a frame word held in a u32 local (little endian, as the PS1 stack). */
#define A2C_SLOT_GET(T, slot, disp) ((T)((slot) >> (8 * (disp))))
#define A2C_SLOT_SET(T, slot, disp, v) \
    ((slot) = ((slot) & ~((u32)(T)~(T)0 << (8 * (disp)))) | ((u32)(T)(v) << (8 * (disp))))
/* A struct passed by value as its o32 argument words, and a struct value built from words. */
#define A2C_WORDS(T, n) union { T value; u32 words[n]; }
#define A2C_STRUCT(T, n, ...) (((A2C_WORDS(T, n)){ .words = { __VA_ARGS__ } }).value)
/* An indirect call through a register, typed by the pointer's IDB type; debug builds check that the address is a
   game function. */
#ifdef NDEBUG
#define A2C_FUNC(T, reg, pc) ((T)(uptr)(u32)(reg))
#else
#define A2C_FUNC(T, reg, pc) ((T)(uptr)a2cCheckFunc((reg), (pc)))
#endif
#define A2C_SET_HILO(v)                 \
    do {                                \
        u64 a2c_v = (u64)(v);           \
        lo = (u32)a2c_v;                \
        hi = (u32)(a2c_v >> 32);        \
    } while (0)
#define A2C_MULS(a, b) ((u64)((s64)(s32)(a) * (s32)(b)))
#define A2C_MULU(a, b) ((u64)(u32)(a) * (u32)(b))

/* div and divu as the R3000 gives them: a zero divisor leaves the dividend in hi and -1 (or 1 for a negative
   dividend) in lo; INT_MIN / -1 gives INT_MIN and 0. Result lo | hi << 32. */
static inline u64 a2cDiv(u32 a, u32 b)
{
    s32 x = (s32)a, y = (s32)b;
    if (y == 0)
        return ((u64)a << 32) | (x < 0 ? 1u : 0xFFFFFFFFu);
    if (x == (s32)0x80000000 && y == -1)
        return 0x80000000u;
    return ((u64)(u32)(x % y) << 32) | (u32)(x / y);
}

static inline u64 a2cDivu(u32 a, u32 b)
{
    if (b == 0)
        return ((u64)a << 32) | 0xFFFFFFFFu;
    return ((u64)(a % b) << 32) | (a / b);
}

/* Unaligned word access, little endian. Only the bytes the instruction uses are touched; a host address keeps the
   PS1 address's low bits (blocks are 16-aligned). */
static inline u32 a2cLwl(u32 addr, u32 rt)
{
    u32 n = (addr & 3) + 1, v = 0;
    for (u32 i = 0; i < n; i++)
        v |= (u32)A2C_MEM(u8, (addr & ~3u) + i, 0) << (8 * (4 - n + i));
    return n == 4 ? v : (rt & (0xFFFFFFFFu >> (8 * n))) | v;
}

static inline u32 a2cLwr(u32 addr, u32 rt)
{
    u32 n = 4 - (addr & 3), v = 0;
    for (u32 i = 0; i < n; i++)
        v |= (u32)A2C_MEM(u8, addr + i, 0) << (8 * i);
    return n == 4 ? v : (rt & (0xFFFFFFFFu << (8 * n))) | v;
}

static inline void a2cSwl(u32 addr, u32 rt)
{
    u32 n = (addr & 3) + 1;
    for (u32 i = 0; i < n; i++)
        A2C_MEM(u8, (addr & ~3u) + i, 0) = (u8)(rt >> (8 * (4 - n + i)));
}

static inline void a2cSwr(u32 addr, u32 rt)
{
    u32 n = 4 - (addr & 3);
    for (u32 i = 0; i < n; i++)
        A2C_MEM(u8, addr + i, 0) = (u8)(rt >> (8 * i));
}
