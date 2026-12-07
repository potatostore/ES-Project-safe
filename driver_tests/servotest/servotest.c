/*
 * servotest.c - /dev/servo 테스트 프로그램
 *
 * 사용법 (라즈베리파이에서, sudo 필요)
 *   sudo ./servotest lock          잠김 각도로 (ioctl SERVO_LOCK)
 *   sudo ./servotest open          열림 각도로 (ioctl SERVO_OPEN)
 *   sudo ./servotest angle 45      45도로     (ioctl SERVO_SET_ANGLE)
 *   sudo ./servotest write 120     120도로    (write 1바이트)
 *   sudo ./servotest sweep         0 → 45 → 90 → 135 → 180 → 90
 *   sudo ./servotest all           위 기능 + 잘못된 값 거절까지 차례로 시험
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/*
 * ioctl 명령 정의
 *   servo.c(드라이버)와 똑같아야 합니다. 게임 프로그램에도 복사해 두세요.
 */
#define SERVO_MAGIC      0xBF                   /* 부저 0xBE 다음 번호 */
#define SERVO_LOCK       _IO(SERVO_MAGIC, 0)    /* 잠김 각도로 이동 */
#define SERVO_OPEN       _IO(SERVO_MAGIC, 1)    /* 열림 각도로 이동 */
#define SERVO_SET_ANGLE  _IO(SERVO_MAGIC, 2)    /* arg 각도(0~180)로 이동 */
#define SERVO_ANGLE_MAX  180

#define DEV_PATH "/dev/servo"

static void print_usage(const char *prog)
{
	printf("Usage: %s lock | open | angle <0~%d> | write <0~%d> | sweep | all\n",
	       prog, SERVO_ANGLE_MAX, SERVO_ANGLE_MAX);
}

/* "45" 같은 문자열을 0~180 각도로. 잘못되면 -1 */
static int parse_angle(const char *s)
{
	char *end;
	long v = strtol(s, &end, 10);

	if (*s == '\0' || *end != '\0' || v < 0 || v > SERVO_ANGLE_MAX)
		return -1;
	return (int)v;
}

static int servo_cmd(int fd, unsigned long cmd, unsigned long arg, const char *name)
{
	if (ioctl(fd, cmd, arg) < 0) {
		fprintf(stderr, "ioctl %s: %s\n", name, strerror(errno));
		return -1;
	}
	return 0;
}

static int servo_write_angle(int fd, int angle)
{
	uint8_t b = (uint8_t)angle;

	if (write(fd, &b, 1) != 1) {
		perror("write");
		return -1;
	}
	return 0;
}

static int sweep(int fd)
{
	static const int steps[] = { 0, 45, 90, 135, 180, 90 };
	int fail = 0;

	for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		printf("  → %d도\n", steps[i]);
		fail |= servo_cmd(fd, SERVO_SET_ANGLE, steps[i], "SET_ANGLE");
		usleep(300000);
	}
	return fail;
}

static int run_all(int fd)
{
	int fail = 0;

	printf("[1/5] LOCK  → 빗장이 잠김 위치로\n");
	fail |= servo_cmd(fd, SERVO_LOCK, 0, "LOCK");
	sleep(1);

	printf("[2/5] OPEN  → 빗장이 열림 위치로\n");
	fail |= servo_cmd(fd, SERVO_OPEN, 0, "OPEN");
	sleep(1);

	printf("[3/5] LOCK  → 다시 잠김 (같은 위치로 돌아와야 함)\n");
	fail |= servo_cmd(fd, SERVO_LOCK, 0, "LOCK");
	sleep(1);

	printf("[4/5] write 90 → 90도\n");
	fail |= servo_write_angle(fd, 90);
	sleep(1);

	printf("[5/5] sweep\n");
	fail |= sweep(fd);

	printf("[확인] 잘못된 값 거절: ");
	if (ioctl(fd, SERVO_SET_ANGLE, 200UL) < 0 && errno == EINVAL) {
		printf("OK\n");
	} else {
		printf("실패 (드라이버가 200도를 받아들임)\n");
		fail = -1;
	}

	printf("[확인] 이동이 끝나면 떨림 없이 멈춰 있어야 합니다. 손으로 혼을 살짝 돌려 보세요.\n");
	printf(fail ? "\n일부 단계 실패\n" : "\n모든 단계 완료\n");
	return fail ? 1 : 0;
}

int main(int argc, char *argv[])
{
	int fd, ret = 0, angle;

	if (argc < 2) {
		print_usage(argv[0]);
		return 1;
	}

	fd = open(DEV_PATH, O_WRONLY);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", DEV_PATH, strerror(errno));
		if (errno == ENOENT)
			fprintf(stderr, "  → sudo insmod servo.ko 를 먼저 했는지 확인\n");
		else if (errno == EACCES)
			fprintf(stderr, "  → sudo 로 실행\n");
		else if (errno == EBUSY)
			fprintf(stderr, "  → 다른 프로그램(게임)이 서보를 쓰는 중\n");
		return 1;
	}

	if (!strcmp(argv[1], "lock")) {
		ret = servo_cmd(fd, SERVO_LOCK, 0, "LOCK");
	} else if (!strcmp(argv[1], "open")) {
		ret = servo_cmd(fd, SERVO_OPEN, 0, "OPEN");
	} else if (!strcmp(argv[1], "angle") || !strcmp(argv[1], "write")) {
		angle = (argc >= 3) ? parse_angle(argv[2]) : -1;
		if (angle < 0) {
			print_usage(argv[0]);
			ret = -1;
		} else if (!strcmp(argv[1], "angle")) {
			ret = servo_cmd(fd, SERVO_SET_ANGLE, (unsigned long)angle, "SET_ANGLE");
		} else {
			ret = servo_write_angle(fd, angle);
		}
	} else if (!strcmp(argv[1], "sweep")) {
		ret = sweep(fd);
	} else if (!strcmp(argv[1], "all")) {
		ret = run_all(fd);
	} else {
		print_usage(argv[0]);
		ret = -1;
	}

	close(fd);
	return ret ? 1 : 0;
}