CC      := m68k-amigaos-gcc
CFLAGS  := -O2 -noixemul -m68000 -Wall -Isrc
TARGET  := FloppyCheck
SRCS    := src/main.c src/gui.c src/disk.c src/format.c src/log.c
OBJS    := $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@

src/main.o:   src/main.c   src/disk.h src/gui.h src/log.h
src/gui.o:    src/gui.c    src/config.h src/disk.h src/gui.h src/log.h
src/disk.o:   src/disk.c   src/config.h src/disk.h src/format.h src/gui.h src/log.h
src/format.o: src/format.c src/format.h src/log.h
src/log.o:    src/log.c    src/log.h

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJS)
