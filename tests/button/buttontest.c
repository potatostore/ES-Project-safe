#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define DEVICE_PATH "/dev/button"

/* button.ko의 read()가 돌려주는 버튼 번호 */
#define BTN_START 1   /* 시작·재잠금 버튼 (GPIO19) */
#define BTN_ADULT 2   /* 어른용 버튼 (GPIO20) */

/* 지금 시각을 ms 단위로 돌려준다 (눌림 사이의 간격을 재는 데 쓴다) */
static long now_ms(void) {
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(void) {
    int fd_btn;
    uint8_t bval;
    ssize_t ret;
    int total = 0;       /* 전체 눌림 수 */
    int start_cnt = 0;   /* 시작 버튼 눌림 수 */
    int adult_cnt = 0;   /* 어른용 버튼 눌림 수 */
    long now, previous;
    char *name;

    fd_btn = open(DEVICE_PATH, O_RDONLY);
    if (fd_btn < 0) {
        printf("dev open error: %s\n", DEVICE_PATH);
        return -1;
    }

    printf("button test (Ctrl+C to quit)\n");
    printf("press the buttons and compare the counts below\n");

    previous = now_ms();

    while (1) {
        /* 버튼이 눌릴 때까지 여기서 기다린다 (블로킹 read) */
        ret = read(fd_btn, &bval, sizeof(bval));
        if (ret != sizeof(bval)) {
            printf("error: read from %s\n", DEVICE_PATH);
            break;
        }

        now = now_ms();
        total++;

        if (bval == BTN_START) {
            start_cnt++;
            name = "START";
        } else if (bval == BTN_ADULT) {
            adult_cnt++;
            name = "ADULT";
        } else {
            name = "UNKNOWN";
        }

        /* [전체 번호] 버튼 이름 (버튼별 누적 횟수) 직전 눌림으로부터 지난 시간 */
        printf("[%3d] %-7s (start %d, adult %d)  +%ld ms\n",
               total, name, start_cnt, adult_cnt, now - previous);

        previous = now;
    }

    close(fd_btn);

    return 0;
}