"""통계 dict → LLM에 넘길 짧은 한국어 사실 목록.

파이에서는 프롬프트를 읽는 데도 시간이 걸리므로 필요한 것만 짧게 쓴다.
여기 나온 숫자만 LLM 문장에 쓸 수 있다 (guard.py가 검사).
"""


def _period_text(p):
    if p["from"] == p["to"]:
        return f"{p['from']} 하루"
    return f"{p['from']} ~ {p['to']} ({p['days']}일)"


def _signed(x, unit):
    return f"{x:+g}{unit}"


def lines(st):
    """사실 목록 (문자열 리스트)."""
    out = [f"기간: {_period_text(st['period'])}"]
    if st["sessions"] == 0:
        out.append("기록: 이 기간에는 게임 기록이 없음")
        return out

    out.append(f"게임 판 수: {st['sessions']}판, 금고 열림(간식) {st['opened']}번")
    out.append(f"푼 문제: {st['questions']}문제, 답을 낸 횟수 {st['attempts']}번")
    if st["first_try_rate"] is not None:
        out.append(f"한 번에 맞힌 비율: {st['first_try_rate']}%")
    if st["avg_solve_sec"] is not None:
        out.append(f"문제당 평균 풀이 시간: {st['avg_solve_sec']}초")
    if st["near_miss_rate"] is not None:
        out.append(f"틀린 답 가운데 정답과 1 차이였던 비율: {st['near_miss_rate']}%")

    for kind in ("add", "sub", "seq"):
        k = st["by_kind"].get(kind)
        if not k:
            continue
        s = f"{k['name']}: {k['questions']}문제, 한 번에 맞힘 {k['first_try_rate']}%"
        if k["avg_solve_sec"] is not None:
            s += f", 평균 {k['avg_solve_sec']}초"
        out.append(s)

    for h in st["hardest"]:
        s = f"어려웠던 문제: {h['expr']} ({h['name']}), {h['attempts']}번 만에 맞힘"
        if h["solve_sec"] is not None:
            s += f", {h['solve_sec']}초"
        out.append(s)

    if st.get("busiest_hour") is not None:
        out.append(f"가장 많이 한 시간대: {st['busiest_hour']}시")

    tr = st.get("trend") or {}
    if tr.get("prev_sessions"):
        parts = []
        if "first_try_rate_change" in tr:
            parts.append("한 번에 맞힌 비율 " + _signed(tr["first_try_rate_change"], "%p"))
        if "avg_solve_sec_change" in tr:
            parts.append("평균 풀이 시간 " + _signed(tr["avg_solve_sec_change"], "초"))
        if parts:
            out.append("바로 앞 같은 기간과 비교: " + ", ".join(parts))
    return out


def text(st):
    return "\n".join("- " + l for l in lines(st))


# ---------------------------------------------------------------------------
# 요약용 슬롯
#
# 작은 모델(1B급)에게 숫자 목록을 통째로 주면 "올랐다/내렸다", "덧셈/뺄셈",
# "문제/추세"를 자주 섞는다 (직접 실험해서 확인함).
# 그래서 요약을 슬롯(문장 칸) 몇 개로 나누고, 칸마다
#   fact     : 코드가 판단해서 만든 사실 문장 (LLM 입력)
#   numbers  : 이 칸에 쓸 수 있는 숫자
#   must     : 반드시 들어가야 하는 말 (예: 덧셈, 5-2)
#   direction: 늘었는지/줄었는지 (추세 칸만)
#   template : LLM이 틀렸을 때 대신 쓸 존댓말 문장
# 을 정해 둔다. LLM은 칸마다 한 문장씩 다시 쓰고, 코드가 칸마다 따로 검사한다.
# ---------------------------------------------------------------------------

SUGGEST = {
    "add": ("다음에는 사탕이나 블록을 더해 보는 놀이를 같이 해 보면 좋다.",
            "다음에는 사탕이나 블록을 더해 보는 놀이를 같이 해 보시면 좋겠어요."),
    "sub": ("다음에는 손가락을 하나씩 접으며 빼기를 같이 세어 보면 좋다.",
            "다음에는 손가락을 하나씩 접으며 빼기를 같이 세어 보시면 좋겠어요."),
    "seq": ("다음에는 계단 오르기처럼 일정하게 늘어나는 수를 같이 말해 보면 좋다.",
            "다음에는 계단 오르기처럼 일정하게 늘어나는 수를 같이 말해 보시면 좋겠어요."),
}

KIND_NAMES_ALL = ["덧셈", "뺄셈", "수열"]

UP_WORDS = ("올랐", "오르", "늘었", "늘어", "높아", "좋아졌", "나아졌", "상승", "향상")
DOWN_WORDS = ("내려", "내렸", "줄었", "줄어", "낮아", "떨어", "하락", "감소")


def _has_batchim(word):
    ch = word.strip()[-1]
    if "가" <= ch <= "힣":
        return (ord(ch) - 0xAC00) % 28
    return 0


def ro(word):
    """덧셈으로 / 수열로 (받침 없거나 ㄹ 받침이면 '로')"""
    return word + ("로" if _has_batchim(word) in (0, 8) else "으로")


def eun(word):
    """덧셈은 / 수열은 / 뺄셈은 (받침 있으면 '은', 없으면 '는')"""
    return word + ("은" if _has_batchim(word) else "는")


def _date_numbers(st):
    """기간의 월·일 (예: 12월 2일 ~ 12월 8일 → 12, 2, 8). 요약에서 날짜를 말해도 되게."""
    out = []
    for iso in (st["period"]["from"], st["period"]["to"]):
        _, m, d = iso.split("-")
        out += [int(m), int(d)]
    return out


# 작은 모델이 자주 덧붙이는 근거 없는 판단·뉘앙스 (실험에서 나온 것들)
JUDGE_WORDS = ["잘 수행", "비교적", "전체적", "완벽", "다른 문제", "번만", "연속", "다른 유형", "다른 연산",
               "편이", "도전", "여전히", "잘하겠"]

# 제안 칸: 반드시 들어갈 말 / 다른 유형 이름이 나오면 안 됨
SUGGEST_RULE = {
    "add": (["더"], ["뺄셈", "빼기", "수열"]),
    "sub": (["빼"], ["덧셈", "더하", "수열"]),
    "seq": (["수"], ["덧셈", "뺄셈", "빼기"]),
}


def _slot(key, fact, numbers, template, must=(), direction=None, forbid=(), need=()):
    """numbers: 써도 되는 숫자 / need: 빠지면 안 되는 숫자 (핵심 수치가 사라지는 것 방지)"""
    return {"key": key, "fact": fact, "numbers": [str(n) for n in numbers], "need": [str(n) for n in need],
            "must": list(must), "forbid": list(forbid), "direction": direction, "template": template}


def slots(st):
    """요약 슬롯 목록. 기록이 없으면 빈 목록."""
    if st["sessions"] == 0:
        return []
    day = st["period"]["type"] == "day"
    topic = "오늘은" if day else "이번 주는"
    out = []

    # 1. 전체: 판 수, 열림, 문제 수, 한 번에 맞힌 비율
    if st["first_try_rate"] is not None:
        out.append(_slot(
            "overview",
            f"{st['sessions']}판을 해서 금고를 {st['opened']}번 열었다. "
            f"모두 {st['questions']}문제를 풀었고, 그중 {st['first_try_rate']}%를 한 번에 맞혔다.",
            [st["sessions"], st["opened"], st["questions"], st["first_try_rate"]] + _date_numbers(st),
            f"{topic} {st['sessions']}판을 해서 금고를 {st['opened']}번 열었고, "
            f"{st['questions']}문제 가운데 {st['first_try_rate']}%를 한 번에 맞혔어요.",
            need=[st["first_try_rate"]]))

    # 2. 유형: 잘한 것 / 어려워한 것
    kinds = [(key, k) for key, k in st["by_kind"].items() if k["first_try_rate"] is not None]
    weak_key = None
    if len(kinds) == 1:
        key, k = kinds[0]
        others = [n for n in KIND_NAMES_ALL if n != k["name"]]
        out.append(_slot("kinds", f"{k['name']} 문제만 풀었다.", [],
                         f"{k['name']} 문제만 풀었어요.", must=[k["name"]], forbid=JUDGE_WORDS + others))
    elif len(kinds) > 1:
        rank = lambda kv: (kv[1]["first_try_rate"], -(kv[1]["avg_solve_sec"] or 0))
        bkey, best = max(kinds, key=rank)
        wkey, worst = min(kinds, key=rank)
        if bkey == wkey:
            out.append(_slot("kinds", "모든 유형을 비슷하게 풀었다.", [], "모든 유형을 비슷하게 풀었어요.",
                             forbid=JUDGE_WORDS))
        else:
            weak_key = wkey
            out.append(_slot(
                "kinds",
                f"가장 잘한 문제는 {ro(best['name'])}, {best['first_try_rate']}%를 한 번에 맞혔다. "
                f"가장 어려워한 문제는 {ro(worst['name'])}, 한 번에 맞힌 비율이 {worst['first_try_rate']}%였다.",
                [best["first_try_rate"], worst["first_try_rate"]],
                f"{eun(best['name'])} {best['first_try_rate']}%를 한 번에 맞혔고, "
                f"{eun(worst['name'])} {worst['first_try_rate']}%로 가장 어려워했어요.",
                must=[best["name"], worst["name"]], forbid=JUDGE_WORDS,
                need=[best["first_try_rate"], worst["first_try_rate"]]))

    # 3. 가장 오래 걸린 문제
    if st["hardest"]:
        h = st["hardest"][0]
        out.append(_slot(
            "hardest",
            f"가장 오래 걸린 문제는 {h['expr']} 문제였고, {h['attempts']}번 만에 맞혔다.",
            [h["attempts"]] + [n for n in h["expr"].replace("?", " ").replace("+", " ").replace("-", " ").split()],
            f"가장 오래 걸린 문제는 {h['expr']} 문제로, {h['attempts']}번 만에 맞혔어요.",
            must=[h["expr"].replace(" ?", "")], forbid=JUDGE_WORDS))

    # 4. 추세 (앞 기간 기록이 있을 때만)
    tr = st.get("trend") or {}
    prev = "어제" if day else "지난 7일"
    extra = [] if day else [7]
    if tr.get("prev_sessions") and "first_try_rate_change" in tr:
        c = tr["first_try_rate_change"]
        if c > 0:
            out.append(_slot("trend", f"{prev}보다 한 번에 맞힌 비율이 {c}%p 올랐다.", [c],
                             f"{prev}보다 한 번에 맞힌 비율이 {c}%p 올랐어요.", direction="up"))
            out[-1]["numbers"] += [str(x) for x in extra]
        elif c < 0:
            out.append(_slot("trend", f"{prev}보다 한 번에 맞힌 비율이 {-c}%p 내려갔다.", [-c],
                             f"{prev}보다 한 번에 맞힌 비율이 {-c}%p 내려갔어요.", direction="down"))
            out[-1]["numbers"] += [str(x) for x in extra]
        else:
            out.append(_slot("trend", f"{prev}와 한 번에 맞힌 비율이 같았다.", [],
                             f"{prev}와 한 번에 맞힌 비율이 같았어요.", direction="same"))
            out[-1]["numbers"] += [str(x) for x in extra]

    # 5. 다음에 해 볼 것: 가장 어려워한 유형 → 없으면 가장 오래 걸린 문제의 유형
    key = weak_key or (st["hardest"][0]["kind"] if st["hardest"] else next(iter(st["by_kind"]), None))
    if key in SUGGEST:
        must, forbid = SUGGEST_RULE[key]
        out.append(_slot("next", SUGGEST[key][0], [], SUGGEST[key][1], must=must, forbid=forbid))
    return out


def highlights(st):
    """슬롯의 사실 문장만 (API·디버깅용)."""
    return [s["fact"] for s in slots(st)]
