CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: lcdtest

lcdtest: lcdtest.o
	$(CC) $(LDFLAGS) -o lcdtest lcdtest.o

lcdtest.o: lcdtest.c
	$(CC) $(CFLAGS) -o lcdtest.o -c lcdtest.c

clean:
	rm -f lcdtest.o lcdtest
