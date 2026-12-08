"""LLM이 쓴 문장 검사.

1. 생각 과정(<think>...</think>) 같은 군더더기 제거
2. 문장에 나온 숫자가 모두 사실 목록(facts)에 있는 숫자인지 확인 → 숫자를 지어내지 못하게
3. 길이, 한국어 여부, 쓰면 안 되는 표현 확인
"""

import re

_NUM = re.compile(r"\d+(?:\.\d+)?")
_THINK = re.compile(r"<think>.*?</think>", re.S)

# 아이를 깎아내리거나 진단처럼 들리는 표현
BANNED = ["바보", "멍청", "못해요", "못한다", "느린 아이", "장애", "부진", "문제아", "걱정됩니다"]


def _norm(n):
    """'75.0' → '75', '7.50' → '7.5'"""
    if "." in n:
        n = n.rstrip("0").rstrip(".")
    return n


def numbers(text):
    return {_norm(m) for m in _NUM.findall(text)}


def allowed_numbers(fact_text, extra=()):
    allowed = numbers(fact_text)
    # 날짜 2026-12-08 → "12월 8일"처럼 쓸 수 있게 월·일을 앞자리 0 없이 추가
    for y, m, d in re.findall(r"(\d{4})-(\d{2})-(\d{2})", fact_text):
        allowed |= {str(int(m)), str(int(d))}
    # +10%p, -1.5초처럼 부호가 붙은 변화량은 절댓값도 허용
    allowed |= {n.lstrip("+-") for n in allowed}
    allowed |= {str(x) for x in extra}
    return allowed


_EMOJI = re.compile("[\U0001F000-\U0001FAFF\u2600-\u27BF\uFE0F]")


def clean(text):
    text = _THINK.sub("", text or "")
    text = text.replace("</think>", "").replace("<think>", "")
    text = re.sub(r"\*\*|__|#+ ", "", text)       # 마크다운 강조 제거
    text = _EMOJI.sub("", text)                     # 이모지 제거
    text = re.sub(r"\s*\n+\s*", " ", text)          # 여러 문단 → 한 문단
    return re.sub(r" {2,}", " ", text).strip()


def check(text, allowed, max_chars=400, forbidden=()):
    """(통과 여부, 실패 이유 목록)"""
    problems = []
    if not text:
        problems.append("빈 문장")
        return False, problems
    if len(text) > max_chars:
        problems.append(f"너무 김 ({len(text)}자)")
    if not re.search(r"[가-힣]", text):
        problems.append("한국어 아님")
    bad = sorted(numbers(text) - allowed)
    if bad:
        problems.append("기록에 없는 숫자: " + ", ".join(bad))
    for w in list(BANNED) + list(forbidden):
        if w in text:
            problems.append("쓰면 안 되는 표현: " + w)
    return not problems, problems
