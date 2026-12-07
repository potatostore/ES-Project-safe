CC := $(CROSS_COMPILE)gcc

CFLAGS = 
LDFLAGS = -static

all: servotest

servotest: servotest.o
	$(CC) $(LDFLAGS) -o servotest servotest.o

servotest.o: servotest.c
	$(CC) $(CFLAGS) -o servotest.o -c servotest.c

clean:
	rm servotest.o servotest