CC := $(CROSS_COMPILE)gcc

CFLAGS = -O2 -Wall -Wextra
LDFLAGS = -static -pthread

all: safe_game

safe_game: safe_game.c
	$(CC) $(CFLAGS) -o safe_game safe_game.c $(LDFLAGS)

clean:
	rm -f safe_game
