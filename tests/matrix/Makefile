CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: matrixtest

matrixtest: matrixtest.o
	$(CC) $(LDFLAGS) -o matrixtest matrixtest.o

matrixtest.o: matrixtest.c
	$(CC) $(CFLAGS) -o matrixtest.o -c matrixtest.c

clean:
	rm -f matrixtest.o matrixtest
