CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: buzzertest

buzzertest: buzzertest.o
	$(CC) $(LDFLAGS) -o buzzertest buzzertest.o

buzzertest.o: buzzertest.c
	$(CC) $(CFLAGS) -o buzzertest.o -c buzzertest.c

clean:
	rm -f buzzertest.o buzzertest
