"""로그 → 통계. 숫자는 전부 여기서 계산한다 (LLM은 숫자를 만들지 않는다).

비율은 정수 퍼센트, 시간은 소수 첫째 자리 초로 반올림한다.
LLM 문장 검증(guard.py)이 이 숫자들과 비교하기 때문에 형식을 단순하게 유지한다.
"""

import datetime as dt
from collections import defaultdict

from . import logs

KIND_NAMES = {"add": "덧셈", "sub": "뺄셈", "seq": "수열"}


def _pct(num, den):
    return round(100 * num / den) if den else None


def _avg(values, ndigits=1):
    return round(sum(values) / len(values), ndigits) if values else None


def _ts(s):
    try:
        return dt.datetime.fromisoformat(s)
    except (TypeError, ValueError):
        return None


def _question_table(records):
    """(날짜, 판, 문제번호) → 그 문제의 시도 목록."""
    table = defaultdict(list)
    for r in records:
        if r.get("type") == "attempt" and "q" in r:
            table[(r["_date"], r.get("session"), r["q"])].append(r)
    return table


def _summarize_questions(qtable):
    """문제 단위 통계 (전체 + 유형별 + 어려웠던 문제)."""
    total = {"questions": 0, "solved": 0, "first_try": 0, "attempts": 0,
             "solve_sec": [], "wrong": 0, "near_miss": 0}
    kinds = defaultdict(lambda: {"questions": 0, "first_try": 0, "attempts": 0, "solve_sec": []})
    items = []

    for key, atts in qtable.items():
        atts.sort(key=lambda a: a.get("elapsed_ms", 0))
        kind = atts[0].get("kind", "unknown")
        n = len(atts)
        correct = [a for a in atts if a.get("correct")]
        wrong = [a for a in atts if not a.get("correct")]
        solved = bool(correct)
        first = bool(atts[0].get("correct"))
        solve_sec = round(correct[0].get("elapsed_ms", 0) / 1000, 1) if solved else None

        total["questions"] += 1
        total["attempts"] += n
        total["solved"] += solved
        total["first_try"] += first
        total["wrong"] += len(wrong)
        total["near_miss"] += sum(1 for a in wrong if a.get("dist") == 1)
        if solve_sec is not None:
            total["solve_sec"].append(solve_sec)

        k = kinds[kind]
        k["questions"] += 1
        k["attempts"] += n
        k["first_try"] += first
        if solve_sec is not None:
            k["solve_sec"].append(solve_sec)

        items.append({"expr": atts[0].get("expr", "?"), "kind": kind,
                      "attempts": n, "solve_sec": solve_sec})

    by_kind = {}
    for kind, k in kinds.items():
        by_kind[kind] = {
            "name": KIND_NAMES.get(kind, kind),
            "questions": k["questions"],
            "first_try_rate": _pct(k["first_try"], k["questions"]),
            "avg_attempts": _avg([k["attempts"] / k["questions"]]) if k["questions"] else None,
            "avg_solve_sec": _avg(k["solve_sec"]),
        }

    # 어려웠던 문제: 시도가 많은 순, 같으면 오래 걸린 순. 한 번에 맞힌 문제는 빼고 최대 3개
    hard = [i for i in items if i["attempts"] > 1]
    hard.sort(key=lambda i: (-i["attempts"], -(i["solve_sec"] or 0)))
    for h in hard:
        h["name"] = KIND_NAMES.get(h["kind"], h["kind"])

    return total, by_kind, hard[:3]


def _sessions(records):
    """판 단위 통계: 판 수, 열린 횟수, 플레이 시간, 시간대."""
    sess = defaultdict(lambda: {"start": None, "end": None, "last": None, "opened": False, "ended": False})
    for r in records:
        key = (r["_date"], r.get("session"))
        s = sess[key]
        t = _ts(r.get("ts"))
        if r["type"] == "session_start":
            s["start"] = t
        elif r["type"] == "session_end":
            s["end"] = t
            s["ended"] = True
            s["opened"] = bool(r.get("opened"))
        if t and (s["last"] is None or t > s["last"]):
            s["last"] = t
        if t and s["start"] is None:
            s["start"] = t

    minutes = 0.0
    hours = defaultdict(int)
    opened = 0
    for s in sess.values():
        end = s["end"] or s["last"]
        if s["start"] and end:
            minutes += max(0.0, (end - s["start"]).total_seconds() / 60)
        if s["start"]:
            hours[s["start"].hour] += 1
        opened += s["opened"]
    busiest = max(hours.items(), key=lambda kv: (kv[1], -kv[0]))[0] if hours else None
    return {"sessions": len(sess), "opened": opened, "play_minutes": round(minutes, 1),
            "busiest_hour": busiest}


def compute(records, start, end):
    """기간 [start, end]의 통계 dict."""
    qtable = _question_table(records)
    total, by_kind, hardest = _summarize_questions(qtable)
    sess = _sessions(records)

    daily = []
    by_day = defaultdict(list)
    for r in records:
        by_day[r["_date"]].append(r)
    for d in logs.date_range(start, end):
        recs = by_day.get(d.isoformat(), [])
        t, _, _ = _summarize_questions(_question_table(recs))
        s = _sessions(recs)
        daily.append({
            "date": d.isoformat(),
            "sessions": s["sessions"],
            "opened": s["opened"],
            "questions": t["questions"],
            "first_try_rate": _pct(t["first_try"], t["questions"]),
            "avg_solve_sec": _avg(t["solve_sec"]),
        })

    return {
        "period": {"from": start.isoformat(), "to": end.isoformat(),
                   "days": (end - start).days + 1},
        "sessions": sess["sessions"],
        "opened": sess["opened"],
        "play_minutes": sess["play_minutes"],
        "busiest_hour": sess["busiest_hour"],
        "questions": total["questions"],
        "solved": total["solved"],
        "attempts": total["attempts"],
        "first_try_rate": _pct(total["first_try"], total["questions"]),
        "attempt_accuracy": _pct(total["attempts"] - total["wrong"], total["attempts"]),
        "avg_attempts_per_question": _avg([total["attempts"] / total["questions"]]) if total["questions"] else None,
        "avg_solve_sec": _avg(total["solve_sec"]),
        "near_miss_rate": _pct(total["near_miss"], total["wrong"]),
        "by_kind": by_kind,
        "hardest": hardest,
        "daily": daily,
    }


def period_bounds(period, day):
    """period: 'day' → 그날 하루, 'week' → 그날까지 7일."""
    if period == "day":
        return day, day
    if period == "week":
        return day - dt.timedelta(days=6), day
    raise ValueError("period는 day 또는 week")


def for_period(log_dir, period, day, with_trend=True):
    """기간 통계 + 바로 앞 같은 길이 기간과의 비교(trend)."""
    start, end = period_bounds(period, day)
    st = compute(logs.read_range(log_dir, start, end), start, end)
    st["period"]["type"] = period
    if with_trend:
        span = (end - start).days + 1
        pstart, pend = start - dt.timedelta(days=span), start - dt.timedelta(days=1)
        prev = compute(logs.read_range(log_dir, pstart, pend), pstart, pend)
        trend = {"prev_from": pstart.isoformat(), "prev_to": pend.isoformat(),
                 "prev_sessions": prev["sessions"]}
        if prev["first_try_rate"] is not None and st["first_try_rate"] is not None:
            trend["first_try_rate_change"] = st["first_try_rate"] - prev["first_try_rate"]
        if prev["avg_solve_sec"] is not None and st["avg_solve_sec"] is not None:
            trend["avg_solve_sec_change"] = round(st["avg_solve_sec"] - prev["avg_solve_sec"], 1)
        st["trend"] = trend
    return st
