"""부모 질문에 기록을 근거로 답하기.

작은 모델에게 기록을 주고 "알아서 답해"라고 하면 다른 기간 숫자를 섞거나, 목록을 늘어놓거나,
예시의 숫자를 베끼는 일이 잦았다 (직접 실험해서 확인함). 그래서 역할을 나눈다.

1. LLM  : 질문을 읽고 "무엇을, 어느 기간으로" 묻는지만 고른다 (의도 분류, JSON 형식 강제)
2. 코드 : 고른 의도와 기간에 맞는 통계를 꺼내 정해진 문장으로 답한다 → 숫자가 틀릴 수 없다

LLM 서버가 없으면 낱말 규칙으로 의도를 고른다.
"""

import datetime as dt
import json

from . import facts, llm, stats

KINDS = {"add": "덧셈", "sub": "뺄셈", "seq": "수열"}  # 내부 이름 → 한국어

# 의도: 내부 이름 → (모델에게 보여줄 한국어 이름, 설명). 작은 모델은 한국어 이름을 더 잘 고른다.
INTENTS = {
    "snacks": ("간식횟수", "간식을 몇 번 먹었는지, 금고를 몇 번 열었는지"),
    "sessions": ("푼양", "게임을 몇 판 했는지, 몇 문제를 풀었는지, 얼마나 오래 했는지"),
    "accuracy": ("정답률", "얼마나 잘 맞히는지, 정답률, 몇 % 맞혔는지"),
    "speed": ("풀이시간", "문제를 얼마나 빨리 푸는지, 속도, 몇 초 걸리는지"),
    "best_kind": ("잘하는종류", "어떤 종류의 문제를 제일 잘하는지"),
    "worst_kind": ("어려운종류", "어떤 종류의 문제를 제일 어려워하는지"),
    "kind": ("특정종류", "덧셈, 뺄셈, 수열 중 하나를 콕 집어 물을 때만"),
    "hardest": ("어려운문제", "어떤 문제가 오래 걸렸는지, 어떤 문제를 틀렸는지"),
    "trend": ("변화", "전보다 나아졌는지, 늘었는지 줄었는지, 비교"),
    "time": ("시간대", "하루 중 몇 시에 주로 하는지"),
    "unknown": ("모름", "기록으로 답할 수 없는 것 (색깔, 기분, 건강, 다른 아이와 비교 등)"),
}
LABEL_TO_INTENT = {v[0]: k for k, v in INTENTS.items()}
PERIODS = {"오늘": 0, "어제": 1, "이번주": None}       # None = 최근 7일
KIND_LABELS = {"덧셈": "add", "뺄셈": "sub", "수열": "seq", "없음": None}

SYSTEM = (
    "너는 유아용 수학 퍼즐 간식 금고에 대한 부모 질문을 분류하는 도우미야. "
    "질문을 읽고 의도, 기간, 종류를 JSON으로만 답해.\n"
    "의도:\n" + "\n".join(f"- {v[0]}: {v[1]}" for v in INTENTS.values()) + "\n"
    "기간: 오늘, 어제, 이번주 중 하나. 질문에 오늘·어제가 없으면 이번주.\n"
    "종류: 의도가 특정종류일 때만 덧셈, 뺄셈, 수열 중 하나. 아니면 없음."
)

EXAMPLES = [
    ("오늘 간식 몇 번 먹었어?", {"의도": "간식횟수", "기간": "오늘", "종류": "없음"}),
    ("요즘 정답률은?", {"의도": "정답률", "기간": "이번주", "종류": "없음"}),
    ("뭘 제일 어려워해?", {"의도": "어려운종류", "기간": "이번주", "종류": "없음"}),
    ("어제 뺄셈은 어땠어?", {"의도": "특정종류", "기간": "어제", "종류": "뺄셈"}),
    ("전보다 나아졌어?", {"의도": "변화", "기간": "이번주", "종류": "없음"}),
    ("우리 애 기분이 어때 보여?", {"의도": "모름", "기간": "이번주", "종류": "없음"}),
]

SCHEMA = {
    "type": "object", "additionalProperties": False, "required": ["의도", "기간", "종류"],
    "properties": {
        "의도": {"type": "string", "enum": [v[0] for v in INTENTS.values()]},
        "기간": {"type": "string", "enum": list(PERIODS)},
        "종류": {"type": "string", "enum": list(KIND_LABELS)},
    },
}

# 낱말 규칙: LLM이 없을 때, 그리고 LLM 결과를 바로잡을 때 쓴다 (위에서부터 먼저 맞는 것)
KEYWORDS = [
    ("snacks", ["간식", "열었", "열린", "금고"]),
    ("trend", ["나아", "늘었", "좋아졌", "줄었", "비교", "전보다", "지난주"]),
    ("worst_kind", ["어려워", "못하", "약한"]),
    ("best_kind", ["잘하는", "제일 잘", "강한"]),
    ("hardest", ["오래 걸", "어려웠던 문제", "틀린 문제", "틀렸"]),
    ("speed", ["빨리", "속도", "몇 초"]),
    ("time", ["언제", "시간대", "몇 시"]),
    ("accuracy", ["정답률", "맞혀", "맞추", "맞히", "몇 %", "몇 퍼"]),
    ("sessions", ["몇 판", "얼마나 했", "몇 문제", "몇 번 했", "오래 했"]),
]


def _period_from_words(question):
    if "어제" in question:
        return "어제"
    if "오늘" in question:
        return "오늘"
    return None


def classify_rules(question):
    q = question.replace(" ", "")
    period = _period_from_words(question) or "이번주"
    for intent, words in KEYWORDS:
        if any(w.replace(" ", "") in q for w in words):
            return {"intent": intent, "period": period, "kind": None}
    for name, key in KIND_LABELS.items():
        if key and name in question:
            return {"intent": "kind", "period": period, "kind": key}
    return {"intent": "unknown", "period": period, "kind": None}


def classify(cfg, question):
    """반환: (분류 dict {intent, period(오늘|어제|이번주), kind}, 방법, 메타)

    LLM이 고르고, 질문에 확실한 낱말이 있으면 코드가 바로잡는다.
    (예: "어제"가 있는데 기간을 이번주로 고르면 어제로, "뺄셈"이 있는데 종류를 덧셈으로 고르면 뺄셈으로)"""
    rules = classify_rules(question)
    msgs = [{"role": "system", "content": SYSTEM}]
    for q, a in EXAMPLES:
        msgs += [{"role": "user", "content": q},
                 {"role": "assistant", "content": json.dumps(a, ensure_ascii=False)}]
    msgs.append({"role": "user", "content": question})
    try:
        res = llm.chat(cfg, msgs, max_tokens=50, temperature=0.0, json_schema=SCHEMA)
        out = json.loads(res["text"])
        cls = {"intent": LABEL_TO_INTENT[out["의도"]], "period": out["기간"],
               "kind": KIND_LABELS.get(out["종류"])}
    except (llm.LLMError, json.JSONDecodeError, KeyError, TypeError) as e:
        return rules, "rules", {"elapsed_sec": 0.0, "error": str(e)}

    fixed = []
    words_period = _period_from_words(question)
    if words_period and cls["period"] != words_period:
        cls["period"] = words_period
        fixed.append("기간")
    if not words_period and cls["period"] != "이번주":
        cls["period"] = "이번주"
        fixed.append("기간")
    named = [k for n, k in KIND_LABELS.items() if k and n in question]
    if cls["intent"] == "kind" and (not named or cls["kind"] not in named):
        if named:
            cls["kind"] = named[0]
        else:
            cls = dict(rules)
        fixed.append("종류")
    # 질문에 확실한 낱말(간식, 속도, 정답률 …)이 있으면 그 의도를 따른다.
    # LLM은 낱말 규칙이 못 잡는 돌려 말한 질문("숫자 감각이 늘고 있어?")을 맡는다.
    if rules["intent"] != "unknown" and cls["intent"] != rules["intent"]:
        cls = {**rules, "period": cls["period"]}
        fixed.append("의도")
    return cls, "llm", {"elapsed_sec": res["elapsed_sec"], "error": None, "corrected": fixed}


def answer(cls, st):
    """분류 + 통계 → 정해진 존댓말 답. 숫자는 전부 통계에서 온다."""
    when = cls.get("when") or ("오늘" if st["period"]["type"] == "day" else "최근 7일 동안")
    it = cls["intent"]
    if it == "unknown":
        return "그 내용은 금고 기록에 없어서 알 수 없어요. 판 수, 정답률, 풀이 시간, 어려워한 문제 같은 것을 물어봐 주세요."
    if st["sessions"] == 0:
        return f"{facts.eun(when)} 게임 기록이 없어요." if st["period"]["type"] == "day" else f"{when} 게임 기록이 없어요."

    kinds = {k: v for k, v in st["by_kind"].items() if v["first_try_rate"] is not None}
    if it == "snacks":
        return f"{when} 금고를 {st['opened']}번 열어서 간식을 {st['opened']}번 먹었어요. 게임은 {st['sessions']}판 했어요."
    if it == "sessions":
        return f"{when} {st['sessions']}판을 해서 {st['questions']}문제를 풀었고, 모두 {st['play_minutes']}분 동안 했어요."
    if it == "accuracy":
        return (f"{when} {st['questions']}문제 가운데 {st['first_try_rate']}%를 한 번에 맞혔어요. "
                f"한 문제에 평균 {st['avg_attempts_per_question']}번 답을 냈어요.")
    if it == "speed":
        return f"{when} 한 문제를 맞히는 데 평균 {st['avg_solve_sec']}초가 걸렸어요."
    if it in ("best_kind", "worst_kind"):
        if len(kinds) < 2:
            only = next(iter(kinds.values()))["name"] if kinds else "문제"
            return f"{when} {only} 문제만 풀어서 종류끼리 비교할 수 없어요."
        rank = lambda kv: (kv[1]["first_try_rate"], -(kv[1]["avg_solve_sec"] or 0))
        key, k = (max if it == "best_kind" else min)(kinds.items(), key=rank)
        word = "가장 잘한" if it == "best_kind" else "가장 어려워한"
        return f"{when} {word} 문제는 {facts.ro(k['name'])}, {k['questions']}문제 가운데 {k['first_try_rate']}%를 한 번에 맞혔어요."
    if it == "kind":
        k = st["by_kind"].get(cls["kind"])
        name = KINDS[cls["kind"]]
        if not k:
            return f"{when} {name} 문제는 풀지 않았어요."
        s = f"{when} {facts.eun(name)} {k['questions']}문제를 풀어서 {k['first_try_rate']}%를 한 번에 맞혔어요."
        if k["avg_solve_sec"] is not None:
            s += f" 한 문제에 평균 {k['avg_solve_sec']}초가 걸렸어요."
        return s
    if it == "hardest":
        if not st["hardest"]:
            return f"{when} 푼 문제는 모두 한 번에 맞혔어요."
        h = st["hardest"][0]
        return f"{when} 가장 오래 걸린 문제는 {h['expr']} 문제로, {h['attempts']}번 만에 {h['solve_sec']}초 걸려 맞혔어요."
    if it == "trend":
        tr = st.get("trend") or {}
        prev = ("그 전날" if cls.get("period") == "어제" else "어제") if st["period"]["type"] == "day" else "그 전 7일"
        if not tr.get("prev_sessions") or "first_try_rate_change" not in tr:
            return f"{prev} 기록이 없어서 비교할 수 없어요."
        c = tr["first_try_rate_change"]
        move = f"{c}%p 올랐어요" if c > 0 else f"{-c}%p 내려갔어요" if c < 0 else "같았어요"
        s = f"{prev}보다 한 번에 맞힌 비율이 {move}."
        if "avg_solve_sec_change" in tr:
            t = tr["avg_solve_sec_change"]
            s += (f" 풀이 시간은 평균 {-t}초 빨라졌어요." if t < 0 else
                  f" 풀이 시간은 평균 {t}초 늘었어요." if t > 0 else " 풀이 시간은 비슷했어요.")
        return s
    if it == "time":
        return f"{when} 가장 많이 한 시간대는 {st['busiest_hour']}시예요."
    return "그 내용은 금고 기록에 없어서 알 수 없어요."


def ask(cfg, question, day=None):
    question = (question or "").strip()
    if not question:
        raise ValueError("질문이 비어 있음")
    question = question[:200]
    day = day or dt.date.today()

    cls, method, meta = classify(cfg, question)
    back = PERIODS[cls["period"]]
    if back is None:
        st = stats.for_period(cfg["log_dir"], "week", day)
        cls["when"] = "최근 7일 동안"
    else:
        st = stats.for_period(cfg["log_dir"], "day", day - dt.timedelta(days=back))
        cls["when"] = cls["period"]
    return {
        "type": "answer",
        "question": question,
        "answer": answer(cls, st),
        "intent": cls,              # LLM(또는 규칙)이 이해한 질문: 무엇을, 어느 기간으로
        "understood_by": method,    # llm 또는 rules
        "generated_at": dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "model": cfg["llm_model"] if method == "llm" else None,
        "llm": meta,
        "stats": st,                # 앱이 그래프 등을 같이 그릴 수 있게
    }
