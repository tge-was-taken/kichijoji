/* The game calls the driver replaces, with the callee's arguments (Redux: jal patches in hooks.S; the port: calls at
   the same sites in src/patch.c and src/movie.cpp). */
#ifndef HOOKS_H
#define HOOKS_H

#include "types.h"

/* GameLoop's VSync(2): counts the frame and runs the script; unpaced, the frame does not wait. */
s32 driver_vblank(s32 mode);
/* GameLoop's padUpdate: writes the scripted buttons into the pad buffer, then runs padUpdate. */
void driver_pad_update(void);
/* OnOverlayLoaded's SetOverlaySlot(id, slot): records and logs the load, then calls it. */
s32 driver_overlay_loaded(s32 id, s32 slot);
/* movPlay's movReadPads: START while movies are skipped. */
u32 driver_movie_pads(void);
/* evtCmdIfRand's D1RandGet: the rolls a boss item's path takes. */
s32 driver_event_rand(void);
/* evtRunScript's evtExecCmd(work): sees each command's pc, then runs it. */
s32 driver_event_cmd(u8 *work);
/* BtTalkRun's evtStartScript(work, 40, 0, 999, 0): the talk item's procedure in place of 40:0. */
void driver_talk_start(u8 *work, s32 file, s32 proc, s32 mode, s32 hud);
/* D1EncEnmGet's D1RandGet: the talk item's demon in the encounter row. */
s32 driver_encount_rand(void);
/* dngCheckEncount's D1EncRollChk(level, attr): expert mode's encounter roll, passed for the talk item's walk. */
s32 driver_encount_roll(s32 level, s32 attr);
/* Port only, BtAtkEemyAct's D1DevActGet(demon): the enemyact item's action. */
s32 driver_enemy_act(s32 demon);
/* lvupAllocProc's padTestRepeat(port, bit) down test. */
s32 driver_lvup_down(s32 port, s32 bit);
/* Port only, from the pad's rumble (src/main.cpp): logs `- rumble EVENT level= low= high= ms=` for each request. */
void driver_rumble(const char *event, s32 level, s32 low, s32 high, s32 milliseconds);
/* Port only, from the battle and dungeon damage hooks (src/patch.c): logs `- damage chr= value= from=` for each HP
   damage; FROM is the attacker's chr, -1 for a trap or floor. */
void driver_damage(s32 chr, s32 value, s32 from);

#endif
