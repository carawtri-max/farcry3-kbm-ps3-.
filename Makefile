TARGET   := farcry3_kbm
CC       ?= ppu-gcc
PRXGEN   ?= prx-gen
FSELF    ?= make_self_npdrm

CFLAGS   := -x c -O2 -Wall -fPIC \
            -I$(PSL1GHT)/ppu/include -I$(PS3DEV)/portlibs/ppu/include
LDFLAGS  := -L$(PSL1GHT)/ppu/lib -Wl,--oformat=elf64-powerpc \
            -nostartfiles -e module_start
LIBS     := -lio -lsysmodule -lrt -llv2

all: $(TARGET).sprx

$(TARGET).elf: src/main.cpp
	$(CC) $(CFLAGS) src/main.cpp $(LDFLAGS) $(LIBS) -o $@

$(TARGET).prx: $(TARGET).elf
	$(PRXGEN) $< $@

$(TARGET).sprx: $(TARGET).prx
	$(FSELF) $< $@ || $(FSELF) $< $@ UP0001-FC3KBM000_00-0000000000000000

clean:
	rm -f $(TARGET).elf $(TARGET).prx $(TARGET).sprx
