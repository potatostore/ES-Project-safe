CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: matrixtest

matrixtest: matrixtest.c
	$(CC) $(CFLAGS) -o matrixtest matrixtest.c $(LDFLAGS)

clean:
	rm -f matrixtest