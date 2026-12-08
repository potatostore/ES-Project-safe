"""테스트용 가짜 로그 만들기. 게임이 완성되기 전에 통계·LLM·웹을 개발하기 위한 것.

아이가 날이 갈수록 조금씩 잘하게 되는 모습을 흉내 낸다 (덧셈은 쉽고, 뺄셈은 어려움).
"""

import datetime as dt
import json
import os
import random


def _problem(rng, kind):
    if kind == "add":
        t = rng.randint(2, 9)
        a = rng.randint(1, t - 1)
        return f"{a}+{t - a}", t
    if kind == "sub":
        t = rng.randint(1, 8)
        a = rng.randint(t + 1, 9)
        return f"{a}-{a - t}", t
    # seq: 등차수열, 다음 수가 1~9
    while True:
        step = rng.choice([1, 2])
        start = rng.randint(1, 9)
        seq = [start + step * i for i in range(5)]
        if seq[-1] <= 9:
            return " ".join(map(str, seq[:4])) + " ?", seq[-1]


def make(out_dir, end_day, days=14, seed=1, tz="+09:00"):
    rng = random.Random(seed)
    os.makedirs(out_dir, exist_ok=True)
    session = 1
    written = []
    for i in range(days):
        day = end_day - dt.timedelta(days=days - 1 - i)
        skill = 0.45 + 0.35 * i / max(1, days - 1)  # 0.45 → 0.80 으로 늘어남
        lines = []
        for _ in range(rng.choice([0, 1, 1, 2, 2, 3])):
            t = dt.datetime.combine(day, dt.time(rng.choice([8, 16, 17, 18, 19]), rng.randint(0, 50)))
            difficulty = "EASY" if i < days // 2 else rng.choice(["EASY", "NORMAL"])
            stamp = lambda x: x.strftime("%Y-%m-%dT%H:%M:%S") + tz
            lines.append({"v": 1, "type": "session_start", "ts": stamp(t), "session": session,
                          "difficulty": difficulty})
            gave_up = rng.random() < 0.08
            for q in range(1, 5):
                kind = "add" if difficulty == "EASY" else rng.choice(["add", "sub", "sub", "seq"])
                expr, ans = _problem(rng, kind)
                p = skill - (0.2 if kind == "sub" else 0.1 if kind == "seq" else 0)
                elapsed = 0
                while True:
                    elapsed += int(rng.uniform(4, 9 if kind == "add" else 14) * 1000)
                    correct = rng.random() < p
                    guess = ans if correct else min(9, max(1, ans + rng.choice([-2, -1, -1, 1, 1, 2])))
                    if guess == ans:
                        correct = True
                    t += dt.timedelta(milliseconds=elapsed)
                    lines.append({"v": 1, "type": "attempt", "ts": stamp(t), "session": session, "q": q,
                                  "kind": kind, "expr": expr, "answer": ans, "guess": guess,
                                  "dist": abs(guess - ans), "correct": correct, "elapsed_ms": elapsed,
                                  "input": "dial"})
                    if correct:
                        break
                    p += 0.25  # 힌트를 보고 점점 가까워짐
                if gave_up and q == 2:
                    break
            t += dt.timedelta(seconds=2)
            lines.append({"v": 1, "type": "session_end", "ts": stamp(t), "session": session,
                          "opened": not gave_up, "reason": "timeout" if gave_up else "solved"})
            session += 1
        path = os.path.join(out_dir, day.isoformat() + ".jsonl")
        with open(path, "w", encoding="utf-8") as f:
            for rec in lines:
                f.write(json.dumps(rec, ensure_ascii=False) + "\n")
        written.append(path)
    return written
