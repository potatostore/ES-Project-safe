# 수학 퍼즐 간식 금고 (ES-Project-safe)

5살 아이가 수학 문제 4개를 풀면 비밀번호 4자리가 완성되어 간식 금고가 열리고, 부모는 그 기록을 웹에서 통계와 LLM 요약으로 보는 라즈베리 파이 4B 프로젝트임.

- 하드웨어는 전부 직접 만든 **리눅스 커널 모듈(/dev 장치)**로 감쌈.
- 게임은 그 위에서 도는 **C 프로그램(safe_game)**임.
- 기록 분석은 **Python(safe_llm) + 파이 안에서 도는 LLM(EXAONE 4.0 1.2B)**이 맡음. 인터넷 없이 동작해서 아이 기록이 밖으로 나가지 않음.

칸반: https://github.com/users/potatostore/projects/6

---

## 목차

1. [개요](#1-개요)
2. [한 판의 흐름](#2-한-판의-흐름)
3. [하드웨어](#3-하드웨어)
4. [소프트웨어 구조](#4-소프트웨어-구조)
5. [처음 준비 (라즈베리 파이)](#5-처음-준비-라즈베리-파이)
6. [커널 모듈 빌드와 적재](#6-커널-모듈-빌드와-적재)
7. [장치별 테스트](#7-장치별-테스트)
8. [게임 실행](#8-게임-실행)
9. [기록 분석, LLM, 부모 웹](#9-기록-분석-llm-부모-웹)
10. [시연할 때 순서](#10-시연할-때-순서)
11. [문제 해결](#11-문제-해결)
12. [관련 문서](#12-관련-문서)

---

## 1. 개요

### 무엇을 만드나

| 대상 | 하는 일 |
|---|---|
| 아이 | 시작 버튼 → LCD에 나온 문제를 다이얼로 풀기 → 4문제를 맞히면 금고가 열림 |
| 부모 | 금고 뒤쪽 LCD로 비밀번호·진행 상황 확인, 어른 버튼으로 난이도 변경·비상 열림, 웹으로 기록 확인 |

### 주요 기능

- **난이도 3단계:** EASY(덧셈, LCD에 숫자 대신 칸 개수로 표시), NORMAL(덧셈·뺄셈), HARD(수열). 정답은 항상 1~9임.
- **실패 없는 힌트:**
  - 틀리면 정답과의 거리만큼 LED가 켜짐(거리 LED 8개).
  - 같은 문제를 3번째 틀리면 노랑 LED와 도트 매트릭스 화살표(위로·아래로)가 나옴.
- **열림 연출:** 잠금 표시등 꺼짐 → 잠금 해제(서보) → 바람개비 3초 + 멜로디 → 매트릭스 하트.
- **기록:** 판 시작, 답 제출, 판 끝마다 JSON 한 줄씩 저장함(`app/llm/LOG_FORMAT.md`).
- **부모 웹:** 오늘·이번 주 통계 표와 그래프, LLM 요약 문장, "요즘 뺄셈은 어때?" 같은 질문에 답하기.

### 이 프로젝트에서 보여 주는 것

1. **커널 드라이버:** GPIO 레지스터를 ioremap으로 직접 다루는 모듈 8개(장치 파일 9개).
   - 버튼·엔코더: 인터럽트 + 링 버퍼 + 블로킹 read
   - 도트 매트릭스: hrtimer로 1ms마다 한 줄씩 스캔
   - 7세그·LED: ioctl, write
2. **멀티스레드 게임:**
   - 입력 스레드 → 이벤트 큐(mutex + 조건 변수) → 상태 머신
   - 부저는 소리 스레드에서 따로 울림.
   - 하드웨어 없이 콘솔로도 똑같이 돌아감(`--sim`).
3. **온디바이스 LLM:** 숫자는 코드가 계산하고, LLM은 문장만 씀. 문장마다 숫자·단어를 검사해서 틀리면 다시 쓰게 하고, 그래도 안 되면 정해진 문장으로 바꿈.

---

## 2. 한 판의 흐름

```
[대기] ─ 시작 버튼 ─▶ [문제 1] ─ 정답 ─▶ [문제 2] ─▶ [문제 3] ─▶ [문제 4] ─ 정답 ─▶ [열림]
                        ▲    │                                                     │
                        └────┘ 오답이면 힌트 주고 같은 문제 계속                    │
[대기] ◀──────────────── 시작 버튼 또는 어른 버튼 (다시 잠그기) ───────────────────┘
```

| 상태 | 보이는 것 | 다음으로 |
|---|---|---|
| 대기 | 잠금 표시등 깜빡임, 매트릭스 눈, 앞 LCD "PRESS START!" | 시작 버튼 → 문제 1 |
| 문제 k | 앞 LCD 1줄 문제, 2줄 "CODE 3 7 _ _" / 왼쪽 7세그 = k, 가운데 7세그 = 고른 숫자 / 뒤 LCD "PW 3719 Q2/4" | 다이얼 누름 → 판정 |
| 정답 | 초록 LED, 띠동 소리, 웃는 눈, 한 자리 공개 (1.5초) | k < 4 → 문제 k+1, k = 4 → 열림 |
| 오답 | 거리 LED \|고른 수 − 정답\|개, 삑 소리. 3번째 오답부터 노랑 LED + 화살표 | 같은 문제 계속 |
| 열림 | 표시등 꺼짐 → 잠금 해제 → 바람개비 3초 + 멜로디 → 하트, "SNACK TIME!" | 시작 버튼 또는 어른 버튼 → 다시 잠금 → 대기 |

공통 규칙:

- 문제를 푸는 중 **90초 동안 입력이 없으면** 대기로 돌아감. 금고는 잠긴 그대로임(기록: timeout).
- **어른 버튼 1번:** 대기 중이면 난이도 변경(EASY → NORMAL → HARD), 열림 상태면 다시 잠금.
- **어른 버튼 2초 안에 3번:** 비상 열림(기록: emergency). 버튼 드라이버가 누른 순간만 알려 줘서 길게 누르기 대신 이 방식을 씀.

---

## 3. 하드웨어

### 부품

| 부품 | 수량 | 역할 |
|---|---|---|
| Raspberry Pi 4B (8GB) + 40핀 GPIO 확장보드 | 1 | 전체 제어 |
| 74HC595 시프트 레지스터 | 6 | 체인 A(거리 LED·7세그 2개), 체인 B(매트릭스 행·열) |
| 빨간 LED (거리 표시) | 8 | 오답 거리 |
| 7세그먼트 (공통 음극) | 2 | 문제 번호, 고른 숫자 |
| 초록·노랑 LED | 각 1 | 정답, 방향 힌트 |
| 8×8 도트 매트릭스 | 2 | 두 눈 (표정, 화살표, 하트) |
| LCD1602 | 2 | 앞(아이용), 뒤(어른용) |
| 로터리 엔코더 (푸시 버튼 포함) | 1 | 숫자 고르기·제출 |
| 푸시 버튼 | 2 | 시작, 어른용 |
| 능동 부저 + 4N35 + NPN 트랜지스터 | 1 | 소리 |
| NE555 + LED | 1 | 잠금 표시등(깜빡임) |
| L293D + DC 모터 | 1 | 바람개비 |
| SG90 서보 | 1 | 잠금 빗장 |
| 가변저항 | 2 | LCD 명암 |
| 저항 220Ω 30, 10kΩ 5 / 콘덴서 104 7, 22μF 1 | | |

### GPIO 핀 배정

| GPIO | 연결 | 드라이버 |
|---|---|---|
| 17 / 27 / 18 | 체인 A DS / SH_CP / ST_CP | shift595 |
| 10 / 11 / 9 | 체인 B DS / SH_CP / ST_CP | matrix |
| 16 | LCD RS (두 LCD 공유) | lcd |
| 22 / 3 | LCD1 E / LCD2 E (따로) | lcd |
| 25 / 24 / 23 / 26 | LCD D4 / D5 / D6 / D7 (두 LCD 공유) | lcd |
| 5 / 6 / 13 | 엔코더 CLK / DT / SW | encoder |
| 19 / 20 | 시작 버튼 / 어른 버튼 | button |
| 4 | 부저 (4N35 → NPN) | buzzer |
| 8 / 7 | 초록 LED / 노랑 LED | led (bit0 / bit1) |
| 2 | NE555 RESET (잠금 표시등) | led (bit2) |
| 21 | L293D EN1,2 (바람개비) | led (bit3) |
| 12 | 서보 신호 | servo |

### 브레드보드 구성

| 보드 | 내용 |
|---|---|
| 보드 1 (65열) | GPIO 확장보드 + 74HC595 A1·A2·A3 |
| 보드 2 (65열) | 거리 LED 8개, 7세그 2개, 초록·노랑 LED |
| 보드 3 (65열) | 74HC595 B1(행)·B2(왼쪽 눈 열)·B3(오른쪽 눈 열) + 열 저항 220Ω 16개 |
| 보드 4 (65열) | 엔코더, 버튼 2개, 4N35+부저, NE555, L293D, 가변저항 2개, LCD 2개(50~65열), 서보 |
| 보드 5 (30열) | 도트 매트릭스 2개 |

### 배선 주의

- 위쪽 레일 + 는 **3.3V**, 아래쪽 레일 + 는 **5V**임. GPIO에 들어가는 신호(엔코더 + 핀, 풀업 저항)는 반드시 **3.3V**에 연결함.
- `/boot/firmware/config.txt`에서 **SPI와 I2C를 켜지 않음.** GPIO 2·3·7~11을 일반 핀으로 씀.
- **엔코더 SW:** SW 열에 10kΩ(반대쪽 3.3V) + 104 콘덴서(반대쪽 GND)를 꽂음. 저항을 GND에 연결하면 푸시가 인식되지 않음.
- **LCD:** RW는 GND에 고정함. 두 LCD는 RS·D4~D7·전원을 공유하고 E만 따로 씀.
- **부저:** 4N35 5번 핀 → 5V, 4번 핀 → 1kΩ → NPN 베이스, NPN 컬렉터 → 부저 −, 이미터 → GND로 연결하면 소리가 커짐.
- **브레드보드 레일:** 가운데가 끊긴 레일이면 양쪽 끝에 모두 전원을 넣음. 안 그러면 7세그가 흐리게 나옴.
- 서보나 모터가 돌 때 파이가 재부팅되면 5V 레일을 별도 5V 어댑터로 바꾸고 GND만 공통으로 둠.

---

## 4. 소프트웨어 구조

### 폴더

```
ES-Project-safe/
├── modules/                커널 모듈 (장치마다 하나, X/X.c + Makefile)
│   ├── shift595/           /dev/shift595  체인 A: 거리 LED + 7세그 2개
│   ├── led/                /dev/safe_led  초록·노랑 LED, 잠금 표시등, 바람개비
│   ├── lcd/                /dev/lcd0, /dev/lcd1
│   ├── matrix/             /dev/matrix    도트 매트릭스 두 눈
│   ├── buzzer/             /dev/buzzer
│   ├── servo/              /dev/servo
│   ├── button/             /dev/button    시작·어른 버튼
│   └── encoder/            /dev/encoder   로터리 엔코더
├── tests/                  모듈별 테스트 프로그램 (X/Xtest.c + Makefile)
├── app/
│   ├── game/               게임 (safe_game.c 한 파일) → app/game/README.md
│   └── llm/                기록 통계·LLM 요약·질문·HTTP API → app/llm/README.md
│       └── LOG_FORMAT.md   게임 ↔ LLM이 같이 쓰는 기록 형식
└── README.md
```

### 전체 구조

```
                         ┌──────────── 맥북 / 휴대폰 브라우저 (부모 웹) ────────────┐
                         └───────────────────────▲───────────────────────────────────┘
                                                 │ HTTP JSON (포트 8000)
┌──────────── 사용자 공간 (라즈베리 파이 OS) ────┼──────────────────────────────────┐
│  safe_game (C)                  게임 기록        safe_llm (Python)                 │
│   button·encoder·키보드 스레드   /var/lib/safe/   통계 계산 (코드)                   │
│   → 이벤트 큐 → 상태 머신   ──▶  logs/날짜.jsonl ─▶ 요약·질문 (llama-server, LLM)   │
│   → 바뀐 출력만 write/ioctl                       HTTP API + 웹 페이지               │
│   소리 스레드 → buzzer                                                              │
└──────────────┬──────────────▲─────────────────────────────────────────────────────┘
       write·ioctl            │ read (블로킹)
┌──────────────▼──────────────┴──── 커널 공간: 직접 만든 모듈 8개 ──────────────────┐
│ shift595  safe_led  lcd0·lcd1  matrix  buzzer  servo  button  encoder              │
└──────────────────────────────┬─────────────────────────────────────────────────────┘
                               │ GPIO 레지스터 0xFE200000 (ioremap)
                           하드웨어
```

게임과 LLM 쪽은 **기록 파일로만** 이어져 있음. LLM이 느리거나 꺼져도 게임은 영향을 받지 않음.

### 커널 모듈 인터페이스

ioctl 번호는 헤더 없이 드라이버와 사용하는 쪽(테스트·게임)에 같은 값으로 정의함. 모듈을 올리면 dmesg에 번호를 찍음.

| 장치 | 쓰는 방법 | ioctl (번호) |
|---|---|---|
| /dev/shift595 | write 3바이트: [0] 거리 LED, [1] 고른 숫자 7세그, [2] 문제 번호 7세그 | SET_ALL 0x0000BC00, CLEAR 0x0000BC01, GET 0x8003BC02 |
| /dev/safe_led | ioctl로 비트 켜기·끄기 (bit0 초록, bit1 노랑, bit2 표시등, bit3 바람개비) | SET_BITS 0x4001BD00, CLEAR_BITS 0x4001BD01, GET 0x8001BD02 |
| /dev/lcd0, /dev/lcd1 | write 32바이트 (윗줄 16 + 아랫줄 16) | CLEAR _IO(0xBD, 0) |
| /dev/matrix | write 16바이트 (왼쪽 눈 8행 + 오른쪽 눈 8행, 한 행에 LED 4개까지) | 없음 |
| /dev/buzzer | ioctl로 패턴 재생 (0 짧게, 1 정답, 2 오답, 3 열림 멜로디). 한 프로그램만 열 수 있음 | ON/OFF/BEEP/PLAY _IO(0xBE, 0~3) |
| /dev/servo | ioctl 잠금·열기, write로 각도. 한 프로그램만 열 수 있음 | LOCK/OPEN/SET_ANGLE _IO(0xBF, 0~2) |
| /dev/button | read 1바이트를 기다림 (1 시작, 2 어른) | 없음 |
| /dev/encoder | read 1바이트를 기다림 (1 시계, 2 반시계, 3 누름) | 없음 |

---

## 5. 처음 준비 (라즈베리 파이)

### 5-1. 기본 설정

```bash
# 인터넷: 휴대폰 핫스팟에 연결 (처음 한 번)
nmcli dev wifi list
sudo nmcli dev wifi connect "핫스팟이름" password "비밀번호"
# 끊겼다가 다시 붙일 때
sudo nmcli dev wifi rescan && nmcli con up "핫스팟이름"

# 필요한 도구
sudo apt update
sudo apt install -y git build-essential cmake tmux

# 저장소
cd ~
git clone https://github.com/potatostore/ES-Project-safe.git
```

목록에 와이파이가 안 나오면 `sudo raspi-config` → Localisation Options → WLAN Country에서 KR을 고르고, `sudo rfkill unblock wifi`를 실행함.

### 5-2. 커널 소스 (모듈 빌드용)

모듈 Makefile은 `KDIR`이 가리키는 커널 소스로 빌드함. 지금 돌고 있는 커널(`uname -r`)과 버전이 같아야 함.

- **팀 기본값:** `KDIR ?= /home/potatostore/linux` (라즈베리 파이 커널 소스를 받아 둔 위치)
- **다른 방법:** 파이 OS의 커널 헤더 패키지를 설치하고 `KDIR=/lib/modules/$(uname -r)/build`로 빌드함. 패키지 이름은 OS 버전마다 다름(예: 64비트 Bookworm은 linux-headers-rpi-v8).

### 5-3. 기록 폴더

```bash
sudo mkdir -p /var/lib/safe/logs /var/lib/safe/reports
sudo chown -R $USER /var/lib/safe
```

---

## 6. 커널 모듈 빌드와 적재

### 빌드

```bash
cd ~/ES-Project-safe/modules
for m in shift595 led lcd matrix buzzer servo button encoder; do
    make -C $m || break
done
# 커널 소스 위치가 다르면
# make -C $m KDIR=/lib/modules/$(uname -r)/build
```

### 적재

```bash
cd ~/ES-Project-safe
./scripts/modules.sh
```

장치 파일 9개가 모두 보이면 성공. 순서는 상관없음.

모듈 옵션(필요할 때만):

| 모듈 | 옵션 | 기본값 |
|---|---|---|
| led | init_mask (올릴 때 켤 비트) | 0x04 (잠금 표시등) |
| shift595 | debug (보낸 3바이트를 dmesg에 출력) | 꺼짐 |
| servo | lock_angle, open_angle, min_us, max_us, move_ms | 0, 90, 1000, 2000, 600 |

예: `sudo insmod servo/servo.ko lock_angle=10 open_angle=100`

### 확인과 내리기

```bash
lsmod | grep -E "shift595|led|lcd|matrix|buzzer|servo|button|encoder"
cat /proc/interrupts | grep -E "button|encoder"     # 누를 때·돌릴 때 숫자가 올라가야 함
sudo rmmod encoder button servo buzzer matrix lcd led shift595
```

버튼·엔코더 모듈은 핀마다 인터럽트를 하나씩 받음(button_start, button_adult, encoder_clk, encoder_dt, encoder_sw). dmesg에 "GPIO19 mapped to virq …"처럼 핀 5개가 찍힘.

---

## 7. 장치별 테스트

모듈을 올린 뒤, 장치 하나씩 테스트 프로그램으로 확인함.

```bash
cd ~/ES-Project-safe/tests/<장치이름>
make
sudo ./<장치이름>test
```

| 테스트 | 확인할 것 |
|---|---|
| shift595test | 거리 LED 0→8개, 고른 숫자 7세그 0→9, 문제 번호 7세그 1→4, 세 칩 동시, ioctl 전체 켜기·끄기 |
| ledtest | 초록·노랑 LED, 잠금 표시등 깜빡임, 바람개비 회전 |
| lcdtest | 두 LCD에 서로 다른 글자, 화면과 비교 후 Enter (안 보이면 가변저항 돌리기) |
| matrixtest | 전체 점등, 행·열 순회, 두 눈에 L·R, 표정 |
| buzzertest | `sudo ./buzzertest all`로 실행: 켜기·끄기, BEEP, 패턴 4개(short·correct·wrong·open) |
| buttontest | 누를 때마다 START/ADULT와 누적 횟수 출력 (한 번 누르면 1씩만 올라야 함) |
| encodertest | 돌리면 g가 1~9를 돌고, 누르면 PUSH |

- 서보 테스트는 아직 main에 없고 dev/servo/test 브랜치에 있음.
- **게임을 돌리기 전에 테스트 프로그램은 모두 끌 것.** buzzer·servo는 한 프로그램만 열 수 있음. button·encoder는 같이 읽으면 이벤트를 나눠 가져감.

---

## 8. 게임 실행

자세한 옵션과 내부 구조: [app/game/README.md](app/game/README.md)

### 8-1. 하드웨어 없이 먼저 (콘솔)

```bash
cd ~/ES-Project-safe/app/game
make
./safe_game --sim
# /var/lib/safe/logs에 로그를 남기고 싶은 실제 게임은 --sim 없이 실행
```

콘솔에 LCD 두 개, 7세그, LED, 매트릭스 상태가 그림으로 찍힘. 기록은 `./sim_logs`에 쌓임.

| 키 | 장치 대신 |
|---|---|
| d 또는 → | 다이얼 시계 방향 (+1) |
| a 또는 ← | 다이얼 반시계 방향 (−1) |
| p 또는 스페이스 | 다이얼 누르기 (제출) |
| s | 시작 버튼 |
| m | 어른 버튼 |
| q | 종료 |

맥북에서도 돌려 볼 수 있음: `cc -O2 -pthread -o safe_game safe_game.c && ./safe_game --sim`

### 8-2. 실제 장치로

```bash
cd ~/ES-Project-safe/app/game
make
sudo ./safe_game -v
```

| 옵션 | 뜻 |
|---|---|
| -v | 실제 장치를 쓰면서 콘솔에도 상태 출력 (처음 맞춰 볼 때 추천) |
| --level EASY / NORMAL / HARD | 처음 난이도 |
| --timeout SEC | 문제 중 입력이 없을 때 대기로 돌아가는 시간 (기본 90, 시연 땐 30 추천) |
| --log-dir DIR | 기록 폴더 (기본 /var/lib/safe/logs) |
| --seed N | 문제를 매번 똑같이 (시험용) |
| --quiet-tick | 다이얼 돌릴 때 틱 소리 끄기 |

- 열리지 않는 장치는 "skip /dev/…"만 찍고 나머지로 계속 돌아감. 모듈을 하나씩 올리며 맞춰 봐도 됨.
- 터미널에서 실행하면 실제 모드에서도 위 키보드 키가 같이 동작함. 엔코더가 아직 없어도 진행할 수 있음.
- 답을 미리 알고 싶으면 뒤 LCD(어른용)나 -v 콘솔의 "PW 3719"를 보면 됨.
- **항상 sudo로 실행할 것.** sudo로 만든 기록 파일과 판 번호 파일(.session)은 root 소유가 됨. 그 뒤에 sudo 없이 실행하면 기록을 못 쓰고 판 번호가 다시 앞 번호부터 나옴.

### 8-3. 기록 확인

```bash
tail -f /var/lib/safe/logs/$(date +%F).jsonl
```

한 판에 이런 줄들이 쌓임(형식: [app/llm/LOG_FORMAT.md](app/llm/LOG_FORMAT.md)).

```
{"v":1,"type":"session_start","ts":"2026-12-08T18:40:02+09:00","session":37,"difficulty":"EASY"}
{"v":1,"type":"attempt","ts":"2026-12-08T18:40:10+09:00","session":37,"q":1,"kind":"add","expr":"3+4","answer":7,"guess":7,"dist":0,"correct":true,"elapsed_ms":7400,"input":"dial"}
{"v":1,"type":"session_end","ts":"2026-12-08T18:40:46+09:00","session":37,"opened":true,"reason":"solved"}
```

---

## 9. 기록 분석, LLM, 부모 웹

자세한 설계와 API: [app/llm/README.md](app/llm/README.md)

### 9-1. llama.cpp와 모델 (한 번만)

```bash
mkdir -p ~/llm && cd ~/llm
git clone --depth 1 https://github.com/ggml-org/llama.cpp
cd llama.cpp
cmake -B build -DLLAMA_CURL=OFF -DGGML_NATIVE=ON
cmake --build build --config Release -j4 --target llama-server     # 10~20분

cd ~/llm
wget -O EXAONE-4.0-1.2B-Q4_K_M.gguf \
  https://huggingface.co/LGAI-EXAONE/EXAONE-4.0-1.2B-GGUF/resolve/main/EXAONE-4.0-1.2B-Q4_K_M.gguf
```

빌드가 오래 걸리니 SSH가 끊겨도 계속되게 tmux 안에서 실행할 것.

### 9-2. 설정

```bash
cd ~/ES-Project-safe/app/llm
cp config.example.json config.json
```

라즈베리 파이 4에서는 7일 요약이 2~3분 걸려서 `llm_timeout_sec`을 400으로 올려 두는 걸 추천함.

### 9-3. 실행

```bash
# 방법 A) tmux 백그라운드 사용
# 1) LLM 서버 (tmux 안에서, 백그라운드)
tmux new -d -s llm '~/llm/llama.cpp/build/bin/llama-server -m ~/llm/EXAONE-4.0-1.2B-Q4_K_M.gguf --jinja -c 4096 -t 4 --host 127.0.0.1 --port 8080'
curl http://127.0.0.1:8080/health          # 모델을 다 읽으면 {"status":"ok"}

# 2) 기록이 없으면 예시 기록 만들기
cd ~/ES-Project-safe/app/llm
python3 -m safe_llm sample --days 14

# 3) 요약을 미리 만들어 두기 (오늘 + 7일, 2~3분)
python3 -m safe_llm nightly

# 4) API + 웹 서버
python3 -m safe_llm serve                   

# 방법 B) terminal 창 2개 사용
# 1) 한쪽 터미널에서 llama-server 띄우기
~/llm/llama.cpp/build/bin/llama-server -m ~/llm/EXAONE-4.0-1.2B-Q4_K_M.gguf --jinja -c 4096 -t 4 --host 127.0.0.1 --port 8080

# 2) 다른쪽 터미널에서 llm-server 띄우기
cd ~/ES-Project-safe/app/llm
python3 -m safe_llm serve

# 이후 라즈베리파이 ip를 통해 확인
# ex) http://<rasp_ip>:8000
```

명령줄로 바로 보기:

```bash
python3 -m safe_llm stats --period week
python3 -m safe_llm summary --period day
python3 -m safe_llm ask "요즘 뺄셈은 어때?"
```

### 9-4. 부모 웹 접속

- **맥북과 랜선 직결:** 파이 eth0에 192.168.200.100 고정, 맥북 이더넷을 192.168.200.x(같은 대역)로 수동 설정 → 브라우저에서 http://192.168.200.100:8000
- **같은 와이파이:** http://파이IP:8000 (`hostname -I`로 확인)
- API만 보기: http://파이IP:8000/api/stats?period=week

> 참고: 부모 웹 화면(app/llm/web/index.html)과 그 화면을 보내 주는 api.py 변경은 아직 main에 올라가지 않음. 지금 main의 safe_llm은 /api/... 만 응답하고 / 에는 {"error":"없는 주소"}를 돌려줌. web 폴더가 올라간 뒤에는 / 에서 웹 화면이 열림.

### 9-5. 라즈베리 파이 4 실측 (방열판 없음, -t 4)

| 작업 | 시간 |
|---|---|
| 질문 답하기 (첫 질문 / 그다음) | 약 30초 / 약 8초 |
| 7일 요약 생성 | 105~182초 |
| CPU 온도 | 요약 생성 중 최고 75.4°C, 스로틀링 없음(80°C부터) |

그래서 **요약은 밤에 미리 만들어 두고(nightly), 낮에는 저장된 요약을 보여 줌.** 방열판과 팬을 달면 온도가 크게 내려감. CPU 위에 얼음은 올리지 말 것. 물방울이 맺혀 합선될 수 있음.

```bash
vcgencmd measure_temp
vcgencmd get_throttled     # 0x0 이면 스로틀링 없음
```

### 9-6. 부팅할 때 자동 실행 (선택)

deploy 폴더의 서비스 파일은 사용자 pi, 경로 /home/pi 기준임. 우리 파이에 맞게 바꾼 뒤 등록함.

```bash
cd ~/ES-Project-safe/app/llm/deploy
sed -i "s#/home/pi#$HOME#g; s#User=pi#User=$USER#g" *.service
sudo cp *.service *.timer /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now llama-server safe-llm safe-llm-nightly.timer
```

nightly 요약은 매일 21:30에 만들어짐. LLM 서버는 우선순위를 낮춰(Nice=10) 게임 입력과 매트릭스 표시가 끊기지 않게 했음.

---

## 10. 시연할 때 순서

시연 30분 전:

```bash
# SSH 창 1: 모듈
cd ~/ES-Project-safe/modules
for m in shift595 led lcd matrix buzzer servo button encoder; do sudo insmod $m/$m.ko; done

# SSH 창 2: LLM + 웹
tmux new -d -s llm '~/llm/llama.cpp/build/bin/llama-server -m ~/llm/EXAONE-4.0-1.2B-Q4_K_M.gguf --jinja -c 4096 -t 4 --host 127.0.0.1 --port 8080'
cd ~/ES-Project-safe/app/llm
python3 -m safe_llm ask "오늘 간식 몇 번 먹었어?"     # 미리 한 번 (첫 질문이 느림)
python3 -m safe_llm nightly
python3 -m safe_llm serve

# SSH 창 3: 게임
cd ~/ES-Project-safe/app/game && make
sudo ./safe_game -v --timeout 30

# SSH 창 4: 기록이 쌓이는 모습
tail -f /var/lib/safe/logs/$(date +%F).jsonl
```

시연 흐름:

1. 대기 화면
2. 어른 버튼으로 난이도 바꾸기
3. 시작
4. 일부러 틀려서 거리 LED, 3번째에 화살표
5. 정답
6. 나머지 문제 풀고 열기
7. 다시 잠그기
8. 맥북 웹에서 방금 한 판, 요약, 질문
9. `lsmod`와 `ls /dev`로 직접 만든 모듈 보여 주기

---

## 11. 문제 해결

| 증상 | 원인 | 해결 |
|---|---|---|
| insmod: Invalid parameters (button, encoder) | GPIO 0~27 공용 인터럽트에 직접 request_irq를 걸어서 커널이 거부 | 지금 main의 드라이버는 핀마다 인터럽트를 받도록 고쳐져 있음. 최신 코드로 다시 빌드 |
| insmod: Invalid module format | 빌드한 커널 소스와 지금 커널 버전이 다름 | `uname -r`과 KDIR 커널 버전 맞추기 |
| 게임에 "skip /dev/buzzer" (또는 servo) | 다른 프로그램(테스트)이 열고 있음 | 테스트 프로그램 끄기 |
| 버튼·다이얼이 가끔 무시됨 | 테스트 프로그램이 같은 장치를 같이 읽음 | 테스트 프로그램 끄기 |
| 엔코더 푸시가 안 됨 | SW 풀업이 없거나 저항이 GND에 연결됨 | 10kΩ을 SW ↔ 3.3V로. `pinctrl get 13`이 안 누를 때 hi인지 확인 |
| 돌리기만 해도 PUSH가 찍힘 | SW 선이 DT 선과 이어졌거나 잡음 | SW 열에 104(반대쪽 GND), DT 열과 닿은 다리·선 확인, `/proc/interrupts`의 encoder_sw가 돌릴 때 오르는지 확인 |
| LCD가 비어 있음 / 윗줄에 네모만 | 명암 / 초기화 실패 | 가변저항 돌리기 / E·RS 선 확인, 한쪽만 안 되면 그 LCD의 E선 |
| 7세그가 흐림 | 레일 한쪽 끝에만 전원 | 레일 양쪽 끝에 전원 연결 |
| 부저 소리가 작음 | 4N35만으로는 전류가 부족 / 스티커 | NPN 트랜지스터 추가, 부저 스티커 떼기, 부저 +를 5V로 |
| 웹에서 {"error":"없는 주소"} | 웹 화면 파일이 없는 safe_llm 버전 | web 폴더가 있는 버전으로 교체 후 serve 다시 실행 |
| /api/health가 503 | llama-server가 아직 모델을 읽는 중 | 잠시 뒤 다시 |
| 요약이 시간 초과 | 파이 4에서 7일 요약이 2~3분 | config.json의 llm_timeout_sec을 400으로 |
| apt가 DNS 오류 | eth0(직결)에 인터넷이 없음 | 핫스팟(wlan0)에 연결 |
| apt가 lock 대기 | 다른 apt가 실행 중 | `ps aux \| grep apt`로 찾아 종료 |
| 기록이 안 쌓임 | /var/lib/safe 권한 | 5-3의 chown, 게임은 sudo로 실행 |

---

## 12. 관련 문서

| 문서 | 내용 |
|---|---|
| [app/game/README.md](app/game/README.md) | 게임 옵션, 키, 내부 구조, 규칙 요약 |
| [app/llm/README.md](app/llm/README.md) | LLM 역할 분담, 검사 방식, API 상세 |
| [app/llm/LOG_FORMAT.md](app/llm/LOG_FORMAT.md) | 게임 기록 형식 (게임 ↔ LLM 약속) |
| 각 modules/X/X.c 맨 위 주석 | 레지스터 주소, 핀, ioctl 번호 설명 |
