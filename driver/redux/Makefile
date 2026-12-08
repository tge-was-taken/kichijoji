# Builds the in-game drivers for PCSX-Redux: build/driver_smt1.elf. Generates build/include/smt1_addrs.h from the names export and syms_smt1.txt. driver.c,
# driver_io.c and their headers are shared with the native port (..).
W := $(HOME)/.local/state/smt-decomp-work/data/runtime
CATALOG := $(HOME)/.local/state/smt-decomp-work/data/catalog
TOOLS := ../../../tools
PORT_TOOLS := ../../tools
SHARED := ..
B := build
G := $(B)/include
CC := mipsel-linux-gnu-gcc
LD := mipsel-linux-gnu-ld
NM := mipsel-linux-gnu-nm
CFLAGS := -O2 -G0 -march=r3000 -mabi=32 -msoft-float -mno-abicalls -fno-pic -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-asynchronous-unwind-tables -nostdinc -Wall -std=gnu11 -I$(G) -Iinclude -I$(SHARED)

all: $(B)/driver_smt1.elf

$(G)/smt1_addrs.h: syms_smt1.txt $(W)/smt1_names.tsv $(TOOLS)/bin/ps1trace | $(G)
	$(TOOLS)/bin/ps1trace addrs $(W)/smt1_names.tsv syms_smt1.txt $@

$(G)/catalog_tables.h: $(SHARED)/scripts/sweeps/event_callers.tsv $(PORT_TOOLS)/bin/sweep | $(G)
	$(PORT_TOOLS)/bin/sweep header $(CATALOG) $< $@ > /dev/null

$(B)/driver_io.o: $(SHARED)/driver_io.c $(SHARED)/driver_io.h $(SHARED)/types.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/redux.o: src/redux.c $(SHARED)/driver_io.h $(SHARED)/types.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

# SMT1
$(B)/driver.o: $(SHARED)/driver.c $(G)/smt1_addrs.h $(SHARED)/game.h $(SHARED)/driver_io.h $(SHARED)/hooks.h \
		$(SHARED)/types.h $(G)/catalog_tables.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/hooks.o: src/hooks.S $(G)/smt1_addrs.h $(SHARED)/game.h | $(B)
	$(CC) $(CFLAGS) -D__ASSEMBLER__ -c -o $@ $<

$(B)/driver_smt1.elf: $(B)/driver.o $(B)/driver_io.o $(B)/redux.o $(B)/hooks.o src/driver.ld
	$(LD) --no-warn-rwx-segments -T src/driver.ld -o $@ $(B)/driver.o $(B)/driver_io.o $(B)/redux.o $(B)/hooks.o
	$(NM) -n $@ > $(B)/driver_smt1.map

$(B) $(G):
	mkdir -p $@

clean:
	rm -rf $(B)

.PHONY: all clean
