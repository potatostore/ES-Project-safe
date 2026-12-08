"""게임 로그(JSON Lines) 읽기. 형식은 LOG_FORMAT.md 참고."""

import datetime as dt
import json
import os

VALID_TYPES = {"session_start", "attempt", "session_end"}


def parse_date(s):
    return dt.date.fromisoformat(s)


def date_range(start, end):
    """start ~ end (둘 다 포함) 날짜 목록."""
    d = start
    while d <= end:
        yield d
        d += dt.timedelta(days=1)


def read_day(log_dir, day):
    """하루치 기록 목록. 파일이 없으면 빈 목록. 깨진 줄은 건너뛴다."""
    path = os.path.join(log_dir, day.isoformat() + ".jsonl")
    out = []
    if not os.path.isfile(path):
        return out
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                rec = json.loads(line)
            except json.JSONDecodeError:
                continue  # 게임이 쓰는 도중이거나 깨진 줄
            if isinstance(rec, dict) and rec.get("type") in VALID_TYPES and "ts" in rec:
                rec["_date"] = day.isoformat()
                out.append(rec)
    return out


def read_range(log_dir, start, end):
    out = []
    for d in date_range(start, end):
        out.extend(read_day(log_dir, d))
    return out
