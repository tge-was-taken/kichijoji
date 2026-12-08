/* The driver's input and output: text output and script parsing (driver_io.c), and the files and system calls each
   build provides (PCSX-Redux: redux.c; the native port: src/driver_file.c). */
#ifndef DRIVER_IO_H
#define DRIVER_IO_H

#include "types.h"

typedef struct {
	u32 magic;
	u32 op;
	u32 size;
	volatile u32 status;
	const char *text;
} drvTraceTag_t;

typedef struct {
	const char *name;
	u32 bit;
} drvButton_t;

/* Files: script.txt and result.txt (Redux: PCdrv, relative to -pcdrvbase; the port: --script and the working
   directory); -1 on failure. */
s32 pcOpen(const char *name, s32 mode);
s32 pcCreate(const char *name);
void pcClose(s32 fd);
s32 pcRead(s32 fd, void *buf, u32 len);
void pcWrite(s32 fd, const void *buf, u32 len);

/* Whether P points into game memory (a task word may hold another value while the task starts). */
bool drvIsGameAddress(const void *p);
/* Keeps the vblank handler from rewriting the pad buffer while the driver writes it. */
u32 drvDisableIrq(void);
void drvRestoreIrq(u32 sr);
/* The work of the port's Retry / Give up window after a lost battle (play.retry_battle), NULL when none; Redux has
   no such window. */
u8 *drvGetRetryPrompt(void);
/* Save states (play.save_states): a request as the hotkeys make it, taken at the next frame start; Redux has none. */
#define STATE_REQUEST_SAVE 1
#define STATE_REQUEST_LOAD 2
void drvRequestState(s32 request);
/* The save state counts so far (Redux: 0): states taken, states loaded, requests refused, files written. */
#define STATE_COUNT_TAKEN 0
#define STATE_COUNT_LOADED 1
#define STATE_COUNT_REFUSED 2
#define STATE_COUNT_WRITES 3
#define STATE_COUNTS 4
s32 drvGetStateCount(s32 which);
/* Autosave file writes so far (play.autosave; Redux: 0). */
s32 drvGetAutosaveWrites(void);
/* The autosave indicator shows this frame (Redux: false). */
bool drvIsAutosaveShown(void);
/* A window close and Alt+Enter as the port's window gets them, and whether the quit prompt shows (Redux: none). */
void drvRequestClose(void);
void drvToggleScreenMode(void);
/* Sets a setting from "KEY VALUE" as the options screen does; false when the key or value is unknown (Redux: false). */
bool drvSetSetting(const char *text);
/* Takes the GPU device as lost, so the port makes it again (Redux: none). */
void drvLoseDevice(void);
bool drvIsQuitShown(void);
/* A memory card command is waiting for MemCardSync (Redux: false). */
bool drvIsCardBusy(void);
/* The options screen's page (0 the game's CONFIG page, else a port page) and the cursor row and value of a port page
   (Redux: page 0). */
s32 drvGetOptionsPage(void);
s32 drvGetOptionsRow(void);
s32 drvGetOptionsValue(void);

u32 drvStrLen(const char *s);
char *drvAppendStr(char *dst, const char *s);
char *drvAppendInt(char *dst, s32 value);
char *drvAppendHex(char *dst, u32 value);
/* Appends " NAME=VALUE". */
char *drvAppendField(char *dst, const char *name, s32 value);

bool drvIsSpace(char c);
/* Parses a decimal (optionally negative) or 0x hex number; returns the position after it, or NULL. */
const char *drvParseInt(const char *p, s32 *out);
/* Advances *pp past WORD when it is the next whole word. */
bool drvMatchWord(const char **pp, const char *word);
/* Copies the next word (at most MAX characters) to DST. */
void drvCopyWord(const char *p, char *dst, u32 max);
/* Parses NAME[+NAME...] from BUTTONS into a mask; returns the position after it, or NULL. */
const char *drvParseButtons(const char *p, const drvButton_t *buttons, u32 count, s32 *out);

/* Starts trace session TEXT; TAG must stay valid until the emulator has read it (status 0 once done; the port has no
   trace and sets 0 at once). */
void drvSendTag(drvTraceTag_t *tag, const char *text);
/* Ends the run (Redux -testmode, the port's game loop). */
void drvExitRun(void);

#endif
