CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: lcdtest

lcdtest: lcdtest.c
	$(CC) $(CFLAGS) -o lcdtest lcdtest.c $(LDFLAGS)

clean:
	rm -f lcdtest