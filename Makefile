TARGET   := farcry3_kbm
CXX      := ppu-g++
PRXGEN   := prx-gen
FSELF    := make_fself

CXXFLAGS := -O2 -Wall -fno-exceptions -fno-rtti -fPIC \
            -I$(PSL1GHT)/ppu/include -I$(PS3DEV)/portlibs/ppu/include
LDFLAGS  := -L$(PSL1GHT)/ppu/lib -Wl,--oformat=elf64-powerpc \
            -nostartfiles -e module_start
LIBS     := -lio -lsysmodule -lrt -llv2

all: $(TARGET).sprx

$(TARGET).elf: src/main.cpp
	$(CXX) $(CXXFLAGS) src/main.cpp $(LDFLAGS) $(LIBS) -o $@

$(TARGET).prx: $(TARGET).elf
	$(PRXGEN) $< $@

$(TARGET).sprx: $(TARGET).prx
	$(FSELF) $< $@

clean:
	rm -f $(TARGET).elf $(TARGET).prx $(TARGET).sprx
