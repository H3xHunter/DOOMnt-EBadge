# sim/Makefile — native build of the DOOM'nt SDL2 simulator.
#
# game_core.c/.h live in ../core/ (the same file that is copied into the badge
# SDK with firmware/install-into-sdk.sh) -- this Makefile compiles them
# as-is together with platform_sdl.c. It does not need the JieLi SDK.

CC      ?= gcc
CFLAGS  := -std=c11 -Wall -Wextra -O2 -I../core $(shell pkg-config --cflags sdl2)
LDLIBS  := $(shell pkg-config --libs sdl2)

SRCS    := game_core.c platform_sdl.c
vpath %.c ../core
vpath %.h ../core
OBJS    := $(SRCS:.c=.o)
TARGET  := doomnt_sim

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDLIBS)

%.o: %.c game_core.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
