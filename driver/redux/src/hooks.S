/* The .patch table the PCSX-Redux -driver loader applies when the game reaches .patch_pc (the EXE entry).
   Each entry is {address, retail word, new word}; every hook replaces a jal, so the driver functions are
   plain C functions with the callee's arguments. */
#include "game.h"

	.section .patch_pc, "a"
	.word ADDR_exeEntry

	.set noreorder
	.section .patch, "a"
	.word ADDR_hookPadUpdate, ADDR_hookPadUpdateWord
	jal driver_pad_update
	.word ADDR_hookVSync, ADDR_hookVSyncWord
	jal driver_vblank
	.word ADDR_hookOverlayLoaded, ADDR_hookOverlayLoadedWord
	jal driver_overlay_loaded
	.word ADDR_hookMoviePadsOpen, ADDR_hookMoviePadsWord
	jal driver_movie_pads
	.word ADDR_hookMoviePadsSkip, ADDR_hookMoviePadsWord
	jal driver_movie_pads
	.word ADDR_hookMoviePadsAbort, ADDR_hookMoviePadsWord
	jal driver_movie_pads
	.word ADDR_hookEventRand, ADDR_hookEventRandWord
	jal driver_event_rand
	.word ADDR_hookLvupDown, ADDR_hookLvupDownWord
	jal driver_lvup_down
	.word ADDR_hookEventCmd, ADDR_hookEventCmdWord
	jal driver_event_cmd
	.word ADDR_hookTalkStart, ADDR_hookTalkStartWord
	jal driver_talk_start
	.word ADDR_hookEncountRand, ADDR_hookEncountRandWord
	jal driver_encount_rand
	.word ADDR_hookEncountRoll, ADDR_hookEncountRollWord
	jal driver_encount_roll
