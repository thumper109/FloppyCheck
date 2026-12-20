CC      := m68k-amigaos-gcc
CFLAGS  := -O2 -noixemul -m68000 -Wall
TARGET  := FloppyCheck
SRC     := floppycheck.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -f $(TARGET) *.o
	