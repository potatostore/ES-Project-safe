/*
 * safe_game.c — 수학 퍼즐 간식 금고 게임 로직 (#71)
 *
 * 하는 일
 *   - 커널 드라이버(/dev/...)로 입력을 받고 출력을 낸다.
 *   - 문제 4개를 풀면 비밀번호 4자리가 완성되고 금고가 열린다.
 *   - 판마다 기록을 JSON Lines로 남긴다 (app/llm/LOG_FORMAT.md 형식).
 *
 * 실행
 *   sudo ./safe_game            실제 장치로 실행
 *   ./safe_game --sim           하드웨어 없이 콘솔로 실행 (키보드 입력)
 *   ./safe_game --help          옵션 보기
 *
 * 콘솔 키 (두 모드 모두, 터미널에서 실행할 때)
 *   d 또는 →   다이얼 시계 방향 (+1)
 *   a 또는 ←   다이얼 반시계 방향 (-1)
 *   p 또는 스페이스   다이얼 누르기 (제출)
 *   s          시작 버튼
 *   m          어른 버튼 (1번: 난이도 바꾸기, 2초 안에 3번: 비상 열림)
 *   q          종료
 *   .          0.5초 쉬기 (스크립트로 돌릴 때)
 *
 * 구조
 *   입력 스레드(button, encoder, 키보드) ──▶ 이벤트 큐 ──▶ 메인 상태 머신 ──▶ 출력
 *   부저는 소리가 끝날 때까지 ioctl이 돌아오지 않으므로 소리 스레드에서 따로 울린다.
 *
 * 드라이버와 같은 ioctl 번호를 헤더 없이 여기서 다시 정의한다 (팀 규칙).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ───────────────────────── 1. 드라이버 약속 ───────────────────────── */

#define DEV_SHIFT595 "/dev/shift595"
#define DEV_LED      "/dev/safe_led"
#define DEV_LCD_KID  "/dev/lcd0"      /* 앞쪽, 아이용 */
#define DEV_LCD_ADT  "/dev/lcd1"      /* 뒤쪽, 어른용 */
#define DEV_MATRIX   "/dev/matrix"
#define DEV_BUZZER   "/dev/buzzer"
#define DEV_SERVO    "/dev/servo"
#define DEV_BUTTON   "/dev/button"
#define DEV_ENCODER  "/dev/encoder"

/* shift595.ko: write 3바이트 = [0] A1 거리 LED, [1] A2 고른 숫자, [2] A3 문제 번호 */
#define SHIFT595_CLEAR  _IO(0xBC, 1)                    /* 0x0000BC01 */

/* led.ko: arg = 유저 쪽 1바이트 주소 */
#define LED_SET_BITS    _IOW(0xBD, 0, unsigned char)    /* 0x4001BD00 */
#define LED_CLEAR_BITS  _IOW(0xBD, 1, unsigned char)    /* 0x4001BD01 */
#define LED_GREEN  0x01   /* GPIO8  정답 */
#define LED_YELLOW 0x02   /* GPIO7  방향 힌트 */
#define LED_LAMP   0x04   /* GPIO2  NE555 RESET: 1 = 잠금 표시등 깜빡임 */
#define LED_FAN    0x08   /* GPIO21 L293D EN1,2: 바람개비 */
#define LED_ALL    0x0F

/* lcd.ko: write 32바이트 = 윗줄 16 + 아랫줄 16 */
#define LCD_CLEAR       _IO(0xBD, 0)                    /* 0x0000BD00 */

/* buzzer.ko */
#define BUZZER_OFF      _IO(0xBE, 1)
#define BUZZER_PLAY     _IO(0xBE, 3)                    /* arg = 패턴 번호 */
#define SND_TICK    0     /* BUZZER_PAT_SHORT   100ms */
#define SND_CORRECT 1     /* BUZZER_PAT_CORRECT 띠-동 */
#define SND_WRONG   2     /* BUZZER_PAT_WRONG   삑- */
#define SND_OPEN    3     /* BUZZER_PAT_OPEN    멜로디 */

/* servo.ko (잠금 장치) */
#define SERVO_LOCK      _IO(0xBF, 0)
#define SERVO_OPEN      _IO(0xBF, 1)

/* button.ko read() 1바이트 */
#define BTN_START 1
#define BTN_ADULT 2

/* encoder.ko read() 1바이트 */
#define ENC_CW   1
#define ENC_CCW  2
#define ENC_PUSH 3

/* ───────────────────────── 2. 게임 규칙 숫자 ───────────────────────── */

#define NUM_Q               4       /* 문제 수 = 비밀번호 자리 수 */
#define REVEAL_MS           1500    /* 정답 축하 시간 */
#define SERVO_SETTLE_MS     500     /* 잠금이 풀리고 바람개비를 켜기까지 */
#define FAN_MS              3000    /* 바람개비 도는 시간 */
#define IDLE_TIMEOUT_S      90      /* 문제 중 입력이 없으면 대기로 (--timeout으로 바꿀 수 있음) */
#define HINT_FROM_WRONG     3       /* 이 횟수부터 노랑 LED + 화살표 */
#define EMERGENCY_PRESSES   3       /* 어른 버튼을 이 횟수만큼 */
#define EMERGENCY_WINDOW_MS 2000    /* 이 시간 안에 누르면 비상 열림 */

enum { EASY, NORMAL, HARD, NUM_DIFF };
static const char *diff_name[NUM_DIFF] = { "EASY", "NORMAL", "HARD" };

/* 7세그 (공통 음극): 0~9 */
static const uint8_t SEG[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

/* ───────────────────────── 3. 옵션과 공통 도구 ───────────────────────── */

static struct {
    int sim;              /* 1 = 장치 없이 콘솔 */
    int verbose;          /* 1 = 실제 모드에서도 콘솔 화면 출력 */
    int quiet_tick;       /* 1 = 다이얼 틱 소리 끔 */
    int start_diff;
    int timeout_s;
    unsigned seed;
    char log_dir[256];
} opt;

static volatile sig_atomic_t g_stop;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR && !g_stop) {
    }
}

static int rnd(int lo, int hi)   /* lo ~ hi (양 끝 포함) */
{
    return lo + rand() % (hi - lo + 1);
}

static int show_console(void)
{
    return opt.sim || opt.verbose;
}

/* ───────────────────────── 4. 이벤트 큐 ───────────────────────── */

enum { EV_NONE, EV_CW, EV_CCW, EV_PUSH, EV_START, EV_ADULT, EV_QUIT };
static const char *ev_name[] = { "-", "dial +1", "dial -1", "dial push", "START", "ADULT", "quit" };

#define QSIZE 64
static struct {
    int buf[QSIZE];
    int head, tail;
    pthread_mutex_t m;
    pthread_cond_t c;
} q = { .m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER };

static void ev_post(int e)
{
    pthread_mutex_lock(&q.m);
    if ((q.head + 1) % QSIZE != q.tail) {   /* 가득 차면 버린다 */
        q.buf[q.head] = e;
        q.head = (q.head + 1) % QSIZE;
        pthread_cond_signal(&q.c);
    }
    pthread_mutex_unlock(&q.m);
}

/* 이벤트 하나를 꺼낸다. timeout_ms 동안 없으면 EV_NONE */
static int ev_wait(int timeout_ms)
{
    struct timespec ts;
    int e = EV_NONE;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)timeout_ms * 1000000L;
    ts.tv_sec += ts.tv_nsec / 1000000000L;
    ts.tv_nsec %= 1000000000L;

    pthread_mutex_lock(&q.m);
    while (q.head == q.tail) {
        if (pthread_cond_timedwait(&q.c, &q.m, &ts) == ETIMEDOUT)
            break;
    }
    if (q.head != q.tail) {
        e = q.buf[q.tail];
        q.tail = (q.tail + 1) % QSIZE;
    }
    pthread_mutex_unlock(&q.m);
    return e;
}

/* 연출 중에 쌓인 다이얼·버튼 입력을 버린다 (종료 요청은 남긴다) */
static void ev_flush(void)
{
    int quit = 0;

    pthread_mutex_lock(&q.m);
    while (q.head != q.tail) {
        if (q.buf[q.tail] == EV_QUIT)
            quit = 1;
        q.tail = (q.tail + 1) % QSIZE;
    }
    pthread_mutex_unlock(&q.m);
    if (quit)
        ev_post(EV_QUIT);
}

/* ───────────────────────── 5. 입력 스레드 ───────────────────────── */

/* button.ko, encoder.ko: read()가 이벤트가 생길 때까지 잠들어 있다가 1바이트를 준다 */
struct reader {
    const char *path;
    int fd;
    int map[4];           /* 드라이버 값 1~3 → EV_* */
};

static void *reader_thread(void *arg)
{
    struct reader *r = arg;
    uint8_t b;

    while (!g_stop && read(r->fd, &b, 1) == 1) {
        if (b >= 1 && b <= 3 && r->map[b] != EV_NONE)
            ev_post(r->map[b]);
    }
    return NULL;
}

/* 키보드: 장치가 없을 때 대신 쓰거나, 스크립트로 시험할 때 쓴다 */
static struct termios tty_saved;
static int tty_raw;

static void tty_restore(void)
{
    if (tty_raw)
        tcsetattr(STDIN_FILENO, TCSANOW, &tty_saved);
    tty_raw = 0;
}

static void *keyboard_thread(void *arg)
{
    int c, esc = 0;
    (void)arg;

    while (!g_stop && (c = getchar()) != EOF) {
        /* 화살표 키: ESC [ C (→), ESC [ D (←) */
        if (c == 27) { esc = 1; continue; }
        if (esc == 1) { esc = (c == '[') ? 2 : 0; continue; }
        if (esc == 2) {
            esc = 0;
            if (c == 'C') ev_post(EV_CW);
            if (c == 'D') ev_post(EV_CCW);
            continue;
        }
        switch (c) {
        case 'd': case '+': ev_post(EV_CW); break;
        case 'a': case '-': ev_post(EV_CCW); break;
        case 'p': case ' ': ev_post(EV_PUSH); break;
        case 's': ev_post(EV_START); break;
        case 'm': ev_post(EV_ADULT); break;
        case 'q': ev_post(EV_QUIT); return NULL;
        case '.': sleep_ms(500); break;
        default: break;
        }
    }
    /* 스크립트가 끝났으면 시뮬레이션도 끝낸다 */
    if (opt.sim)
        ev_post(EV_QUIT);
    return NULL;
}

/* ───────────────────────── 6. 출력 (장치 + 콘솔) ───────────────────────── */

static int fd_seg = -1, fd_led = -1, fd_lcd[2] = { -1, -1 }, fd_mat = -1, fd_buz = -1, fd_servo = -1;

enum { FACE_OFF, FACE_IDLE, FACE_THINK, FACE_HAPPY, FACE_UP, FACE_DOWN, FACE_HEART, NUM_FACE };
static const char *face_name[NUM_FACE] = { "off", "idle", "think", "happy", "arrow UP", "arrow DOWN", "heart" };

/* 매트릭스 그림: 'X'가 켜지는 LED. 드라이버 규칙상 한 줄에 X는 4개까지 */
static const char *face_pic[NUM_FACE][8] = {
    [FACE_OFF] = { "........", "........", "........", "........",
                   "........", "........", "........", "........" },
    [FACE_IDLE] = { "..XXXX..", ".X....X.", "X..XX..X", "X..XX..X",
                    "X......X", "X......X", ".X....X.", "..XXXX.." },
    [FACE_THINK] = { "..XXXX..", ".X....X.", "X...XX.X", "X...XX.X",
                     "X......X", "X......X", ".X....X.", "..XXXX.." },
    [FACE_HAPPY] = { "........", "...XX...", "..X..X..", ".X....X.",
                     "X......X", "........", "........", "........" },
    [FACE_UP] = { "...XX...", "..XXXX..", ".X.XX.X.", "X..XX..X",
                  "...XX...", "...XX...", "...XX...", "...XX..." },
    [FACE_DOWN] = { "...XX...", "...XX...", "...XX...", "...XX...",
                    "X..XX..X", ".X.XX.X.", "..XXXX..", "...XX..." },
    [FACE_HEART] = { "........", ".XX..XX.", "X..XX..X", "X......X",
                     ".X....X.", "..X..X..", "...XX...", "........" },
};

/* 지금 보여 줘야 할 출력 전체. 메인은 이 값만 바꾸고, out_flush()가 바뀐 장치에만 쓴다 */
struct panel {
    char lcd[2][33];      /* [0] 아이용, [1] 어른용. 각 32글자 */
    uint8_t seg[3];       /* [0] A1 거리, [1] A2 고른 숫자, [2] A3 문제 번호 */
    uint8_t led;          /* led.ko 비트 */
    int face;
};
static struct panel cur, shown;
static int shown_valid;

static void lcd_set(int n, const char *line1, const char *line2)
{
    char *p = cur.lcd[n];
    size_t l1 = strlen(line1), l2 = strlen(line2);

    memset(p, ' ', 32);
    memcpy(p, line1, l1 > 16 ? 16 : l1);
    memcpy(p + 16, line2, l2 > 16 ? 16 : l2);
    p[32] = '\0';
}

static char seg_char(uint8_t v)
{
    int i;
    if (v == 0)
        return ' ';
    for (i = 0; i < 10; i++)
        if (SEG[i] == v)
            return '0' + i;
    return '?';
}

/* LCD 한 줄(16칸)을 콘솔용으로: 0xFF(꽉 찬 칸)는 # 로 보여 준다 */
static void console_line(char *dst, const char *src)
{
    int i;
    for (i = 0; i < 16; i++)
        dst[i] = ((unsigned char)src[i] == 0xFF) ? '#' : src[i];
    dst[16] = '\0';
}

static void print_panel(void)
{
    char a[17], b[17], c[17], d[17], dist[9];
    int i, n = 0;

    console_line(a, cur.lcd[0]);
    console_line(b, cur.lcd[1]);
    console_line(c, cur.lcd[0] + 16);
    console_line(d, cur.lcd[1] + 16);
    for (i = 0; i < 8; i++) {
        dist[i] = (cur.seg[0] >> i) & 1 ? '#' : '.';
        n += (cur.seg[0] >> i) & 1;
    }
    dist[8] = '\0';

    printf("  +------------------+------------------+\n");
    printf("  | %s | %s |   LCD1 kid / LCD2 adult\n", a, b);
    printf("  | %s | %s |\n", c, d);
    printf("  +------------------+------------------+\n");
    printf("  7SEG Q:%c G:%c  DIST[%s]%d  GREEN:%s YELLOW:%s LAMP:%s FAN:%s  EYES:%s\n",
           seg_char(cur.seg[2]), seg_char(cur.seg[1]), dist, n,
           cur.led & LED_GREEN ? "ON" : "-", cur.led & LED_YELLOW ? "ON" : "-",
           cur.led & LED_LAMP ? "blink" : "off", cur.led & LED_FAN ? "ON" : "-",
           face_name[cur.face]);
    fflush(stdout);
}

static void matrix_write_face(int face)
{
    uint8_t frame[16];
    int r, c;

    for (r = 0; r < 8; r++) {
        uint8_t b = 0;
        for (c = 0; c < 8; c++)
            if (face_pic[face][r][c] == 'X')
                b |= 0x80 >> c;
        frame[r] = b;        /* 왼쪽 눈 */
        frame[8 + r] = b;    /* 오른쪽 눈 (같은 그림) */
    }
    if (write(fd_mat, frame, 16) != 16)
        fprintf(stderr, "matrix write failed: %s\n", strerror(errno));
}

static void led_apply(uint8_t want)
{
    uint8_t on = want & LED_ALL, off = (uint8_t)(~want) & LED_ALL;
    if (ioctl(fd_led, LED_SET_BITS, &on) < 0 || ioctl(fd_led, LED_CLEAR_BITS, &off) < 0)
        fprintf(stderr, "led ioctl failed: %s\n", strerror(errno));
}

/* 바뀐 것만 장치에 쓴다 */
static void out_flush(void)
{
    int i, changed = 0;

    for (i = 0; i < 2; i++) {
        if (!shown_valid || memcmp(cur.lcd[i], shown.lcd[i], 32)) {
            if (fd_lcd[i] >= 0 && write(fd_lcd[i], cur.lcd[i], 32) != 32)
                fprintf(stderr, "lcd%d write failed: %s\n", i, strerror(errno));
            changed = 1;
        }
    }
    if (!shown_valid || memcmp(cur.seg, shown.seg, 3)) {
        if (fd_seg >= 0 && write(fd_seg, cur.seg, 3) != 3)
            fprintf(stderr, "shift595 write failed: %s\n", strerror(errno));
        changed = 1;
    }
    if (!shown_valid || cur.led != shown.led) {
        if (fd_led >= 0)
            led_apply(cur.led);
        changed = 1;
    }
    if (!shown_valid || cur.face != shown.face) {
        if (fd_mat >= 0)
            matrix_write_face(cur.face);
        changed = 1;
    }
    /* 콘솔: 다이얼 숫자만 바뀌었으면 한 줄, 나머지가 바뀌었으면 화면 전체 */
    if (changed && show_console()) {
        if (shown_valid && !memcmp(cur.lcd, shown.lcd, sizeof(cur.lcd)) && cur.led == shown.led &&
            cur.face == shown.face && cur.seg[0] == shown.seg[0] && cur.seg[2] == shown.seg[2])
            printf("  7SEG G:%c\n", seg_char(cur.seg[1]));
        else
            print_panel();
    }
    shown = cur;
    shown_valid = 1;
}

/* ── 부저: BUZZER_PLAY는 소리가 끝나야 돌아오므로 별도 스레드에서 ── */
static struct {
    int pending;          /* -1 = 없음 */
    int busy;
    pthread_mutex_t m;
    pthread_cond_t c;
} snd = { -1, 0, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

static void *sound_thread(void *arg)
{
    int p;
    (void)arg;

    for (;;) {
        pthread_mutex_lock(&snd.m);
        while (snd.pending < 0)
            pthread_cond_wait(&snd.c, &snd.m);
        p = snd.pending;
        snd.pending = -1;
        snd.busy = 1;
        pthread_mutex_unlock(&snd.m);

        if (ioctl(fd_buz, BUZZER_PLAY, (unsigned long)p) < 0)
            fprintf(stderr, "buzzer ioctl failed: %s\n", strerror(errno));

        pthread_mutex_lock(&snd.m);
        snd.busy = 0;
        pthread_mutex_unlock(&snd.m);
    }
    return NULL;
}

static void sound(int pat)
{
    static const char *name[] = { "tick", "ding-dong (correct)", "beep (wrong)", "melody (open)" };

    if (pat == SND_TICK && opt.quiet_tick)
        return;
    if (show_console() && pat != SND_TICK)
        printf("  [BUZZER] %s\n", name[pat]);
    if (fd_buz < 0)
        return;

    pthread_mutex_lock(&snd.m);
    /* 틱은 다른 소리가 울리는 중이면 건너뛴다. 나머지는 마지막 요청으로 덮어쓴다 */
    if (!(pat == SND_TICK && (snd.busy || snd.pending >= 0))) {
        snd.pending = pat;
        pthread_cond_signal(&snd.c);
    }
    pthread_mutex_unlock(&snd.m);
}

static void lock_move(int open)
{
    if (show_console())
        printf("  [LOCK] %s\n", open ? "OPEN (latch released)" : "LOCK (latch closed)");
    if (fd_servo >= 0 && ioctl(fd_servo, open ? SERVO_OPEN : SERVO_LOCK) < 0)
        fprintf(stderr, "servo ioctl failed: %s\n", strerror(errno));
}

/* ───────────────────────── 7. 기록 (JSON Lines) ───────────────────────── */

static char state_path[300];

static void mkdir_p(const char *path)
{
    char tmp[256];
    char *p;

    snprintf(tmp, sizeof(tmp), "%s", path);
    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

/* 판 번호를 껐다 켜도 이어지게: <log_dir>/.session 에 마지막 번호를 둔다.
 * 파일이 없으면 기존 로그에서 가장 큰 session 값을 찾는다. */
static int session_load(void)
{
    FILE *f = fopen(state_path, "r");
    DIR *d;
    struct dirent *de;
    char path[600], line[512];
    int n = 0, v;

    if (f) {
        if (fscanf(f, "%d", &n) != 1)
            n = 0;
        fclose(f);
        return n;
    }
    d = opendir(opt.log_dir);
    if (!d)
        return 0;
    while ((de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        if (len < 6 || strcmp(de->d_name + len - 6, ".jsonl"))
            continue;
        snprintf(path, sizeof(path), "%s/%s", opt.log_dir, de->d_name);
        f = fopen(path, "r");
        if (!f)
            continue;
        while (fgets(line, sizeof(line), f)) {
            char *s = strstr(line, "\"session\":");
            if (s && sscanf(s + 10, "%d", &v) == 1 && v > n)
                n = v;
        }
        fclose(f);
    }
    closedir(d);
    return n;
}

static void session_save(int n)
{
    char tmp[310];
    FILE *f;

    snprintf(tmp, sizeof(tmp), "%s.tmp", state_path);
    f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f, "%d\n", n);
    fclose(f);
    rename(tmp, state_path);
}

/* {"v":1,"type":"<type>","ts":"...","session":N <extra>} 한 줄을 오늘 날짜 파일 끝에 붙인다 */
static void log_write(const char *type, int session, const char *fmt, ...)
{
    static int warned;
    char path[300], ts[40], extra[400];
    time_t t = time(NULL);
    struct tm tm;
    long off;
    FILE *f;
    va_list ap;

    localtime_r(&t, &tm);
    off = tm.tm_gmtoff / 60;     /* 분 단위. 한국은 +540 */
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
    snprintf(ts + strlen(ts), sizeof(ts) - strlen(ts), "%c%02ld:%02ld",
             off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60);

    va_start(ap, fmt);
    vsnprintf(extra, sizeof(extra), fmt, ap);
    va_end(ap);

    snprintf(path, sizeof(path), "%s/%.10s.jsonl", opt.log_dir, ts);
    f = fopen(path, "a");
    if (!f) {
        if (!warned++)
            fprintf(stderr, "cannot write log %s: %s (game continues)\n", path, strerror(errno));
        return;
    }
    fprintf(f, "{\"v\":1,\"type\":\"%s\",\"ts\":\"%s\",\"session\":%d%s}\n", type, ts, session, extra);
    fflush(f);
    fclose(f);
    if (show_console())
        printf("  [LOG] %s %s\n", type, extra);
}

/* ───────────────────────── 8. 문제 만들기 ───────────────────────── */

struct problem {
    const char *kind;     /* add, sub, seq */
    char expr[24];        /* 기록용: 3+4, 7-3, 1 3 5 7 ? */
    char lcd[17];         /* LCD1 윗줄 */
    int answer;           /* 1~9 */
};

static void make_problem(int diff, int prev, struct problem *p)
{
    int a, b, t, k, s, i, ok;
    char *w;

    do {
        if (diff == EASY || (diff == NORMAL && rnd(0, 1) == 0)) {
            /* 덧셈: 정답 t를 먼저 고르고 a + b = t 로 나눈다 */
            t = rnd(2, 9);
            a = rnd(1, t - 1);
            b = t - a;
            p->kind = "add";
            snprintf(p->expr, sizeof(p->expr), "%d+%d", a, b);
            if (diff == EASY) {
                /* 5살용: 숫자 대신 꽉 찬 칸(0xFF)을 개수만큼. a+b<=9라 16칸 안에 들어간다 */
                w = p->lcd;
                for (i = 0; i < a; i++) *w++ = (char)0xFF;
                w += sprintf(w, " + ");
                for (i = 0; i < b; i++) *w++ = (char)0xFF;
                sprintf(w, " =?");
            } else {
                snprintf(p->lcd, sizeof(p->lcd), "%d + %d = ?", a, b);
            }
        } else if (diff == NORMAL) {
            /* 뺄셈: a - b = t, a는 9 이하 */
            t = rnd(1, 8);
            a = rnd(t + 1, 9);
            b = a - t;
            p->kind = "sub";
            snprintf(p->expr, sizeof(p->expr), "%d-%d", a, b);
            snprintf(p->lcd, sizeof(p->lcd), "%d - %d = ?", a, b);
        } else {
            /* 수열: 등차(간격 ±1~3) 2/3, 반복(x y x y ?) 1/3. 다섯 수 모두 1~9일 때만 */
            int v[5];
            if (rnd(0, 2) < 2) {
                do {
                    k = rnd(1, 3) * (rnd(0, 1) ? 1 : -1);
                    s = rnd(1, 9);
                    ok = (s + 4 * k >= 1 && s + 4 * k <= 9);
                } while (!ok);
                for (i = 0; i < 5; i++) v[i] = s + i * k;
            } else {
                a = rnd(1, 9);
                do { b = rnd(1, 9); } while (b == a);
                v[0] = a; v[1] = b; v[2] = a; v[3] = b; v[4] = a;
            }
            t = v[4];
            p->kind = "seq";
            snprintf(p->expr, sizeof(p->expr), "%d %d %d %d ?", v[0], v[1], v[2], v[3]);
            snprintf(p->lcd, sizeof(p->lcd), "%s", p->expr);
        }
    } while (t == prev);   /* 같은 정답이 연달아 나오지 않게 */
    p->answer = t;
}

/* ───────────────────────── 9. 상태 머신 ───────────────────────── */

enum { ST_IDLE, ST_QUESTION, ST_OPENED };

static struct {
    int st;
    int diff;
    int session;          /* 진행 중인 판 번호. 0 = 판 없음 */
    int last_session;
    struct problem p[NUM_Q];
    int k;                /* 지금 문제 0~3 */
    int g;                /* 지금 고른 숫자 1~9 */
    int wrong;            /* 지금 문제에서 틀린 횟수 */
    int tries;            /* 이번 판 전체 제출 수 */
    int solved;           /* 맞힌 자리 수 */
    int64_t q_shown_ms;   /* 지금 문제가 나온 시각 */
    int64_t last_input_ms;
    int64_t adult_t[EMERGENCY_PRESSES];
    int diff_before_adult;
} G;

static void code_string(char *dst)   /* "CODE 3 7 _ _" */
{
    int i;
    dst += sprintf(dst, "CODE");
    for (i = 0; i < NUM_Q; i++)
        dst += sprintf(dst, " %c", i < G.solved ? '0' + G.p[i].answer : '_');
}

static void adult_lcd(void)
{
    char l1[40], l2[40];
    int i;

    if (G.st == ST_QUESTION) {
        char *w = l1 + sprintf(l1, "PW ");
        for (i = 0; i < NUM_Q; i++) *w++ = '0' + G.p[i].answer;
        sprintf(w, "   Q%d/%d", G.k + 1, NUM_Q);
        snprintf(l2, sizeof(l2), "%-6s  TRY %02d", diff_name[G.diff], G.tries);
    } else if (G.st == ST_OPENED) {
        snprintf(l1, sizeof(l1), "OPENED  #%d", G.last_session);
        snprintf(l2, sizeof(l2), "START/ADULT=LOCK");
    } else {
        snprintf(l1, sizeof(l1), "LOCKED  %s", diff_name[G.diff]);
        snprintf(l2, sizeof(l2), "1x MODE 3x OPEN");
    }
    lcd_set(1, l1, l2);
}

static void enter_idle(void)
{
    char l2[24];

    G.st = ST_IDLE;
    G.session = 0;
    G.solved = 0;
    memset(cur.seg, 0, 3);
    cur.led = LED_LAMP;            /* 잠김: 표시등 깜빡임 */
    cur.face = FACE_IDLE;
    snprintf(l2, sizeof(l2), "LEVEL %s", diff_name[G.diff]);
    lcd_set(0, " PRESS START!", l2);
    adult_lcd();
}

static void show_question(int k)
{
    char code[24];

    G.st = ST_QUESTION;
    G.k = k;
    G.g = 1;
    G.wrong = 0;
    G.q_shown_ms = now_ms();
    cur.seg[0] = 0;
    cur.seg[1] = SEG[G.g];
    cur.seg[2] = SEG[k + 1];
    cur.led = LED_LAMP;
    cur.face = FACE_THINK;
    code_string(code);
    lcd_set(0, G.p[k].lcd, code);
    adult_lcd();
}

static void start_game(void)
{
    int i, j, dup, prev = 0;

    G.session = ++G.last_session;
    session_save(G.session);
    for (i = 0; i < NUM_Q; i++) {
        do {   /* 한 판 안에서 똑같은 식은 다시 내지 않는다 */
            make_problem(G.diff, prev, &G.p[i]);
            for (dup = 0, j = 0; j < i; j++)
                if (!strcmp(G.p[j].expr, G.p[i].expr))
                    dup = 1;
        } while (dup);
        prev = G.p[i].answer;
    }
    G.tries = 0;
    G.solved = 0;
    log_write("session_start", G.session, ",\"difficulty\":\"%s\"", diff_name[G.diff]);
    sound(SND_TICK);
    show_question(0);
}

static void end_session(int opened, const char *reason)
{
    if (G.session == 0)
        return;
    log_write("session_end", G.session, ",\"opened\":%s,\"reason\":\"%s\"",
              opened ? "true" : "false", reason);
    G.session = 0;
}

/* 열기 연출: 표시등 끔 → 잠금 해제 → 0.5초 → 바람개비 3초 + 멜로디 → OPENED */
static void unlock(const char *reason)
{
    char code[24];

    if (G.st == ST_OPENED)
        return;
    cur.led = 0;
    cur.seg[0] = 0;
    cur.face = FACE_HEART;
    code_string(code);
    lcd_set(0, "  SNACK TIME!", G.solved == NUM_Q ? code : "");
    out_flush();

    lock_move(1);
    sleep_ms(SERVO_SETTLE_MS);
    cur.led = LED_FAN;
    out_flush();
    sound(SND_OPEN);
    sleep_ms(FAN_MS);
    cur.led = 0;

    end_session(1, reason);
    G.st = ST_OPENED;
    lcd_set(0, "  SNACK TIME!", " START = LOCK");
    adult_lcd();
    ev_flush();
}

static void relock(void)
{
    lock_move(0);
    sound(SND_TICK);
    enter_idle();
    ev_flush();
}

static void judge(void)
{
    struct problem *p = &G.p[G.k];
    int d = abs(G.g - p->answer);
    int correct = (d == 0);
    char code[24];

    G.tries++;
    log_write("attempt", G.session,
              ",\"q\":%d,\"kind\":\"%s\",\"expr\":\"%s\",\"answer\":%d,\"guess\":%d,"
              "\"dist\":%d,\"correct\":%s,\"elapsed_ms\":%lld,\"input\":\"dial\"",
              G.k + 1, p->kind, p->expr, p->answer, G.g, d, correct ? "true" : "false",
              (long long)(now_ms() - G.q_shown_ms));

    if (correct) {
        G.solved = G.k + 1;
        cur.seg[0] = 0;
        cur.led = (cur.led | LED_GREEN) & ~LED_YELLOW;
        cur.face = FACE_HAPPY;
        code_string(code);
        lcd_set(0, "  GOOD JOB!", code);
        adult_lcd();
        sound(SND_CORRECT);
        out_flush();
        sleep_ms(REVEAL_MS);

        if (G.solved == NUM_Q)
            unlock("solved");
        else
            show_question(G.k + 1);
        ev_flush();      /* 축하 중에 돌린 다이얼은 버린다 */
        return;
    }

    /* 오답: 거리 LED d개, 3번째부터 노랑 + 방향 화살표 */
    G.wrong++;
    cur.seg[0] = (uint8_t)((1u << d) - 1);
    sound(SND_WRONG);
    if (G.wrong >= HINT_FROM_WRONG) {
        cur.led |= LED_YELLOW;
        cur.face = (G.g < p->answer) ? FACE_UP : FACE_DOWN;
    } else {
        cur.face = FACE_THINK;
    }
    adult_lcd();
}

/* 어른 버튼: 1번 = 난이도 순환(대기 중) / 다시 잠그기(열림), 2초 안에 3번 = 비상 열림 */
static void on_adult(void)
{
    int64_t t = now_ms();
    int i, n = 0;

    for (i = EMERGENCY_PRESSES - 1; i > 0; i--)
        G.adult_t[i] = G.adult_t[i - 1];
    G.adult_t[0] = t;
    for (i = 0; i < EMERGENCY_PRESSES; i++)
        if (G.adult_t[i] && t - G.adult_t[i] <= EMERGENCY_WINDOW_MS)
            n++;
    if (n == 1)
        G.diff_before_adult = G.diff;

    if (n >= EMERGENCY_PRESSES) {
        memset(G.adult_t, 0, sizeof(G.adult_t));
        if (G.st == ST_OPENED)
            return;
        if (show_console())
            printf("  [ADULT] emergency open\n");
        G.diff = G.diff_before_adult;   /* 앞의 두 번 누름으로 바뀐 난이도를 되돌린다 */
        unlock("emergency");
        return;
    }

    if (G.st == ST_IDLE) {
        G.diff = (G.diff + 1) % NUM_DIFF;
        enter_idle();
    } else if (G.st == ST_OPENED) {
        relock();
    }
    /* 문제 푸는 중에는 한 번 누름은 무시 (비상 열림 횟수만 센다) */
}

static void handle(int e)
{
    G.last_input_ms = now_ms();
    if (show_console())
        printf("> %s\n", ev_name[e]);

    if (e == EV_ADULT) {
        on_adult();
        return;
    }

    switch (G.st) {
    case ST_IDLE:
        if (e == EV_START)
            start_game();
        break;
    case ST_QUESTION:
        if (e == EV_CW || e == EV_CCW) {
            G.g = (G.g - 1 + (e == EV_CW ? 1 : -1) + 9) % 9 + 1;   /* 9 다음 1, 1 이전 9 */
            cur.seg[1] = SEG[G.g];
            sound(SND_TICK);
        } else if (e == EV_PUSH) {
            judge();
        }
        break;
    case ST_OPENED:
        if (e == EV_START)
            relock();
        break;
    }
}

static void check_timeout(void)
{
    if (G.st == ST_QUESTION && now_ms() - G.last_input_ms > opt.timeout_s * 1000LL) {
        if (show_console())
            printf("  [TIMEOUT] no input for %d s\n", opt.timeout_s);
        end_session(0, "timeout");
        enter_idle();
    }
}

/* ───────────────────────── 10. 시작과 끝 ───────────────────────── */

static int open_dev(const char *path, int flags)
{
    int fd;

    if (opt.sim)
        return -1;
    fd = open(path, flags);
    if (fd < 0)
        fprintf(stderr, "skip %s: %s\n", path, strerror(errno));
    return fd;
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(const char *me)
{
    printf("usage: %s [--sim] [-v] [--level EASY|NORMAL|HARD] [--log-dir DIR] [--timeout SEC] [--seed N] [--quiet-tick]\n"
           "  --sim        no hardware, play on the console (keys: d/a dial, p push, s start, m adult, q quit)\n"
           "  -v           print the console panel also with real hardware\n"
           "  --log-dir    default /var/lib/safe/logs (sim: ./sim_logs)\n", me);
}

int main(int argc, char **argv)
{
    static struct reader btn = { DEV_BUTTON, -1, { EV_NONE, EV_START, EV_ADULT, EV_NONE } };
    static struct reader enc = { DEV_ENCODER, -1, { EV_NONE, EV_CW, EV_CCW, EV_PUSH } };
    pthread_t th;
    struct sigaction sa;
    int i, e;

    opt.seed = (unsigned)time(NULL) ^ (unsigned)getpid();
    opt.timeout_s = IDLE_TIMEOUT_S;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sim")) opt.sim = 1;
        else if (!strcmp(argv[i], "-v")) opt.verbose = 1;
        else if (!strcmp(argv[i], "--quiet-tick")) opt.quiet_tick = 1;
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) opt.timeout_s = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) opt.seed = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--log-dir") && i + 1 < argc) snprintf(opt.log_dir, sizeof(opt.log_dir), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--level") && i + 1 < argc) {
            const char *l = argv[++i];
            opt.start_diff = !strcmp(l, "HARD") ? HARD : !strcmp(l, "NORMAL") ? NORMAL : EASY;
        } else { usage(argv[0]); return 1; }
    }
    if (!opt.log_dir[0])
        snprintf(opt.log_dir, sizeof(opt.log_dir), "%s", opt.sim ? "./sim_logs" : "/var/lib/safe/logs");
    snprintf(state_path, sizeof(state_path), "%s/.session", opt.log_dir);
    mkdir_p(opt.log_dir);
    srand(opt.seed);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* 출력 장치 */
    fd_seg = open_dev(DEV_SHIFT595, O_WRONLY);
    fd_led = open_dev(DEV_LED, O_RDWR);
    fd_lcd[0] = open_dev(DEV_LCD_KID, O_WRONLY);
    fd_lcd[1] = open_dev(DEV_LCD_ADT, O_WRONLY);
    fd_mat = open_dev(DEV_MATRIX, O_WRONLY);
    fd_buz = open_dev(DEV_BUZZER, O_RDWR);
    fd_servo = open_dev(DEV_SERVO, O_RDWR);
    if (fd_buz >= 0)
        pthread_create(&th, NULL, sound_thread, NULL);

    /* 입력 장치 */
    btn.fd = open_dev(DEV_BUTTON, O_RDONLY);
    enc.fd = open_dev(DEV_ENCODER, O_RDONLY);
    if (btn.fd >= 0) pthread_create(&th, NULL, reader_thread, &btn);
    if (enc.fd >= 0) pthread_create(&th, NULL, reader_thread, &enc);

    /* 키보드: 시뮬레이션이면 항상, 실제 모드면 터미널일 때만 */
    if (isatty(STDIN_FILENO)) {
        struct termios t;
        tcgetattr(STDIN_FILENO, &tty_saved);
        t = tty_saved;
        t.c_lflag &= ~(ICANON | ECHO);    /* 엔터 없이 한 글자씩. Ctrl+C는 그대로 */
        tcsetattr(STDIN_FILENO, TCSANOW, &t);
        tty_raw = 1;
        atexit(tty_restore);
    }
    if (opt.sim || tty_raw)
        pthread_create(&th, NULL, keyboard_thread, NULL);

    G.diff = opt.start_diff;
    G.last_session = session_load();
    G.last_input_ms = now_ms();
    if (show_console())
        printf("safe_game %s, level %s, log %s, last session %d, seed %u\n",
               opt.sim ? "SIM" : "HW", diff_name[G.diff], opt.log_dir, G.last_session, opt.seed);

    lock_move(0);          /* 켜질 때는 항상 잠금 */
    enter_idle();
    out_flush();

    /* 메인 루프: 이벤트 처리 → 시간 초과 확인 → 바뀐 출력 반영 */
    while (!g_stop) {
        e = ev_wait(200);
        if (e == EV_QUIT)
            break;
        if (e != EV_NONE)
            handle(e);
        check_timeout();
        out_flush();
    }

    /* 정리: 진행 중인 판은 quit으로 닫고, 표시만 끈다 (잠금 상태는 그대로 둔다) */
    end_session(0, "quit");
    if (fd_seg >= 0) ioctl(fd_seg, SHIFT595_CLEAR);
    if (fd_led >= 0) led_apply(LED_LAMP);
    if (fd_mat >= 0) matrix_write_face(FACE_OFF);
    if (fd_buz >= 0) ioctl(fd_buz, BUZZER_OFF);
    if (fd_lcd[0] >= 0) ioctl(fd_lcd[0], LCD_CLEAR);
    if (fd_lcd[1] >= 0 && write(fd_lcd[1], "GAME STOPPED", 12) < 0)
        fprintf(stderr, "lcd1 write failed\n");
    tty_restore();
    if (show_console())
        printf("bye\n");
    return 0;
}
