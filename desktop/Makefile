# Desktop test build of esr-doom (same engine + port code as the ESP32 build).
#   make            -> ./doom_headless
#   make run        -> scripted tour, screenshots in out/
#   make soak       -> 4 minutes of random input

ENGINE := ../components/doomgeneric/src
PORT   := ../port
# The ESR rasterizer (git submodule; `git submodule update --init`).
ESR_DIR ?= ../ESR

CC      ?= cc
DEFS    := -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 -DDG_MEMORY_WAD \
           -DDG_FAST_VIDEOBUFFER -DDG_CONFIG_DIR='"./doomdata/"' -DNORMALUNIX -DLINUX -D_DEFAULT_SOURCE \
           -DDG_ESR_RENDER
CXX     ?= c++
CFLAGS  ?= -O2 -g
SAN     ?=
ENGINE_SRC := $(filter-out $(ENGINE)/doomgeneric_%.c,$(wildcard $(ENGINE)/*.c))
OBJDIR  := build

ENGINE_OBJ := $(patsubst $(ENGINE)/%.c,$(OBJDIR)/engine/%.o,$(ENGINE_SRC))
ESR_SRC    := $(wildcard $(ESR_DIR)/src/core/*.cpp)
ESR_OBJ    := $(patsubst $(ESR_DIR)/src/core/%.cpp,$(OBJDIR)/esr/%.o,$(ESR_SRC))
OWN_OBJ    := $(OBJDIR)/esr_port.o $(OBJDIR)/doom_headless.o

doom_headless: $(ENGINE_OBJ) $(ESR_OBJ) $(OWN_OBJ)
	$(CXX) $(SAN) -o $@ $^ -lm

$(OBJDIR)/esr/%.o: $(ESR_DIR)/src/core/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) -std=c++17 $(CFLAGS) $(SAN) -I$(ESR_DIR)/include -c $< -o $@

# Engine: upstream code, its own warnings are not ours to fix.
$(OBJDIR)/engine/%.o: $(ENGINE)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SAN) $(DEFS) -I$(ESR_DIR)/include -w -c $< -o $@

$(OBJDIR)/esr_port.o: $(PORT)/esr_port.c $(PORT)/esr_port.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SAN) $(DEFS) -Wall -Wextra -I$(ENGINE) -c $< -o $@

$(OBJDIR)/doom_headless.o: doom_headless.c $(PORT)/esr_port.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SAN) $(DEFS) -Wall -Wextra -Wno-unused-parameter -I$(ENGINE) -I$(PORT) -I$(ESR_DIR)/include -c $< -o $@

run: doom_headless
	./doom_headless ../wad/packed.bin out tour

soak: doom_headless
	./doom_headless ../wad/packed.bin out soak

clean:
	rm -rf $(OBJDIR) doom_headless out doomdata

.PHONY: run soak clean
