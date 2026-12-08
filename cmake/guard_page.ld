/* The page after the game data section, protected at startup (src/section_elf.cpp): a game write past the end of game
   memory faults there instead of changing the host's .bss. */
SECTIONS {
    smt_guard (NOLOAD) : ALIGN(4096) {
        smtGuardPage = .;
        . += 4096;
    }
}
INSERT AFTER smt_data;
