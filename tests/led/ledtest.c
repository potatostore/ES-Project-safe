/*
 * led_test.c - /dev/safe_led 테스트 프로그램
 *
 * 사용법
 *   ./led_test demo                 초록 → 노랑 → 잠금 표시등(3초) → 바람개비(2초) → 전부 끄기
 *   ./led_test set <마스크>          4비트 전체를 한 번에 (예: set 0x05 → 초록 + 표시등)
 *   ./led_test on  <이름...>         그 출력만 켜기, 나머지 유지 (green yellow lamp fan)
 *   ./led_test off <이름...>         그 출력만 끄기, 나머지 유지
 *   ./led_test get                  지금 상태
 *
 * 헤더 파일 없이 단독 빌드된다.
 *
 * ---------------------------------------------------------------------
 * 드라이버와의 약속 (led.c의 [4], [5]와 반드시 같아야 함)
 * ---------------------------------------------------------------------
 *
 *   마스크 비트
 *     bit0 0x01 green  → GPIO8  초록 LED
 *     bit1 0x02 yellow → GPIO7  노랑 LED
 *     bit2 0x04 lamp   → GPIO2  NE555 RESET (1 = 표시등 깜빡임)
 *     bit3 0x08 fan    → GPIO21 L293D EN1,2 (1 = 바람개비 회전)
 *
 *   ioctl 번호
 *     LED_SET_BITS    _IOW(0xBD, 0, 1바이트) = 0x4001BD00   켜고 싶은 비트만 1로 보냄
 *     LED_CLEAR_BITS  _IOW(0xBD, 1, 1바이트) = 0x4001BD01   끄고 싶은 비트만 1로 보냄
 *     LED_GET         _IOR(0xBD, 2, 1바이트) = 0x8001BD02   현재 마스크 받기
 *
 *   드라이버를 올리면 dmesg에 드라이버 쪽 번호가 찍히고, 이 프로그램은 usage에 자기 쪽 번호를
 *   찍는다. 둘이 다르면 ioctl이 -ENOTTY(Inappropriate ioctl for device)로 실패한다.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define DEV "/dev/safe_led"

/* ---- 드라이버와 같은 정의 ---- */
#define LED_BIT_GREEN   0x01
#define LED_BIT_YELLOW  0x02
#define LED_BIT_LAMP    0x04
#define LED_BIT_FAN     0x08
#define LED_ALL_BITS    0x0F

#define LED_MAGIC       0xBD
#define LED_SET_BITS    _IOW(LED_MAGIC, 0, unsigned char)   /* 0x4001BD00 */
#define LED_CLEAR_BITS  _IOW(LED_MAGIC, 1, unsigned char)   /* 0x4001BD01 */
#define LED_GET         _IOR(LED_MAGIC, 2, unsigned char)   /* 0x8001BD02 */

static const struct { const char *name; unsigned char bit; const char *desc; } NAMES[] = {
	{ "green",  LED_BIT_GREEN,  "초록 LED (GPIO8)" },
	{ "yellow", LED_BIT_YELLOW, "노랑 LED (GPIO7)" },
	{ "lamp",   LED_BIT_LAMP,   "잠금 표시등 NE555 RESET (GPIO2)" },
	{ "fan",    LED_BIT_FAN,    "바람개비 L293D EN (GPIO21)" },
};
#define NNAMES (sizeof(NAMES) / sizeof(NAMES[0]))

static int bit_of(const char *name)
{
	unsigned i;

	for (i = 0; i < NNAMES; i++)
		if (!strcmp(name, NAMES[i].name))
			return NAMES[i].bit;
	return -1;
}

static void show(unsigned char m)
{
	unsigned i;

	printf("mask = 0x%02X\n", m);
	for (i = 0; i < NNAMES; i++)
		printf("  bit%u %-6s %-3s  %s\n", i, NAMES[i].name, (m & NAMES[i].bit) ? "ON" : "off", NAMES[i].desc);
}

static int set_mask(int fd, unsigned char m)
{
	if (write(fd, &m, 1) != 1) {
		perror("write");
		return -1;
	}
	return 0;
}

static int get_mask(int fd, unsigned char *m)
{
	if (ioctl(fd, LED_GET, m) < 0) {
		perror("ioctl LED_GET");
		return -1;
	}
	return 0;
}

static void step(int fd, unsigned char m, const char *msg, unsigned sec)
{
	printf("\n%s\n", msg);
	set_mask(fd, m);
	show(m);
	sleep(sec);
}

static void demo(int fd)
{
	step(fd, LED_BIT_GREEN,  "[1] 초록 LED만 켜기", 1);
	step(fd, LED_BIT_YELLOW, "[2] 노랑 LED만 켜기", 1);
	step(fd, LED_BIT_LAMP,   "[3] 잠금 표시등: NE555가 돌면서 약 2Hz로 깜빡여야 함", 3);
	step(fd, LED_BIT_FAN,    "[4] 바람개비 모터 회전", 2);
	step(fd, 0,              "[5] 전부 끄기", 0);
}

static void usage(const char *p)
{
	fprintf(stderr,
		"사용법:\n"
		"  %s demo\n"
		"  %s set <마스크 0x00~0x0F>\n"
		"  %s on  <green|yellow|lamp|fan> ...\n"
		"  %s off <green|yellow|lamp|fan> ...\n"
		"  %s get\n"
		"이 프로그램의 ioctl 번호: SET_BITS=0x%08x CLEAR_BITS=0x%08x GET=0x%08x\n"
		"(dmesg에 찍힌 드라이버 번호와 같아야 함)\n",
		p, p, p, p, p,
		(unsigned int)LED_SET_BITS, (unsigned int)LED_CLEAR_BITS, (unsigned int)LED_GET);
}

int main(int argc, char **argv)
{
	int fd, ret = 0;
	unsigned char m;

	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}
	fd = open(DEV, O_RDWR);
	if (fd < 0) {
		perror("open " DEV " (모듈을 올렸는지 확인)");
		return 1;
	}

	if (!strcmp(argv[1], "demo")) {
		demo(fd);
	} else if (!strcmp(argv[1], "set") && argc == 3) {
		char *end;
		unsigned long v = strtoul(argv[2], &end, 0);

		if (*end || v > LED_ALL_BITS) {
			usage(argv[0]);
			ret = 1;
		} else if (set_mask(fd, (unsigned char)v) == 0) {
			show((unsigned char)v);
		} else {
			ret = 1;
		}
	} else if ((!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) && argc >= 3) {
		unsigned long cmd = !strcmp(argv[1], "on") ? LED_SET_BITS : LED_CLEAR_BITS;
		unsigned char bits = 0;
		int i;

		for (i = 2; i < argc; i++) {
			int b = bit_of(argv[i]);

			if (b < 0) {
				fprintf(stderr, "모르는 이름: %s\n", argv[i]);
				usage(argv[0]);
				close(fd);
				return 1;
			}
			bits |= (unsigned char)b;
		}
		if (ioctl(fd, cmd, &bits) < 0) {
			perror("ioctl");
			ret = 1;
		} else if (get_mask(fd, &m) == 0) {
			show(m);
		}
	} else if (!strcmp(argv[1], "get")) {
		if (get_mask(fd, &m) == 0)
			show(m);
		else
			ret = 1;
	} else {
		usage(argv[0]);
		ret = 1;
	}

	close(fd);
	return ret;
}