# 게임 로그 형식 (게임 ↔ LLM·웹이 같이 쓰는 약속)

게임(safe_game)이 쓰고, safe_llm(통계·LLM·웹 API)이 읽는다. 이 문서가 바뀌면 양쪽을 같이 고친다.

## 파일

- 위치: 설정의 log_dir (기본 /var/lib/safe/logs)
- 이름: 날짜별 한 파일, YYYY-MM-DD.jsonl (예: 2026-12-08.jsonl)
- 형식: JSON Lines. 한 줄 = 기록 하나 = JSON 객체 하나. 줄 끝은 \n
- 게임은 파일 끝에 줄을 덧붙이기만 한다 (append). 이미 쓴 줄은 고치지 않는다.
- 읽는 쪽은 깨진 줄(쓰다 만 줄 등)을 건너뛴다.

## 공통 필드

| 필드 | 타입 | 설명 |
|---|---|---|
| v | 정수 | 형식 버전. 지금은 1 |
| type | 문자열 | session_start, attempt, session_end 중 하나 |
| ts | 문자열 | 기록 시각, ISO 8601 (예: 2026-12-08T18:42:10+09:00). 앞 10글자가 날짜로 쓰인다 |
| session | 정수 | 판 번호. 게임을 켤 때마다가 아니라 판마다 1씩 증가 (껐다 켜도 이어지게 저장) |

## type = session_start (판 시작)

| 필드 | 타입 | 설명 |
|---|---|---|
| difficulty | 문자열 | EASY, NORMAL, HARD |

## type = attempt (답 제출 한 번)

| 필드 | 타입 | 설명 |
|---|---|---|
| q | 정수 | 몇 번째 문제 (1~4) |
| kind | 문자열 | add(덧셈), sub(뺄셈), seq(수열) |
| expr | 문자열 | 문제 식 (예: 7-3, 3+4, 1 3 5 7 ?) |
| answer | 정수 | 정답 (1~9) |
| guess | 정수 | 아이가 고른 답 (1~9) |
| dist | 정수 | 거리, abs(guess - answer) |
| correct | 참/거짓 | 맞았는지 |
| elapsed_ms | 정수 | 그 문제가 화면에 나온 순간부터 이번 제출까지 걸린 시간 (밀리초) |
| input | 문자열 | 입력 방법 (dial). 선택 항목 |

같은 문제를 여러 번 틀리면 attempt가 여러 줄 생긴다. elapsed_ms는 매번 "문제가 나온 순간"부터 잰다. 그래서 맞힌 줄의 elapsed_ms가 그 문제를 푸는 데 걸린 전체 시간이다.

## type = session_end (판 끝)

| 필드 | 타입 | 설명 |
|---|---|---|
| opened | 참/거짓 | 금고가 열렸는지 (= 간식을 먹었는지) |
| reason | 문자열 | solved(4문제 다 맞힘), timeout(입력 없음으로 대기 복귀), emergency(어른 버튼 비상 해제), quit(기타 종료) |

## 예시 (한 판)

```
{"v":1,"type":"session_start","ts":"2026-12-08T18:40:02+09:00","session":37,"difficulty":"EASY"}
{"v":1,"type":"attempt","ts":"2026-12-08T18:40:10+09:00","session":37,"q":1,"kind":"add","expr":"3+4","answer":7,"guess":7,"dist":0,"correct":true,"elapsed_ms":7400,"input":"dial"}
{"v":1,"type":"attempt","ts":"2026-12-08T18:40:21+09:00","session":37,"q":2,"kind":"sub","expr":"7-3","answer":4,"guess":5,"dist":1,"correct":false,"elapsed_ms":9100,"input":"dial"}
{"v":1,"type":"attempt","ts":"2026-12-08T18:40:27+09:00","session":37,"q":2,"kind":"sub","expr":"7-3","answer":4,"guess":4,"dist":0,"correct":true,"elapsed_ms":15300,"input":"dial"}
{"v":1,"type":"attempt","ts":"2026-12-08T18:40:35+09:00","session":37,"q":3,"kind":"add","expr":"2+6","answer":8,"guess":8,"dist":0,"correct":true,"elapsed_ms":6800,"input":"dial"}
{"v":1,"type":"attempt","ts":"2026-12-08T18:40:44+09:00","session":37,"q":4,"kind":"add","expr":"5+1","answer":6,"guess":6,"dist":0,"correct":true,"elapsed_ms":8200,"input":"dial"}
{"v":1,"type":"session_end","ts":"2026-12-08T18:40:46+09:00","session":37,"opened":true,"reason":"solved"}
```

## C 게임에서 쓰는 방법 (요령)

- 판 시작, 제출, 판 끝마다 위 형식의 한 줄을 만들어 fopen(경로, "a") → fputs → fflush → fclose.
- 날짜가 바뀌면 파일 이름도 바뀐다 (그 순간의 날짜로 파일 이름을 만들면 자동).
- 디스크 쓰기는 출력 스레드가 아니라 메인 상태 머신에서 한 줄씩만 하면 충분히 빠르다 (한 줄 200바이트 정도).
