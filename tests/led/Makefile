CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS= -static

all: ledtest

ledtest: ledtest.o
	$(CC) $(LDFLAGS) -o ledtest ledtest.o

ledtest.o: ledtest.c
	$(CC) $(CDFLAGS) -o ledtest.o -c ledtest.c

clean:
	rm ledtest.o ledtest