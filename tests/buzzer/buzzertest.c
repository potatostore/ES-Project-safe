/*
 *   sudo ./buzzertest on            계속 울림 (write 1)
 *   sudo ./buzzertest off           끔       (write 0)
 *   sudo ./buzzertest beep 300      300ms 한 번 (ioctl BUZZER_BEEP)
 *   sudo ./buzzertest short         삑        (맞힘 아님, 짧은 알림)
 *   sudo ./buzzertest correct       삑삑      (맞힘)
 *   sudo ./buzzertest wrong         삐───     (틀림)
 *   sudo ./buzzertest open          따따따 딴~ (금고 열림)
 *   sudo ./buzzertest all           위 기능을 차례로 모두 시험
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BUZZER_MAGIC        0xBE
#define BUZZER_ON           _IO(BUZZER_MAGIC, 0)   /* 계속 울림 */
#define BUZZER_OFF          _IO(BUZZER_MAGIC, 1)   /* 끔 */
#define BUZZER_BEEP         _IO(BUZZER_MAGIC, 2)   /* arg ms 동안 한 번 울림 (1~2000) */
#define BUZZER_PLAY         _IO(BUZZER_MAGIC, 3)   /* arg = 아래 패턴 번호 */
#define BUZZER_BEEP_MAX_MS  2000
#define BUZZER_PAT_SHORT    0  
#define BUZZER_PAT_CORRECT  1   
#define BUZZER_PAT_WRONG    2   
#define BUZZER_PAT_OPEN     3   

#define DEV_PATH "/dev/buzzer"

static void print_usage(const char *prog)
{
	printf("Usage: %s on | off | beep <ms 1~%d> | short | correct | wrong | open | all\n",
	       prog, BUZZER_BEEP_MAX_MS);
}

static int buzzer_write(int fd, unsigned char val)
{
	if (write(fd, &val, 1) != 1) {
		perror("write");
		return -1;
	}
	return 0;
}

static int buzzer_cmd(int fd, unsigned long cmd, unsigned long arg, const char *name)
{
	if (ioctl(fd, cmd, arg) < 0) {
		fprintf(stderr, "ioctl %s: %s\n", name, strerror(errno));
		return -1;
	}
	return 0;
}

static int play(int fd, unsigned long pattern, const char *name)
{
	return buzzer_cmd(fd, BUZZER_PLAY, pattern, name);
}

static int run_all(int fd)
{
	int fail = 0;

	printf("[1/8] write 1 → 1초간 계속 울려야 함\n");
	fail |= buzzer_write(fd, 1);
	sleep(1);
	printf("[2/8] write 0 → 꺼져야 함\n");
	fail |= buzzer_write(fd, 0);
	sleep(1);

	printf("[3/8] ioctl ON → 0.5초 울림, ioctl OFF → 꺼짐\n");
	fail |= buzzer_cmd(fd, BUZZER_ON, 0, "ON");
	usleep(500000);
	fail |= buzzer_cmd(fd, BUZZER_OFF, 0, "OFF");
	sleep(1);

	printf("[4/8] BEEP 300ms → 짧게 한 번\n");
	fail |= buzzer_cmd(fd, BUZZER_BEEP, 300, "BEEP");
	sleep(1);

	printf("[5/8] 패턴 short   → 삑\n");
	fail |= play(fd, BUZZER_PAT_SHORT, "PLAY short");
	sleep(1);
	printf("[6/8] 패턴 correct → 삑삑\n");
	fail |= play(fd, BUZZER_PAT_CORRECT, "PLAY correct");
	sleep(1);
	printf("[7/8] 패턴 wrong   → 삐───\n");
	fail |= play(fd, BUZZER_PAT_WRONG, "PLAY wrong");
	sleep(1);
	printf("[8/8] 패턴 open    → 따따따 딴~\n");
	fail |= play(fd, BUZZER_PAT_OPEN, "PLAY open");

	printf("[확인] 잘못된 값 거절: ");
	if (ioctl(fd, BUZZER_BEEP, 0UL) < 0 && errno == EINVAL &&
	    ioctl(fd, BUZZER_PLAY, 99UL) < 0 && errno == EINVAL) {
		printf("OK\n");
	} else {
		printf("실패 (드라이버가 잘못된 값을 받아들임)\n");
		fail = -1;
	}

	printf(fail ? "\n일부 단계 실패\n" : "\n모든 단계 완료\n");
	return fail ? 1 : 0;
}

int main(int argc, char *argv[])
{
	int fd, ret = 0;

	if (argc < 2) {
		print_usage(argv[0]);
		return 1;
	}

	fd = open(DEV_PATH, O_WRONLY);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", DEV_PATH, strerror(errno));
		if (errno == ENOENT)
			fprintf(stderr, "  → sudo insmod buzzer.ko 를 먼저 했는지 확인\n");
		else if (errno == EACCES)
			fprintf(stderr, "  → sudo 로 실행\n");
		else if (errno == EBUSY)
			fprintf(stderr, "  → 다른 프로그램(게임)이 부저를 쓰는 중\n");
		return 1;
	}

	if (!strcmp(argv[1], "on")) {
		ret = buzzer_write(fd, 1);
		printf("울리는 중... Enter를 누르면 끔\n");
		getchar();
	} else if (!strcmp(argv[1], "off")) {
		ret = buzzer_write(fd, 0);
	} else if (!strcmp(argv[1], "beep")) {
		long ms = (argc >= 3) ? strtol(argv[2], NULL, 10) : 0;
		if (ms < 1 || ms > BUZZER_BEEP_MAX_MS) {
			print_usage(argv[0]);
			ret = -1;
		} else {
			ret = buzzer_cmd(fd, BUZZER_BEEP, (unsigned long)ms, "BEEP");
		}
	} else if (!strcmp(argv[1], "short")) {
		ret = play(fd, BUZZER_PAT_SHORT, "PLAY short");
	} else if (!strcmp(argv[1], "correct")) {
		ret = play(fd, BUZZER_PAT_CORRECT, "PLAY correct");
	} else if (!strcmp(argv[1], "wrong")) {
		ret = play(fd, BUZZER_PAT_WRONG, "PLAY wrong");
	} else if (!strcmp(argv[1], "open")) {
		ret = play(fd, BUZZER_PAT_OPEN, "PLAY open");
	} else if (!strcmp(argv[1], "all")) {
		ret = run_all(fd);
	} else {
		print_usage(argv[0]);
		ret = -1;
	}

	close(fd);
	return ret ? 1 : 0;
}
