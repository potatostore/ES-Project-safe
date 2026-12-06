CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: encodertest

encodertest: encodertest.c
	$(CC) $(CFLAGS) -o encodertest encodertest.c $(LDFLAGS)

clean:
	rm -f encodertest