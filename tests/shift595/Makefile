CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: shift595test

shift595test: shift595test.o
	$(CC) $(LDFLAGS) -o shift595test shift595test.o

shift595test.o: shift595test.c
	$(CC) $(CFLAGS) -o shift595test.o -c shift595test.c

clean:
	rm -f shift595test.o shift595test
