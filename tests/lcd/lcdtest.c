#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/ioctl.h>

#define LCD_MAGIC 0xBD
#define LCD_CLEAR _IO(LCD_MAGIC, 0)

/* fd_lcd[0] = /dev/lcd0, fd_lcd[1] = /dev/lcd1 */
static int fd_lcd[2];

/*
 * 두 화면에 지금 보여야 할 글자. 실제 LCD와 눈으로 비교하려고 기억해 둔다.
 * expect[LCD 번호][줄 번호] = 16글자 + 끝 표시
 */
static char expect[2][2][17];

/* LCD 하나에 두 줄을 쓴다. which: 0 = /dev/lcd0, 1 = /dev/lcd1 */
static void lcd_show(int which, char *line1, char *line2) {
    char sbuf[32];

    /* 각 줄을 16칸에 맞춘다: 짧으면 빈칸으로 채우고 길면 자른다 */
    snprintf(expect[which][0], 17, "%-16.16s", line1);
    snprintf(expect[which][1], 17, "%-16.16s", line2);

    /* upper, lower 16 chars */
    memcpy(sbuf, expect[which][0], 16);
    memcpy(sbuf + 16, expect[which][1], 16);

    if (write(fd_lcd[which], sbuf, sizeof(sbuf)) < 0) {
        printf("Failed to write the text to /dev/lcd%d\n", which);
    }
}

/* LCD 하나를 지운다 */
static void lcd_clear(int which) {
    if (ioctl(fd_lcd[which], LCD_CLEAR, NULL) != 0) {
        printf("Failed to clear /dev/lcd%d\n", which);
    }

    snprintf(expect[which][0], 17, "%-16s", "");
    snprintf(expect[which][1], 17, "%-16s", "");
}

/* 두 화면에 보여야 할 내용을 터미널에 찍고, Enter를 누를 때까지 기다린다 */
static void check(char *step) {
    int c;

    printf("\n%s\n", step);
    printf("  LCD0: [%s]   LCD1: [%s]\n", expect[0][0], expect[1][0]);
    printf("        [%s]         [%s]\n", expect[0][1], expect[1][1]);
    printf("  compare with the two screens, then press Enter\n");

    while ((c = getchar()) != '\n' && c != EOF) {
    }
}

int main(void) {
    int i;
    char line2[17];

    fd_lcd[0] = open("/dev/lcd0", O_WRONLY);
    fd_lcd[1] = open("/dev/lcd1", O_WRONLY);
    if (fd_lcd[0] < 0 || fd_lcd[1] < 0) {
        printf("Failed to open the device, /dev/lcd0 or /dev/lcd1\n");
        return 1;
    }

    /* 1. 두 LCD에 서로 다른 문자열 쓰기 */
    lcd_show(0, "CODE _ _ _ _", "TRY 0");
    lcd_show(1, "KEY 3719", "LOCKED");
    check("1. different text on each LCD");

    /* 2. LCD0만 바꾼다: LCD1은 그대로여야 한다 */
    lcd_show(0, "CODE 3 _ _ _", "TRY 1");
    check("2. only LCD0 changed");

    /* 3. LCD1만 바꾼다: LCD0은 그대로여야 한다 */
    lcd_show(1, "KEY 3719", "TRY 1 POS 2/4");
    check("3. only LCD1 changed");

    /* 4. 두 LCD에 빠르게 번갈아 20번 쓴다 */
    for (i = 1; i <= 20; i++) {
        snprintf(line2, sizeof(line2), "TRY %d", i);
        lcd_show(0, "CODE 3 7 _ _", line2);

        snprintf(line2, sizeof(line2), "COUNT %d", i);
        lcd_show(1, "KEY 3719", line2);
    }
    check("4. after 20 fast writes to both");

    /* 5. LCD0만 지운다: LCD1은 그대로여야 한다 */
    lcd_clear(0);
    check("5. only LCD0 cleared");

    /* 6. LCD1도 지운다 */
    lcd_clear(1);
    check("6. both cleared");

    /* 7. 지운 뒤에 다시 쓴다 */
    lcd_show(0, "CODE 3 7 1 9", "OPEN!");
    lcd_show(1, "OPENED", "TRY 20");
    check("7. write again after clear");

    close(fd_lcd[0]);
    close(fd_lcd[1]);

    return 0;
}