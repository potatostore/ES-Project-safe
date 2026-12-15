# safe_llm: 금고 기록 통계 + LLM 요약·질문 답하기 + JSON API

칸반: #94 (로그), #95 (LLM 실행 환경), #96 (요약·질문), #74 (부모 웹이 이 API를 부름)

게임이 남긴 로그를 읽어서

1. **통계**: 날짜별·유형별 정답률, 풀이 시간, 간식 횟수, 어려웠던 문제
2. **요약 문장**: 오늘·이번 주 기록을 부모에게 들려줄 3~5문장 (LLM)
3. **질문 답하기**: "요즘 뺄셈은 어때?" 같은 자유 질문에 기록으로 답 (LLM)

을 만들고, 전부 **JSON**으로 내보낸다. 휴대폰 웹, PC, 앱 어디서든 같은 Wi-Fi에서 HTTP로 부르면 된다.

부모용 화면(web/index.html)도 같이 들어 있다. 휴대폰 브라우저에서 **http://파이IP:8000** 을 열면 바로 보인다 (앱 설치 없음).

- 파이썬 표준 라이브러리만 사용 (파이에 추가 설치 없음)
- LLM은 파이 안의 llama-server가 돌린다. **인터넷 없이** 동작하고, 아이 기록이 밖으로 나가지 않는다.
- LLM 서버가 꺼져 있어도 통계와 대체 문장으로 응답한다 (데모가 멈추지 않음).

---

## 1. LLM은 어디까지 맡나

작은 모델(1.2B)을 실제로 돌려 보니, 숫자 목록을 통째로 주고 "요약해"라고 하면 이런 실수를 했다.

- "올랐다"를 "내려갔다"로, 덧셈을 뺄셈으로 바꿔 씀
- "28문제 중 41번을 맞췄다"처럼 숫자 관계를 지어냄
- 예시에 있던 숫자를 베껴 씀, 이모지·목록을 씀

그래서 역할을 나눴다. **숫자와 판단은 코드가, 말은 LLM이.**

| 기능 | 코드가 하는 일 | LLM이 하는 일 | 검사 |
|---|---|---|---|
| 요약 | 통계 계산, 무엇이 늘고 줄었는지 판단, 칸(슬롯)별 사실 문장 작성 | 칸마다 사실 문장을 부모에게 들려줄 존댓말 한 문장으로 다시 쓰기 (JSON 형식 강제) | 칸마다 숫자, 필수 단어, 증감 방향, 근거 없는 표현 검사 → 통과 못 한 칸은 고쳐 쓰라고 다시 요청 → 그래도 안 되면 그 칸만 대체 문장 |
| 질문 | 고른 의도·기간의 통계를 꺼내 정해진 문장으로 답 | 질문을 읽고 "무엇을, 어느 기간" 묻는지 고르기 (의도 분류, JSON 형식 강제) | "오늘·어제·덧셈"처럼 확실한 낱말이 있으면 코드가 분류를 바로잡음 |

요약 칸: overview(판 수·정답률) / kinds(잘한·어려운 유형) / hardest(오래 걸린 문제) / trend(앞 기간과 비교) / next(다음에 해 볼 것)

### 개발 환경에서 잰 결과 (EXAONE 4.0 1.2B Q4_K_M, x86 2코어)

- 질문 의도 분류: 14개 중 13개 정답 → 낱말 규칙 보정 후 14개 모두 정답, 1회 2초 안팎
- 요약: 가짜 로그 15개 기간, 73칸 중 50칸(68%)을 LLM 문장으로 채움. 나머지 23칸은 검사에서 걸려(지어낸 숫자, 근거 없는 표현, 방향 오류 등) 대체 문장으로 바뀜. 1회 14~47초
- 라즈베리 파이 4에서는 더 느리다 (아직 실측 전, #95에서 측정). 요약은 밤에 미리 만들어 두니 문제없고, 질문은 분류만 LLM이 해서 짧다.

---

## 2. 폴더 구조

```
app/llm/
├── LOG_FORMAT.md          게임 로그 형식 (게임 담당과 같이 지키는 약속)
├── README.md
├── config.example.json    설정 예시 → config.json으로 복사해서 사용
├── safe_llm/
│   ├── __main__.py        명령줄 (stats, summary, ask, nightly, serve, sample)
│   ├── config.py          설정 읽기
│   ├── logs.py            로그 파일 읽기 (깨진 줄은 건너뜀)
│   ├── stats.py           통계 계산 (숫자는 전부 여기서)
│   ├── facts.py           통계 → 사실 문장, 요약 칸(슬롯)과 칸별 검사 규칙
│   ├── llm.py             llama-server 호출 (OpenAI 호환 API, JSON 형식 강제)
│   ├── guard.py           LLM 문장 검사 (숫자, 금지어, 정리)
│   ├── report.py          요약 (칸별 생성·검사·재시도·대체)
│   ├── qa.py              질문 답하기 (의도 분류 + 정해진 답)
│   ├── api.py             HTTP JSON API
│   └── sample.py          테스트용 가짜 로그
├── web/index.html         부모용 화면 (API 서버가 / 주소로 보내 줌)
├── tests/test_safe_llm.py LLM 없이 도는 테스트
└── deploy/                systemd 서비스 파일
```

---

## 3. 라즈베리 파이에 설치

### 3-1. llama.cpp 빌드 (한 번만, 10~20분)

```bash
sudo apt install -y git cmake build-essential
mkdir -p ~/llm && cd ~/llm
git clone --depth 1 https://github.com/ggml-org/llama.cpp
cd llama.cpp
cmake -B build -DLLAMA_CURL=OFF -DGGML_NATIVE=ON
cmake --build build --config Release -j4 --target llama-server
```

### 3-2. 모델 받기 (약 0.8GB)

```bash
cd ~/llm
wget -O EXAONE-4.0-1.2B-Q4_K_M.gguf \
  https://huggingface.co/LGAI-EXAONE/EXAONE-4.0-1.2B-GGUF/resolve/main/EXAONE-4.0-1.2B-Q4_K_M.gguf
```

EXAONE 4.0 1.2B: 한국어 지원, llama.cpp 공식 지원, 비상업 라이선스(교육 목적 사용 허용).
다른 모델로 바꾸려면 llama-server의 -m만 바꾸면 된다.

### 3-3. LLM 서버 실행 확인

```bash
~/llm/llama.cpp/build/bin/llama-server -m ~/llm/EXAONE-4.0-1.2B-Q4_K_M.gguf \
  --jinja -c 4096 -t 4 --host 127.0.0.1 --port 8080
# 다른 터미널에서
curl http://127.0.0.1:8080/health        # {"status":"ok"}
```

--jinja는 필수다. 모델의 "생각 모드"를 끄는 옵션(enable_thinking)이 이걸로 전달된다.

### 3-4. safe_llm 실행

```bash
cd ~/ES-Project-safe/app/llm
cp config.example.json config.json       # log_dir, report_dir 경로 확인
sudo mkdir -p /var/lib/safe/logs /var/lib/safe/reports && sudo chown -R $USER /var/lib/safe

python3 -m safe_llm sample --days 14      # 게임 완성 전: 가짜 로그 만들기
python3 -m safe_llm stats --period week   # 통계 (LLM 없이도 됨)
python3 -m safe_llm summary --period day  # 요약 (LLM 사용)
python3 -m safe_llm ask "요즘 뺄셈은 어때?"
python3 -m safe_llm serve                 # API 서버 (0.0.0.0:8000)
```

### 3-5. 부팅 시 자동 실행

```bash
sudo cp deploy/*.service deploy/*.timer /etc/systemd/system/   # 파일 안의 경로·사용자 확인
sudo systemctl daemon-reload
sudo systemctl enable --now llama-server safe-llm safe-llm-nightly.timer
```

LLM 서버는 Nice=10으로 우선순위를 낮춰서, LLM이 CPU를 써도 게임 입력·매트릭스 표시가 끊기지 않게 한다.

---

## 4. JSON API

주소: http://파이IP:8000 (같은 Wi-Fi). 모든 응답은 UTF-8 JSON, 다른 주소의 웹·앱에서도 부를 수 있게 CORS 허용.

| 요청 | 하는 일 | 속도 |
|---|---|---|
| GET /api/health | 서버·LLM 상태 | 빠름 |
| GET /api/logs?date=2026-12-08 | 그날 원본 기록 (표) | 빠름 |
| GET /api/stats?period=day 또는 week&date=… | 통계 (그래프) | 빠름 |
| GET /api/summary?period=day 또는 week&date=… | 요약 문장. 밤에 저장해 둔 것을 먼저 돌려주고, refresh=1이면 새로 생성 | 저장본은 빠름, 새로 만들면 느림 |
| POST /api/ask {"question": "...", "date": "선택"} | 질문 답하기 | 보통 |

date를 빼면 오늘. 오류는 {"error": "..."}와 400·404·500.

### 응답 예시 (요약, 일부)

```json
{
  "type": "summary",
  "period": {"from": "2026-12-02", "to": "2026-12-08", "days": 7, "type": "week"},
  "text": "이번 주에는 8판을 풀며 금고를 6번 열었고, 28문제 중 61%를 한 번에 맞혔습니다. ...",
  "source": "llm",
  "slots": [
    {"key": "overview", "fact": "8판을 해서 금고를 6번 열었다. ...", "text": "이번 주에는 ...", "source": "llm", "problems": []},
    {"key": "trend", "fact": "지난 7일보다 한 번에 맞힌 비율이 16%p 올랐다.", "text": "...", "source": "llm", "problems": []}
  ],
  "llm": {"attempts": 2, "elapsed_sec": 15.9, "error": null},
  "stats": {"sessions": 8, "opened": 6, "questions": 28, "first_try_rate": 61, "by_kind": {...}, "daily": [...]}
}
```

- source: llm(모든 칸이 LLM 문장) / mixed(일부 칸은 대체 문장) / template(전부 대체 문장)
- slots: 칸별로 LLM 입력(fact), 최종 문장(text), 검사 실패 이유(problems). 발표 때 "LLM 출력을 이렇게 검증한다"를 보여 주기 좋다.
- stats.daily: 날짜별 판 수·정답률·풀이 시간 → 그래프에 바로 사용

### 응답 예시 (질문)

```json
{
  "type": "answer",
  "question": "요즘 뺄셈은 어때?",
  "answer": "최근 7일 동안 뺄셈은 10문제를 풀어서 50%를 한 번에 맞혔어요. 한 문제에 평균 14.4초가 걸렸어요.",
  "intent": {"intent": "kind", "period": "이번주", "kind": "sub", "when": "최근 7일 동안"},
  "understood_by": "llm",
  "llm": {"elapsed_sec": 2.0, "error": null, "corrected": []},
  "stats": {...}
}
```

답할 수 있는 질문: 간식 횟수, 판 수·푼 양, 정답률, 풀이 시간, 잘하는 유형, 어려운 유형, 특정 유형(덧셈·뺄셈·수열), 어려웠던 문제, 변화(전보다 나아졌는지), 시간대.
기간: 오늘, 어제, 최근 7일. 기록에 없는 것(색깔, 기분 등)은 "알 수 없어요"로 답한다.

### 다른 프로그램에서 부르기

```javascript
// 웹·앱 (JavaScript)
const r = await fetch("http://192.168.0.20:8000/api/ask", {
  method: "POST", headers: {"Content-Type": "application/json"},
  body: JSON.stringify({question: "오늘 간식 몇 번 먹었어?"})
});
console.log((await r.json()).answer);
```

```bash
# PC 터미널
curl "http://192.168.0.20:8000/api/summary?period=week"
```

---

## 5. 부모용 화면 (web/index.html)

휴대폰이나 PC 브라우저에서 http://파이IP:8000 을 연다. 파이 주소는 파이에서 hostname -I 로 확인.

| 영역 | 내용 | 쓰는 API |
|---|---|---|
| 7세그 패널 | 간식 횟수, 한 번에 맞힌 비율, 평균 풀이 시간 (금고의 7세그와 같은 모양) | /api/stats |
| 금고가 정리한 하루 / 7일 | LLM 요약 문장 + 문장 출처 | /api/summary |
| 날마다 한 번에 맞힌 비율 | 7일 막대그래프, 초록 점 = 간식 1번 | /api/stats?period=week |
| 문제 종류별 | 거리 LED처럼 8칸 점으로 비율 표시 | /api/stats |
| 오래 걸린 문제 | 시도 수, 걸린 시간 | /api/stats |
| 물어보기 | 자유 질문 + 자주 묻는 질문 버튼 | /api/ask |
| 이날 푼 문제 전체 보기 | 원본 기록 표 | /api/logs |

- 날짜는 화살표로, 기간은 하루 / 최근 7일로 바꾼다.
- 연결이 안 되면 주소 입력칸이 나온다. PC에서 파일로 열 때는 index.html?api=http://파이IP:8000 처럼 주소를 붙여도 된다.
- 하나의 HTML 파일이라, 나중에 앱(WebView)으로 감싸거나 다른 웹 서버에 올려도 그대로 쓸 수 있다.

## 6. 게임과 연결

게임(C)은 LOG_FORMAT.md 형식대로 로그 파일에 한 줄씩 덧붙이기만 하면 된다. 게임은 LLM을 직접 부르지 않는다.
그래서 LLM이 느리거나 꺼져 있어도 게임에는 영향이 없다.

---

## 7. 테스트

```bash
cd app/llm
python3 -m unittest discover -s tests -v     # LLM 서버 없이 16개 테스트
```

---

## 8. 바꾸고 싶을 때

| 바꿀 것 | 위치 |
|---|---|
| 모델 | llama-server -m 경로, config.json의 llm_model |
| 요약 말투·예시 | report.py의 SYSTEM, EXAMPLE_IN, EXAMPLE_OUT |
| 다음에 해 볼 것 문장 | facts.py의 SUGGEST |
| 근거 없는 표현 목록 | facts.py의 JUDGE_WORDS, guard.py의 BANNED |
| 질문 종류 추가 | qa.py의 INTENTS, KEYWORDS, answer() |
| 저장 위치, 포트 | config.json |
