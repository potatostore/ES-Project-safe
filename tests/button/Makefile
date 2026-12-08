CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: buttontest

buttontest: buttontest.o
	$(CC) $(LDFLAGS) -o buttontest buttontest.o

buttontest.o: buttontest.c
	$(CC) $(CFLAGS) -o buttontest.o -c buttontest.c

clean:
	rm -f buttontest.o buttontest
