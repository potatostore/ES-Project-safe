"""기간 요약 문장 (오늘 / 이번 주). 결과는 JSON으로 저장해서 앱·웹이 바로 읽는다.

흐름
1. stats   : 로그 → 숫자 (코드)
2. slots   : 숫자 → 칸별 사실 문장 + 검사 규칙 + 대체 문장 (코드, facts.slots)
3. LLM     : 칸별 사실 문장 → 부모에게 들려줄 존댓말 한 문장씩 (JSON 형식으로 강제)
4. guard   : 칸마다 숫자·필수 단어·증감 방향·금지어 검사 (코드)
5. 조립    : 통과한 칸은 LLM 문장, 실패한 칸은 대체 문장 → 한 문단
"""

import datetime as dt
import json
import os

from . import facts, guard, llm, stats

SYSTEM = (
    "너는 유아용 수학 퍼즐 간식 금고의 기록을 부모에게 알려 주는 도우미야. "
    "입력 JSON의 칸마다 사실 문장이 있어. 칸마다 그 사실을 부모에게 들려줄 존댓말 한 문장으로 다시 써서 "
    "같은 칸 이름의 JSON으로 답해.\n"
    "규칙:\n"
    "1. 그 칸의 사실과 숫자만 쓴다. 숫자, 올랐다/내려갔다 같은 방향, 문제 이름을 바꾸지 않는다.\n"
    "2. 다른 칸의 내용이나 새 숫자, 새 판단을 더하지 않는다. 계산하지 않는다.\n"
    "3. 이모지, 목록 기호를 쓰지 않는다. 아이를 평가하거나 진단하지 않는다."
)

EXAMPLE_IN = {
    "period": "오늘 (12월 1일)",
    "overview": "2판을 해서 금고를 2번 열었다. 모두 8문제를 풀었고, 그중 63%를 한 번에 맞혔다.",
    "kinds": "가장 잘한 문제는 덧셈으로, 80%를 한 번에 맞혔다. 가장 어려워한 문제는 뺄셈으로, 한 번에 맞힌 비율이 33%였다.",
    "hardest": "가장 오래 걸린 문제는 8-5 문제였고, 3번 만에 맞혔다.",
    "trend": "어제보다 한 번에 맞힌 비율이 12%p 내려갔다.",
    "next": "다음에는 손가락을 하나씩 접으며 빼기를 같이 세어 보면 좋다.",
}
EXAMPLE_OUT = {
    "overview": "오늘은 2판을 하며 금고를 2번 열었고, 8문제 중 63%를 한 번에 맞혔어요.",
    "kinds": "덧셈은 80%를 한 번에 맞힐 만큼 익숙했지만, 뺄셈은 33%로 아직 어려워했어요.",
    "hardest": "특히 8-5 문제는 3번 만에 맞혔어요.",
    "trend": "어제보다 한 번에 맞힌 비율은 12%p 내려갔어요.",
    "next": "다음에는 손가락을 하나씩 접으며 빼기를 함께 세어 보시면 좋겠어요.",
}


def _md(iso):
    _, m, d = iso.split("-")
    return f"{int(m)}월 {int(d)}일"


def _period_label(st):
    p = st["period"]
    if p["type"] == "day":
        return f"오늘 ({_md(p['from'])})"
    return f"이번 주 ({_md(p['from'])} ~ {_md(p['to'])})"


def _schema(keys):
    return {"type": "object", "additionalProperties": False, "required": keys,
            "properties": {k: {"type": "string", "maxLength": 160} for k in keys}}


def check_slot(slot, text, period_type):
    """칸 하나 검사 → (정리된 문장, 문제 목록). 문제 목록이 비어 있으면 통과."""
    text = guard.clean(text)
    _, problems = guard.check(text, set(slot["numbers"]), max_chars=160)
    for w in slot["must"]:
        if w not in text:
            problems.append(f"'{w}' 빠짐")
    have = guard.numbers(text)
    for n in slot.get("need", []):
        if n not in have:
            problems.append(f"숫자 {n} 빠짐")
    for w in slot.get("forbid", []):
        if w in text:
            problems.append(f"'{w}'(근거 없는 표현)")
    if text.startswith(("-", "*", "•")):
        problems.append("목록 기호")
    if slot["key"] != "trend" and any(w in text for w in ("어제", "지난", "전날")):
        problems.append("추세 칸이 아닌데 비교 표현")
    if period_type == "week" and "오늘" in text:
        problems.append("이번 주 요약인데 '오늘'")
    if period_type == "day" and ("이번 주" in text or "일주일" in text):
        problems.append("하루 요약인데 '이번 주'")
    d = slot["direction"]
    has_up = any(w in text for w in facts.UP_WORDS)
    has_down = any(w in text for w in facts.DOWN_WORDS)
    if d == "up" and (not has_up or has_down):
        problems.append("증가 방향이 틀림")
    if d == "down" and (not has_down or has_up):
        problems.append("감소 방향이 틀림")
    if d is None and slot["key"] != "next" and (has_up or has_down):
        problems.append("없는 증감 표현")
    return text, problems


def write_slots(cfg, st):
    """칸별 LLM 문장 생성 + 검사. 실패한 칸만 다시 요청하고, 끝까지 실패하면 대체 문장."""
    sl = facts.slots(st)
    done, last_problems = {}, {}
    meta = {"attempts": 0, "elapsed_sec": 0.0, "error": None}

    todo = list(sl)
    for _ in range(max(1, cfg["llm_retries"])):
        if not todo:
            break
        keys = [s["key"] for s in todo]
        ex_in = {"period": EXAMPLE_IN["period"], **{k: EXAMPLE_IN[k] for k in keys if k in EXAMPLE_IN}}
        ex_out = {k: EXAMPLE_OUT[k] for k in keys if k in EXAMPLE_OUT}
        req = {"period": _period_label(st), **{s["key"]: s["fact"] for s in todo}}
        msgs = [
            {"role": "system", "content": SYSTEM},
            {"role": "user", "content": json.dumps(ex_in, ensure_ascii=False)},
            {"role": "assistant", "content": json.dumps(ex_out, ensure_ascii=False)},
            {"role": "user", "content": json.dumps(req, ensure_ascii=False)},
        ]
        meta["attempts"] += 1
        try:
            res = llm.chat(cfg, msgs, max_tokens=70 * len(todo) + 40, json_schema=_schema(keys))
        except llm.LLMError as e:
            meta["error"] = str(e)
            break  # 서버가 없으면 다시 해도 소용없음
        meta["elapsed_sec"] = round(meta["elapsed_sec"] + res["elapsed_sec"], 1)
        try:
            out = json.loads(res["text"])
        except json.JSONDecodeError:
            continue
        still = []
        for s in todo:
            text, problems = check_slot(s, str(out.get(s["key"], "")), st["period"]["type"])
            if problems:
                last_problems[s["key"]] = problems
                still.append(s)
            else:
                done[s["key"]] = text
        todo = still

    result = []
    for s in sl:
        ok = s["key"] in done
        result.append({"key": s["key"], "fact": s["fact"],
                       "text": done[s["key"]] if ok else s["template"],
                       "source": "llm" if ok else "template",
                       "problems": [] if ok else last_problems.get(s["key"], [])})
    return result, meta


def template(st):
    """기록이 없거나 LLM을 못 쓸 때의 고정 문장 (칸별 대체 문장을 이어 붙임)."""
    if st["sessions"] == 0:
        return ("오늘은" if st["period"]["type"] == "day" else "이번 주는") + " 게임 기록이 없어요."
    return " ".join(s["template"] for s in facts.slots(st))


def summarize(cfg, period="day", day=None, save=True):
    day = day or dt.date.today()
    st = stats.for_period(cfg["log_dir"], period, day)

    if st["sessions"] == 0:
        slot_res, meta = [], {"attempts": 0, "elapsed_sec": 0.0, "error": None}
        text, source = template(st), "template"
    else:
        slot_res, meta = write_slots(cfg, st)
        text = " ".join(s["text"] for s in slot_res)
        n_llm = sum(s["source"] == "llm" for s in slot_res)
        source = "llm" if n_llm == len(slot_res) else "mixed" if n_llm else "template"

    result = {
        "type": "summary",
        "period": st["period"],
        "generated_at": dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "text": text,
        "source": source,      # llm: 전부 LLM 문장 / mixed: 일부 칸은 대체 문장 / template: 전부 대체 문장
        "model": cfg["llm_model"] if source != "template" else None,
        "slots": slot_res,     # 칸별 사실 문장, 최종 문장, 출처, 검사 실패 이유
        "llm": meta,
        "facts": facts.lines(st),
        "stats": st,
    }
    if save:
        path = report_path(cfg, period, day)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(result, f, ensure_ascii=False, indent=2)
        os.replace(tmp, path)  # 쓰는 도중에 앱이 읽어도 깨진 파일을 보지 않게
        result["saved_to"] = path
    return result


def report_path(cfg, period, day):
    return os.path.join(cfg["report_dir"], f"summary-{period}-{day.isoformat()}.json")


def load_saved(cfg, period, day):
    path = report_path(cfg, period, day)
    if os.path.isfile(path):
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    return None
