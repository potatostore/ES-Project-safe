# safe_game — 게임 로직 (#71)

커널 드라이버로 입력을 받고 출력을 내는 C 프로그램이에요. 문제 4개를 맞히면 비밀번호 4자리가 완성되고 금고가 열려요. 판마다 기록을 app/llm/LOG_FORMAT.md 형식으로 남겨서, safe_llm(통계·요약·부모 웹)이 그대로 읽어요.

## 빌드

```
cd app/game
make                                   # 라즈베리 파이에서
make CROSS_COMPILE=aarch64-linux-gnu-  # 다른 컴퓨터에서 교차 컴파일
```

## 실행

```
./safe_game --sim                 # 하드웨어 없이 콘솔로 (기록은 ./sim_logs)
sudo ./safe_game                  # 실제 장치 (기록은 /var/lib/safe/logs)
sudo ./safe_game -v               # 실제 장치 + 콘솔에 화면 상태도 출력
```

| 옵션 | 뜻 |
|---|---|
| --sim | 장치를 열지 않고 키보드로만 |
| -v | 실제 모드에서도 콘솔 화면 출력 |
| --level EASY/NORMAL/HARD | 처음 난이도 |
| --log-dir DIR | 기록 폴더 |
| --timeout SEC | 문제 중 무입력 시간 초과 (기본 90초, 시연 때 줄이기) |
| --seed N | 문제를 매번 똑같이 (시험용) |
| --quiet-tick | 다이얼 틱 소리 끄기 |

장치가 하나 없으면 "skip /dev/..."만 찍고 나머지로 계속 돌아가요. 그래서 모듈을 하나씩 올리면서 맞춰 볼 수 있어요.

## 키보드 (터미널에서 실행하면 실제 모드에서도 같이 동작)

| 키 | 장치 대신 |
|---|---|
| d 또는 → | 다이얼 시계 방향 (+1) |
| a 또는 ← | 다이얼 반시계 방향 (−1) |
| p 또는 스페이스 | 다이얼 누르기 (제출) |
| s | 시작 버튼 |
| m | 어른 버튼 |
| q | 종료 |
| . | 0.5초 쉬기 (스크립트용) |

스크립트로 한 판 돌리기 (seed 7이면 비밀번호 7574):

```
printf 'sppp.dddddd.p....dddd.p....dddddd.p....aaaaaa.p...........s..q' | ./safe_game --sim --seed 7
```

## 쓰는 장치

| 장치 | 쓰는 방법 |
|---|---|
| /dev/button | read 1바이트 (1 시작, 2 어른) |
| /dev/encoder | read 1바이트 (1 시계, 2 반시계, 3 누름) |
| /dev/shift595 | write 3바이트 ([0] 거리 LED, [1] 고른 숫자, [2] 문제 번호) |
| /dev/safe_led | ioctl SET_BITS / CLEAR_BITS (초록, 노랑, 잠금 표시등, 바람개비) |
| /dev/lcd0, /dev/lcd1 | write 32바이트 (아이용, 어른용) |
| /dev/matrix | write 16바이트 (두 눈 그림) |
| /dev/buzzer | ioctl BUZZER_PLAY (소리 스레드에서) |
| /dev/servo | ioctl SERVO_OPEN / SERVO_LOCK |

## 구조

```
button 스레드 ─┐
encoder 스레드 ─┼─▶ 이벤트 큐 ─▶ 메인 상태 머신 ─▶ out_flush() ─▶ LCD·7세그·LED·매트릭스
키보드 스레드 ─┘     (mutex+cond)   IDLE/QUESTION/OPENED     └▶ 기록 (JSON Lines)
                                         └─▶ 소리 스레드 ─▶ buzzer
```

- 메인은 출력할 값(struct panel)만 바꾸고, out_flush()가 바뀐 장치에만 써요.
- 부저 ioctl은 소리가 끝나야 돌아와서 소리 스레드에서 울려요. 그동안에도 다이얼이 멈추지 않아요.
- 정답 축하(1.5초)와 열기 연출(약 4초) 동안 쌓인 입력은 버려요.

## 규칙 요약

- 정답은 항상 1~9. EASY 덧셈(LCD에 칸 개수로), NORMAL 덧셈·뺄셈, HARD 수열.
- 오답이면 거리 LED가 |고른 수 − 정답|개 켜져요. 같은 문제를 3번째 틀리면 노랑 LED와 위·아래 화살표.
- 4문제를 다 맞히면: 잠금 표시등 끔 → 잠금 해제 → 바람개비 3초 + 멜로디 → 열림.
- 열림에서 시작 버튼이나 어른 버튼 → 다시 잠금.
- 어른 버튼 1번: 대기 중 난이도 바꾸기. 2초 안에 3번: 비상 열림 (기록 reason = emergency).
- 문제 중 90초 입력이 없으면 대기로 (reason = timeout).

버튼 드라이버가 누른 순간만 알려 주고 뗀 순간은 알려 주지 않아서, "2초 길게 누르기" 대신 "2초 안에 3번"으로 비상 열림을 정했어요.
