CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: ledtest

ledtest: ledtest.o
	$(CC) $(LDFLAGS) -o ledtest ledtest.o

ledtest.o: ledtest.c
	$(CC) $(CFLAGS) -o ledtest.o -c ledtest.c

clean:
	rm -f ledtest.o ledtest
