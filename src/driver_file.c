/* The driver's system calls (driver/driver_io.h) in the port: files through the runtime (src/driver.cpp), which takes
   their addresses as integers; no trace tags. Masking interrupts takes the interrupt mask, so the vblank handler
   cannot rewrite the pad buffer meanwhile. */
#include "driver_io.h"

s32 smtOpenDriverFile(u32 name, u32 create);
void smtCloseDriverFile(s32 fd);
s32 smtReadDriverFile(s32 fd, u32 buffer, u32 size);
void smtWriteDriverFile(s32 fd, u32 buffer, u32 size);
void smtEndRun(void);
u32 smtIsGameAddress(u32 address);
u32 btGetRetryPrompt(void);
void smtRequestSaveState(u32 request);
u32 smtGetSaveStateCount(u32 which);
u32 smtGetAutosaveWrites(void);
u32 smtIsAutosaveShown(void);
u32 smtIsCardBusy(void);
s32 smtGetOptionsPage(void);
s32 smtGetOptionsRow(void);
s32 smtGetOptionsValue(void);
void smtRequestClose(void);
void smtToggleScreenMode(void);
u32 smtSetSetting(const char *text);
void smtLoseGpuDevice(void);
u32 smtIsQuitShown(void);
void smtMaskInterrupts(void);
void smtUnmaskInterrupts(void);

#define DRIVER_ADDR(p) ((u32)(__UINTPTR_TYPE__)(p))

s32 pcOpen(const char *name, s32 mode) {
    (void)mode;
    return smtOpenDriverFile(DRIVER_ADDR(name), false);
}

s32 pcCreate(const char *name) { return smtOpenDriverFile(DRIVER_ADDR(name), true); }

void pcClose(s32 fd) { smtCloseDriverFile(fd); }

s32 pcRead(s32 fd, void *buf, u32 len) { return smtReadDriverFile(fd, DRIVER_ADDR(buf), len); }

void pcWrite(s32 fd, const void *buf, u32 len) { smtWriteDriverFile(fd, DRIVER_ADDR(buf), len); }

bool drvIsGameAddress(const void *p) { return smtIsGameAddress(DRIVER_ADDR(p)) != 0; }

u32 drvDisableIrq(void) {
    smtMaskInterrupts();
    return 0;
}

void drvRestoreIrq(u32 sr) {
    (void)sr;
    smtUnmaskInterrupts();
}

void drvSendTag(drvTraceTag_t *tag, const char *text) {
    tag->status = 0;
    tag->text = text;
}

void drvExitRun(void) { smtEndRun(); }

u8 *drvGetRetryPrompt(void) { return (u8 *)(__UINTPTR_TYPE__)btGetRetryPrompt(); }

void drvRequestState(s32 request) { smtRequestSaveState((u32)request); }

s32 drvGetStateCount(s32 which) { return (s32)smtGetSaveStateCount((u32)which); }

s32 drvGetAutosaveWrites(void) { return (s32)smtGetAutosaveWrites(); }

bool drvIsAutosaveShown(void) { return smtIsAutosaveShown() != 0; }

bool drvIsCardBusy(void) { return smtIsCardBusy() != 0; }
s32 drvGetOptionsPage(void) { return smtGetOptionsPage(); }
s32 drvGetOptionsRow(void) { return smtGetOptionsRow(); }
s32 drvGetOptionsValue(void) { return smtGetOptionsValue(); }
void drvRequestClose(void) { smtRequestClose(); }
void drvToggleScreenMode(void) { smtToggleScreenMode(); }
bool drvSetSetting(const char *text) { return smtSetSetting(text) != 0; }
void drvLoseDevice(void) { smtLoseGpuDevice(); }
bool drvIsQuitShown(void) { return smtIsQuitShown() != 0; }
