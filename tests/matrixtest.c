#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DEVICE_PATH "/dev/matrix"

/*
 * 그림은 글자 8줄로 적는다. 'X'가 켜지는 LED다.
 * 드라이버 규칙 때문에 한 줄에 X는 4개까지만 쓴다.
 */

/* 대기: 가운데를 보는 눈 */
static char *pic_idle[8] = {
    "..XXXX..",
    ".X....X.",
    "X..XX..X",
    "X..XX..X",
    "X......X",
    "X......X",
    ".X....X.",
    "..XXXX..",
};

/* 생각: 눈동자가 옆으로 간 눈 */
static char *pic_think[8] = {
    "..XXXX..",
    ".X....X.",
    "X...XX.X",
    "X...XX.X",
    "X......X",
    "X......X",
    ".X....X.",
    "..XXXX..",
};

/* 기쁨: 웃는 눈 */
static char *pic_happy[8] = {
    "........",
    "...XX...",
    "..X..X..",
    ".X....X.",
    "X......X",
    "........",
    "........",
    "........",
};

/* 위쪽 화살표 */
static char *pic_up[8] = {
    "...XX...",
    "..XXXX..",
    ".X.XX.X.",
    "X..XX..X",
    "...XX...",
    "...XX...",
    "...XX...",
    "...XX...",
};

/* 아래쪽 화살표 */
static char *pic_down[8] = {
    "...XX...",
    "...XX...",
    "...XX...",
    "...XX...",
    "X..XX..X",
    ".X.XX.X.",
    "..XXXX..",
    "...XX...",
};

/* 글자 L과 R: 두 눈이 서로 바뀌었거나 그림이 뒤집혔는지 볼 때 쓴다 */
static char *pic_l[8] = {
    "X.......",
    "X.......",
    "X.......",
    "X.......",
    "X.......",
    "X.......",
    "XXXX....",
    "........",
};

static char *pic_r[8] = {
    "XXX.....",
    "X..X....",
    "X..X....",
    "XXX.....",
    "X.X.....",
    "X..X....",
    "X...X...",
    "........",
};

static int fd_mat;

/* 16바이트 그림 한 장을 드라이버에 보낸다 */
static void send_frame(uint8_t *frame) {
    if (write(fd_mat, frame, 16) != 16) {
        printf("Failed to write the picture to %s\n", DEVICE_PATH);
    }
}

/* 그림 한 줄("..XXXX..")을 1바이트로 바꾼다. 맨 왼쪽 글자가 0x80 */
static uint8_t row_byte(char *line) {
    int c;
    uint8_t b = 0;

    for (c = 0; c < 8; c++) {
        if (line[c] == 'X')
            b |= 0x80 >> c;
    }

    return b;
}

/* 왼쪽 눈과 오른쪽 눈에 그림을 하나씩 보여 주고, 같은 그림을 터미널에도 찍는다 */
static void show(char **left, char **right) {
    int r;
    uint8_t frame[16];

    for (r = 0; r < 8; r++) {
        /* 앞 8바이트가 왼쪽 눈, 뒤 8바이트가 오른쪽 눈 */
        frame[r] = row_byte(left[r]);
        frame[8 + r] = row_byte(right[r]);

        printf("    %s    %s\n", left[r], right[r]);
    }

    send_frame(frame);
}

/* 설명을 찍고 Enter를 누를 때까지 기다린다 */
static void wait_enter(char *step) {
    int c;

    printf("%s\n", step);
    printf("  compare with the two matrices, then press Enter\n\n");

    while ((c = getchar()) != '\n' && c != EOF) {
    }
}

int main(void) {
    int i, r, c;
    uint8_t frame[16];

    fd_mat = open(DEVICE_PATH, O_WRONLY);
    if (fd_mat < 0) {
        printf("Failed to open the device, %s\n", DEVICE_PATH);
        return 1;
    }

    /*
     * 1. 전체 점등
     * 한 줄에 4개까지만 켤 수 있어서, 한 칸씩 건너뛴 두 그림(0xAA, 0x55)을
     * 빠르게 번갈아 보여 준다. 눈에는 전부 켜진 것으로 보인다.
     */
    for (i = 0; i < 200; i++) {
        if (i % 2 == 0)
            memset(frame, 0xAA, sizeof(frame));
        else
            memset(frame, 0x55, sizeof(frame));

        send_frame(frame);
        usleep(16000);
    }
    wait_enter("1. all on: every LED of both matrices looked lit for about 4 seconds (a little flicker is normal)");

    /* 2. 행 순회: 맨 윗줄부터 한 줄씩, 왼쪽 4칸만 켠다 */
    for (r = 0; r < 8; r++) {
        memset(frame, 0x00, sizeof(frame));
        frame[r] = 0xF0;        /* 왼쪽 눈의 r번째 줄 */
        frame[8 + r] = 0xF0;    /* 오른쪽 눈의 r번째 줄 */

        send_frame(frame);
        usleep(400000);
    }
    wait_enter("2. row walk: the left half of one row was lit, moving from the top row to the bottom row");

    /* 3. 열 순회: 맨 왼쪽 칸부터 한 칸씩, 세로줄 전체를 켠다 */
    for (c = 0; c < 8; c++) {
        memset(frame, 0x80 >> c, sizeof(frame));

        send_frame(frame);
        usleep(400000);
    }
    wait_enter("3. column walk: one full column was lit, moving from the left column to the right column");

    /* 4. 두 눈에 서로 다른 그림 */
    show(pic_l, pic_r);
    wait_enter("4. letter L on the left matrix, letter R on the right matrix");

    /* 5. 얼굴 세 가지 */
    show(pic_idle, pic_idle);
    wait_enter("5. face: idle");

    show(pic_think, pic_think);
    wait_enter("6. face: thinking");

    show(pic_happy, pic_happy);
    wait_enter("7. face: happy");

    /* 6. 화살표 두 가지 */
    show(pic_up, pic_up);
    wait_enter("8. arrow: up");

    show(pic_down, pic_down);
    wait_enter("9. arrow: down");

    /* 끝나면 전부 끈다 */
    memset(frame, 0x00, sizeof(frame));
    send_frame(frame);
    printf("done: both matrices are off\n");

    close(fd_mat);

    return 0;
}