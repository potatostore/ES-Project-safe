CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: encodertest

encodertest: encodertest.o
	$(CC) $(LDFLAGS) -o encodertest encodertest.o

encodertest.o: encodertest.c
	$(CC) $(CFLAGS) -o encodertest.o -c encodertest.c

clean:
	rm -f encodertest.o encodertest
