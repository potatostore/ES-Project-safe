"""명령줄 사용법 (app/llm 폴더에서):

  python3 -m safe_llm stats   [--period day|week] [--date YYYY-MM-DD]
  python3 -m safe_llm summary [--period day|week] [--date YYYY-MM-DD] [--no-save]
  python3 -m safe_llm ask "어제 뭘 제일 많이 틀렸어?" [--date YYYY-MM-DD]
  python3 -m safe_llm nightly [--date YYYY-MM-DD]     하루 + 7일 요약을 만들어 저장 (매일 밤 타이머용)
  python3 -m safe_llm serve                           JSON API 서버 실행
  python3 -m safe_llm sample  [--days 14] [--date YYYY-MM-DD] [--out 폴더]   테스트용 가짜 로그

출력은 전부 JSON (표준 출력). --config로 설정 파일 지정.
"""

import argparse
import datetime as dt
import json
import sys

from . import api, config, logs, qa, report, sample, stats


def _print(obj):
    json.dump(obj, sys.stdout, ensure_ascii=False, indent=2)
    sys.stdout.write("\n")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="safe_llm", description="금고 기록 통계·요약·질문 답하기")
    ap.add_argument("--config", help="config.json 경로")
    sub = ap.add_subparsers(dest="cmd", required=True)

    def add_common(p, period=True):
        p.add_argument("--date", help="기준 날짜 YYYY-MM-DD (기본: 오늘)")
        if period:
            p.add_argument("--period", choices=["day", "week"], default="day")

    add_common(sub.add_parser("stats", help="통계"))
    p = sub.add_parser("summary", help="요약 문장")
    add_common(p)
    p.add_argument("--no-save", action="store_true")
    p = sub.add_parser("ask", help="질문 답하기")
    p.add_argument("question")
    add_common(p, period=False)
    add_common(sub.add_parser("nightly", help="하루 + 7일 요약 저장"), period=False)
    sub.add_parser("serve", help="JSON API 서버")
    p = sub.add_parser("sample", help="가짜 로그 만들기")
    add_common(p, period=False)
    p.add_argument("--days", type=int, default=14)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--out", help="저장 폴더 (기본: 설정의 log_dir)")

    a = ap.parse_args(argv)
    cfg = config.load(a.config)
    day = logs.parse_date(a.date) if getattr(a, "date", None) else dt.date.today()

    if a.cmd == "stats":
        _print(stats.for_period(cfg["log_dir"], a.period, day))
    elif a.cmd == "summary":
        _print(report.summarize(cfg, a.period, day, save=not a.no_save))
    elif a.cmd == "ask":
        _print(qa.ask(cfg, a.question, day))
    elif a.cmd == "nightly":
        _print([report.summarize(cfg, "day", day), report.summarize(cfg, "week", day)])
    elif a.cmd == "serve":
        api.serve(cfg)
    elif a.cmd == "sample":
        files = sample.make(a.out or cfg["log_dir"], day, a.days, a.seed)
        _print({"written": files})


if __name__ == "__main__":
    main()
