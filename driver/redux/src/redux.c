/* The driver's system calls on PCSX-Redux (driver_io.h): PCdrv files, the interrupt mask and the guest command ports. */
#include "driver_io.h"

/* PCSX-Redux guest command port: TRACE_TAG starts a trace session; the exit port ends a -testmode run. */
#define PCSX_CMD_PORT ((void *volatile *)0x1f8020a4)
#define PCSX_CMD_MAGIC 0x444d4358
#define PCSX_CMD_TRACE_TAG 7
#define PCSX_EXIT_PORT ((volatile u16 *)0x1f802082)
/* Main RAM in KSEG0 (Redux runs with -8mb). */
#define RAM_START 0x80000000u
#define RAM_END 0x80800000u

/* GCC calls memset for a large compound literal store even when freestanding. The stores go through a volatile
   pointer so the loop does not become a memset call itself. */
void *memset(void *dst, int value, u32 count) {
	volatile u8 *p = dst;
	while (count-- > 0)
		*p++ = (u8)value;
	return dst;
}

s32 pcOpen(const char *name, s32 mode) {
	register const char *a0 asm("a0") = name;
	register const char *a1 asm("a1") = name;
	register s32 a2 asm("a2") = mode;
	register s32 v0 asm("v0");
	register s32 v1 asm("v1");
	__asm__ volatile("break 0, 0x103" : "=r"(v0), "=r"(v1) : "r"(a0), "r"(a1), "r"(a2) : "memory");
	return v0 == 0 ? v1 : -1;
}

s32 pcCreate(const char *name) {
	register const char *a0 asm("a0") = name;
	register const char *a1 asm("a1") = name;
	register s32 a2 asm("a2") = 0;
	register s32 v0 asm("v0");
	register s32 v1 asm("v1");
	__asm__ volatile("break 0, 0x102" : "=r"(v0), "=r"(v1) : "r"(a0), "r"(a1), "r"(a2) : "memory");
	return v0 == 0 ? v1 : -1;
}

void pcClose(s32 fd) {
	register s32 a0 asm("a0") = fd;
	register s32 a1 asm("a1") = fd;
	register s32 v0 asm("v0");
	__asm__ volatile("break 0, 0x104" : "=r"(v0) : "r"(a0), "r"(a1) : "v1", "memory");
}

s32 pcRead(s32 fd, void *buf, u32 len) {
	register s32 a0 asm("a0") = 0;
	register s32 a1 asm("a1") = fd;
	register u32 a2 asm("a2") = len;
	register void *a3 asm("a3") = buf;
	register s32 v0 asm("v0");
	register s32 v1 asm("v1");
	__asm__ volatile("break 0, 0x105" : "=r"(v0), "=r"(v1) : "r"(a0), "r"(a1), "r"(a2), "r"(a3) : "memory");
	return v0 == 0 ? v1 : -1;
}

void pcWrite(s32 fd, const void *buf, u32 len) {
	register s32 a0 asm("a0") = 0;
	register s32 a1 asm("a1") = fd;
	register u32 a2 asm("a2") = len;
	register const void *a3 asm("a3") = buf;
	register s32 v0 asm("v0");
	register s32 v1 asm("v1");
	__asm__ volatile("break 0, 0x106" : "=r"(v0), "=r"(v1) : "r"(a0), "r"(a1), "r"(a2), "r"(a3) : "memory");
}

bool drvIsGameAddress(const void *p) {
	return (u32)p >= RAM_START && (u32)p < RAM_END;
}

u32 drvDisableIrq(void) {
	u32 sr;
	__asm__ volatile("mfc0 %0, $12\n\tnop" : "=r"(sr));
	__asm__ volatile("mtc0 %0, $12\n\tnop\n\tnop" : : "r"(sr & ~1u));
	return sr;
}

void drvRestoreIrq(u32 sr) {
	__asm__ volatile("mtc0 %0, $12\n\tnop\n\tnop" : : "r"(sr));
}

u8 *drvGetRetryPrompt(void) {
	return NULL;
}

void drvRequestState(s32 request) {
	(void)request;
}

s32 drvGetStateCount(s32 which) {
	(void)which;
	return 0;
}

s32 drvGetAutosaveWrites(void) {
	return 0;
}

bool drvIsAutosaveShown(void) {
	return false;
}

bool drvIsCardBusy(void) {
	return false;
}

s32 drvGetOptionsPage(void) {
	return 0;
}

s32 drvGetOptionsRow(void) {
	return 0;
}

s32 drvGetOptionsValue(void) {
	return 0;
}

void drvRequestClose(void) {
}

void drvToggleScreenMode(void) {
}

bool drvSetSetting(const char *text) {
	(void)text;
	return false;
}

void drvLoseDevice(void) {
}

bool drvIsQuitShown(void) {
	return false;
}


void drvSendTag(drvTraceTag_t *tag, const char *text) {
	tag->magic = PCSX_CMD_MAGIC;
	tag->op = PCSX_CMD_TRACE_TAG;
	tag->size = sizeof(*tag);
	tag->status = 1;
	tag->text = text;
	__asm__ volatile("" : : : "memory");
	*PCSX_CMD_PORT = tag;
	__asm__ volatile("" : : : "memory");
}

void drvExitRun(void) {
	*PCSX_EXIT_PORT = 0;
}
