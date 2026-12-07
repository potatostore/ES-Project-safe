/*
 * shift595_test.c - /dev/shift595 테스트 프로그램 (헤더 파일 없이 단독 빌드)
 *
 * 사용법
 *   ./shift595_test demo                  거리 0~8, 숫자 0~9, 자리 1~4, 전체 켜기/끄기를 차례로 보여 줌
 *   ./shift595_test set <거리> <숫자> <자리>  예) set 3 7 2  → 거리 LED 3개, 고른 숫자 7, 자리 2
 *   ./shift595_test raw <A1> <A2> <A3>     3바이트를 그대로 보냄 (16진수 가능, 예: raw 0x07 0x6d 0x5b)
 *   ./shift595_test all | clear           ioctl로 전체 켜기 / 끄기
 *   ./shift595_test get                   지금 표시 중인 3바이트 출력
 *
 * 숫자 → 세그먼트 변환은 이 프로그램이 한다. 드라이버는 받은 바이트를 그대로 내보낸다.
 *
 * ---------------------------------------------------------------------
 * 드라이버와의 약속 (shift595.c의 [3](c), [4]와 반드시 같아야 함)
 * ---------------------------------------------------------------------
 *
 *   write(fd, buf, 3)
 *     buf[0] → A1 : bit k = 거리 LED k+1
 *     buf[1] → A2 : 7세그 "고른 숫자"  bit0=a bit1=b bit2=c bit3=d bit4=e bit5=f bit6=g bit7=dp
 *     buf[2] → A3 : 7세그 "자리 번호"  A2와 같은 배치
 *
 *   ioctl 번호
 *     SHIFT595_SET_ALL  _IO (0xBC, 0)          = 0x0000BC00
 *     SHIFT595_CLEAR    _IO (0xBC, 1)          = 0x0000BC01
 *     SHIFT595_GET      _IOR(0xBC, 2, 3바이트) = 0x8003BC02
 *
 *   드라이버를 올리면 dmesg에 드라이버 쪽 번호가 찍히고, 이 프로그램은 usage에 자기 쪽 번호를
 *   찍는다. 둘이 다르면 ioctl이 -ENOTTY(Inappropriate ioctl for device)로 실패한다.
 *
 *   7세그 핀 배치 (공통 캐소드)
 *         a
 *       f   b
 *         g
 *       e   c
 *         d   dp
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define DEV "/dev/shift595"

/* ---- 드라이버와 같은 정의 ---- */
#define SHIFT595_NBYTES   3
#define SHIFT595_MAGIC    0xBC
#define SHIFT595_SET_ALL  _IO(SHIFT595_MAGIC, 0)                                 /* 0x0000BC00 */
#define SHIFT595_CLEAR    _IO(SHIFT595_MAGIC, 1)                                 /* 0x0000BC01 */
#define SHIFT595_GET      _IOR(SHIFT595_MAGIC, 2, unsigned char[SHIFT595_NBYTES]) /* 0x8003BC02 */

/* 숫자 → 세그먼트 비트. bit0=a bit1=b ... bit6=g bit7=dp, 1이면 켜짐 */
static const unsigned char SEG[10] = {
	0x3F, /* 0: a b c d e f   = 0011 1111 */
	0x06, /* 1: b c           = 0000 0110 */
	0x5B, /* 2: a b d e g     = 0101 1011 */
	0x4F, /* 3: a b c d g     = 0100 1111 */
	0x66, /* 4: b c f g       = 0110 0110 */
	0x6D, /* 5: a c d f g     = 0110 1101 */
	0x7D, /* 6: a c d e f g   = 0111 1101 */
	0x07, /* 7: a b c         = 0000 0111 */
	0x7F, /* 8: a~g 전부      = 0111 1111 */
	0x6F, /* 9: a b c d f g   = 0110 1111 */
};

/* 거리 d → 아래쪽 d비트를 1로 (2^d − 1). 예) d=3 → 0000 0111 → LED 1,2,3 켜짐 */
static unsigned char dist_bits(int d)
{
	if (d <= 0) return 0x00;
	if (d >= 8) return 0xFF;
	return (unsigned char)((1u << d) - 1);
}

static void print_bits(const char *name, unsigned char b)
{
	int i;

	printf("  %s = 0x%02X  Q7..Q0 = ", name, b);
	for (i = 7; i >= 0; i--)
		putchar(b & (1u << i) ? '1' : '0');
	putchar('\n');
}

static int send3(int fd, unsigned char a1, unsigned char a2, unsigned char a3)
{
	unsigned char buf[SHIFT595_NBYTES] = { a1, a2, a3 };

	print_bits("A1 거리 LED ", a1);
	print_bits("A2 고른 숫자", a2);
	print_bits("A3 자리 번호", a3);
	if (write(fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf)) {
		perror("write");
		return -1;
	}
	return 0;
}

static int in_range(const char *s, int lo, int hi, int *out)
{
	char *end;
	long v = strtol(s, &end, 10);

	if (*end || v < lo || v > hi)
		return 0;
	*out = (int)v;
	return 1;
}

static void demo(int fd)
{
	int i;

	printf("[1] 거리 LED 0 → 8개\n");
	for (i = 0; i <= 8; i++) {
		printf("거리 %d\n", i);
		send3(fd, dist_bits(i), 0, 0);
		usleep(400000);
	}
	printf("[2] 고른 숫자 0 → 9\n");
	for (i = 0; i <= 9; i++) {
		printf("숫자 %d\n", i);
		send3(fd, 0, SEG[i], 0);
		usleep(400000);
	}
	printf("[3] 자리 번호 1 → 4\n");
	for (i = 1; i <= 4; i++) {
		printf("자리 %d\n", i);
		send3(fd, 0, 0, SEG[i]);
		usleep(600000);
	}
	printf("[4] 세 칩 동시: 거리 3, 숫자 5, 자리 2\n");
	send3(fd, dist_bits(3), SEG[5], SEG[2]);
	sleep(2);
	printf("[5] ioctl 전체 켜기 → 끄기\n");
	if (ioctl(fd, SHIFT595_SET_ALL) < 0)
		perror("ioctl SET_ALL");
	sleep(1);
	if (ioctl(fd, SHIFT595_CLEAR) < 0)
		perror("ioctl CLEAR");
}

static void usage(const char *p)
{
	fprintf(stderr,
		"사용법:\n"
		"  %s demo\n"
		"  %s set <거리 0~8> <숫자 0~9> <자리 1~4>\n"
		"  %s raw <A1> <A2> <A3>\n"
		"  %s all | clear | get\n"
		"이 프로그램의 ioctl 번호: SET_ALL=0x%08x CLEAR=0x%08x GET=0x%08x\n"
		"(dmesg에 찍힌 드라이버 번호와 같아야 함)\n",
		p, p, p, p,
		(unsigned int)SHIFT595_SET_ALL, (unsigned int)SHIFT595_CLEAR,
		(unsigned int)SHIFT595_GET);
}

int main(int argc, char **argv)
{
	int fd, ret = 0;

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
	} else if (!strcmp(argv[1], "set") && argc == 5) {
		int d, g, p;

		if (!in_range(argv[2], 0, 8, &d) || !in_range(argv[3], 0, 9, &g) || !in_range(argv[4], 1, 4, &p)) {
			usage(argv[0]);
			ret = 1;
		} else {
			ret = send3(fd, dist_bits(d), SEG[g], SEG[p]) ? 1 : 0;
		}
	} else if (!strcmp(argv[1], "raw") && argc == 5) {
		ret = send3(fd, (unsigned char)strtoul(argv[2], NULL, 0),
			    (unsigned char)strtoul(argv[3], NULL, 0),
			    (unsigned char)strtoul(argv[4], NULL, 0)) ? 1 : 0;
	} else if (!strcmp(argv[1], "all")) {
		if (ioctl(fd, SHIFT595_SET_ALL) < 0) { perror("ioctl SET_ALL"); ret = 1; }
	} else if (!strcmp(argv[1], "clear")) {
		if (ioctl(fd, SHIFT595_CLEAR) < 0) { perror("ioctl CLEAR"); ret = 1; }
	} else if (!strcmp(argv[1], "get")) {
		unsigned char v[SHIFT595_NBYTES];

		if (ioctl(fd, SHIFT595_GET, v) < 0) {
			perror("ioctl GET");
			ret = 1;
		} else {
			print_bits("A1 거리 LED ", v[0]);
			print_bits("A2 고른 숫자", v[1]);
			print_bits("A3 자리 번호", v[2]);
		}
	} else {
		usage(argv[0]);
		ret = 1;
	}

	close(fd);
	return ret;
}
