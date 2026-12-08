#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define DEVICE_PATH "/dev/encoder"

/* encoder.ko의 read()가 돌려주는 이벤트 번호 */
#define ENC_CW 1      /* 시계 방향으로 한 칸 (+1) */
#define ENC_CCW 2     /* 반시계 방향으로 한 칸 (-1) */
#define ENC_PUSH 3    /* 축을 누름 */

int main(void) {
    int fd_enc;
    uint8_t ev;
    ssize_t ret;
    int g = 1;          /* 고른 숫자: 1~9를 돈다 */
    int cw_cnt = 0;     /* 시계 방향 이벤트 수 */
    int ccw_cnt = 0;    /* 반시계 방향 이벤트 수 */
    int push_cnt = 0;   /* 눌림 이벤트 수 */
    char *name;

    fd_enc = open(DEVICE_PATH, O_RDONLY);
    if (fd_enc < 0) {
        printf("dev open error: %s\n", DEVICE_PATH);
        return -1;
    }

    printf("encoder test (Ctrl+C to quit)\n");
    printf("turn the dial: g moves through 1~9, push the shaft: PUSH\n");
    printf("        g = %d\n", g);

    while (1) {
        /* 다이얼을 돌리거나 누를 때까지 여기서 기다린다 (블로킹 read) */
        ret = read(fd_enc, &ev, sizeof(ev));
        if (ret != sizeof(ev)) {
            printf("error: read from %s\n", DEVICE_PATH);
            break;
        }

        if (ev == ENC_CW) {
            cw_cnt++;
            name = "CW  +1";

            /* 9 다음은 1 */
            g++;
            if (g > 9)
                g = 1;
        } else if (ev == ENC_CCW) {
            ccw_cnt++;
            name = "CCW -1";

            /* 1 앞은 9 */
            g--;
            if (g < 1)
                g = 9;
        } else if (ev == ENC_PUSH) {
            push_cnt++;
            name = "PUSH";
        } else {
            name = "UNKNOWN";
        }

        /* 이벤트 이름, 지금 숫자, 이벤트별 누적 횟수 */
        printf("%-7s g = %d   (cw %d, ccw %d, push %d)\n",
               name, g, cw_cnt, ccw_cnt, push_cnt);
    }

    close(fd_enc);

    return 0;
}