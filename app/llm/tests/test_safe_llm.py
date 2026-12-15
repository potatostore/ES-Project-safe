"""LLM 서버 없이 돌아가는 테스트. app/llm 폴더에서: python3 -m unittest discover -s tests -v"""

import datetime as dt
import json
import os
import shutil
import sys
import tempfile
import threading
import unittest
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from safe_llm import api, config, facts, guard, qa, report, stats  # noqa: E402

DAY = dt.date(2026, 12, 8)
EXAMPLE = [
    {"v": 1, "type": "session_start", "ts": "2026-12-08T18:40:02+09:00", "session": 37, "difficulty": "EASY"},
    {"v": 1, "type": "attempt", "ts": "2026-12-08T18:40:10+09:00", "session": 37, "q": 1, "kind": "add",
     "expr": "3+4", "answer": 7, "guess": 7, "dist": 0, "correct": True, "elapsed_ms": 7400},
    {"v": 1, "type": "attempt", "ts": "2026-12-08T18:40:21+09:00", "session": 37, "q": 2, "kind": "sub",
     "expr": "7-3", "answer": 4, "guess": 5, "dist": 1, "correct": False, "elapsed_ms": 9100},
    {"v": 1, "type": "attempt", "ts": "2026-12-08T18:40:27+09:00", "session": 37, "q": 2, "kind": "sub",
     "expr": "7-3", "answer": 4, "guess": 4, "dist": 0, "correct": True, "elapsed_ms": 15300},
    {"v": 1, "type": "attempt", "ts": "2026-12-08T18:40:35+09:00", "session": 37, "q": 3, "kind": "add",
     "expr": "2+6", "answer": 8, "guess": 8, "dist": 0, "correct": True, "elapsed_ms": 6800},
    {"v": 1, "type": "attempt", "ts": "2026-12-08T18:40:44+09:00", "session": 37, "q": 4, "kind": "add",
     "expr": "5+1", "answer": 6, "guess": 6, "dist": 0, "correct": True, "elapsed_ms": 8200},
    {"v": 1, "type": "session_end", "ts": "2026-12-08T18:40:46+09:00", "session": 37, "opened": True,
     "reason": "solved"},
]


class Base(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.cfg = config.load(os.path.join(self.dir, "none.json"))
        self.cfg.update(log_dir=os.path.join(self.dir, "logs"), report_dir=os.path.join(self.dir, "reports"),
                        llm_url="http://127.0.0.1:9", llm_timeout_sec=2)  # 9번 포트: LLM 없음
        os.makedirs(self.cfg["log_dir"])
        with open(os.path.join(self.cfg["log_dir"], "2026-12-08.jsonl"), "w", encoding="utf-8") as f:
            for r in EXAMPLE:
                f.write(json.dumps(r) + "\n")
            f.write('{"v":1,"type":"attempt","ts":"2026-12-08T18:41')  # 쓰다 만 줄 → 무시돼야 함

    def tearDown(self):
        shutil.rmtree(self.dir)


class StatsTest(Base):
    def test_day(self):
        st = stats.for_period(self.cfg["log_dir"], "day", DAY)
        self.assertEqual(st["sessions"], 1)
        self.assertEqual(st["opened"], 1)
        self.assertEqual(st["questions"], 4)
        self.assertEqual(st["attempts"], 5)
        self.assertEqual(st["first_try_rate"], 75)          # 4문제 중 3개 한 번에
        self.assertEqual(st["avg_solve_sec"], 9.4)          # (7.4+15.3+6.8+8.2)/4
        self.assertEqual(st["near_miss_rate"], 100)         # 틀린 1번이 1 차이
        self.assertEqual(st["by_kind"]["sub"]["first_try_rate"], 0)
        self.assertEqual(st["hardest"][0]["expr"], "7-3")
        self.assertEqual(st["hardest"][0]["attempts"], 2)
        self.assertEqual(st["busiest_hour"], 18)

    def test_week_has_7_daily_rows(self):
        st = stats.for_period(self.cfg["log_dir"], "week", DAY)
        self.assertEqual(len(st["daily"]), 7)
        self.assertEqual(st["daily"][-1]["questions"], 4)
        self.assertEqual(st["daily"][0]["questions"], 0)

    def test_empty_day(self):
        st = stats.for_period(self.cfg["log_dir"], "day", DAY - dt.timedelta(days=1))
        self.assertEqual(st["sessions"], 0)
        self.assertIsNone(st["first_try_rate"])


class GuardTest(unittest.TestCase):
    FACTS = "- 기간: 2026-12-08 하루\n- 한 번에 맞힌 비율: 75%\n- 평균 9.4초\n- 비교: +10%p, -1.5초"

    def test_ok(self):
        ok, p = guard.check("12월 8일에는 75%를 맞혔고 평균 9.4초, 10%p 늘었어요.",
                            guard.allowed_numbers(self.FACTS))
        self.assertTrue(ok, p)

    def test_made_up_number(self):
        ok, p = guard.check("80%를 맞혔어요.", guard.allowed_numbers(self.FACTS))
        self.assertFalse(ok)
        self.assertIn("80", p[0])

    def test_clean_think(self):
        self.assertEqual(guard.clean("<think>음...</think>\n**좋아요**"), "좋아요")

    def test_banned(self):
        ok, _ = guard.check("뺄셈을 못해요.", set())
        self.assertFalse(ok)


class FallbackTest(Base):
    def test_summary_template_when_llm_down(self):
        res = report.summarize(self.cfg, "day", DAY)
        self.assertEqual(res["source"], "template")
        self.assertIn("1판", res["text"])
        self.assertIn("75%", res["text"])
        self.assertTrue(os.path.isfile(res["saved_to"]))
        self.assertEqual(report.load_saved(self.cfg, "day", DAY)["text"], res["text"])

    def test_template_numbers_pass_guard(self):
        st = stats.for_period(self.cfg["log_dir"], "week", DAY)
        ok, p = guard.check(report.template(st), guard.allowed_numbers(facts.text(st)))
        self.assertTrue(ok, p)

    def test_ask_without_llm_uses_rules(self):
        res = qa.ask(self.cfg, "오늘 간식 몇 번 먹었어?", DAY)
        self.assertEqual(res["understood_by"], "rules")
        self.assertEqual(res["intent"]["intent"], "snacks")
        self.assertIn("1번", res["answer"])

    def test_rules(self):
        self.assertEqual(qa.classify_rules("요즘 뺄셈은 어때?")["kind"], "sub")
        self.assertEqual(qa.classify_rules("어제 몇 문제 풀었어?")["period"], "어제")
        self.assertEqual(qa.classify_rules("문제 푸는 속도는?")["intent"], "speed")
        self.assertEqual(qa.classify_rules("좋아하는 색깔은?")["intent"], "unknown")

    def test_answers_use_stats(self):
        st = stats.for_period(self.cfg["log_dir"], "day", DAY)
        a = qa.answer({"intent": "hardest", "kind": None, "when": "오늘"}, st)
        self.assertIn("7-3", a)
        a = qa.answer({"intent": "kind", "kind": "sub", "when": "오늘"}, st)
        self.assertIn("뺄셈은 1문제", a)


class SlotTest(Base):
    def test_slot_checks(self):
        st = stats.for_period(self.cfg["log_dir"], "day", DAY)
        sl = {s["key"]: s for s in facts.slots(st)}
        ok = report.check_slot(sl["overview"], "오늘은 1판을 해서 금고를 1번 열었고, 4문제 중 75%를 한 번에 맞혔어요.", "day")
        self.assertEqual(ok[1], [])
        bad = report.check_slot(sl["overview"], "오늘은 1판을 했고 4문제 중 3문제를 맞혔어요.", "day")
        self.assertTrue(any("숫자" in p for p in bad[1]))
        bad = report.check_slot(sl["hardest"], "가장 오래 걸린 문제는 3번만 시도했어요.", "day")
        self.assertTrue(any("7-3" in p for p in bad[1]))


class ApiTest(Base):
    def setUp(self):
        super().setUp()
        self.cfg.update(api_host="127.0.0.1", api_port=0)
        self.srv = api.ThreadingHTTPServer(("127.0.0.1", 0), api.make_handler(self.cfg))
        self.base = f"http://127.0.0.1:{self.srv.server_address[1]}"
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def tearDown(self):
        self.srv.shutdown()
        self.srv.server_close()
        super().tearDown()

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=10) as r:
            return r.status, json.loads(r.read())

    def test_endpoints(self):
        self.assertEqual(self.get("/api/health")[1]["llm"], False)
        self.assertEqual(len(self.get("/api/logs?date=2026-12-08")[1]["records"]), 7)
        self.assertEqual(self.get("/api/stats?period=week&date=2026-12-08")[1]["stats"]["questions"], 4)
        self.assertEqual(self.get("/api/summary?date=2026-12-08")[1]["source"], "template")
        self.assertEqual(self.get("/api/summary?period=week&date=2026-12-08")[1]["period"]["type"], "week")
        req = urllib.request.Request(self.base + "/api/ask", method="POST",
                                     data=json.dumps({"question": "몇 판?", "date": "2026-12-08"}).encode(),
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=10) as r:
            self.assertEqual(json.loads(r.read())["type"], "answer")

    def test_web_page(self):
        with urllib.request.urlopen(self.base + "/", timeout=10) as r:
            self.assertIn("text/html", r.headers["Content-Type"])
            self.assertIn("간식 금고 기록", r.read().decode("utf-8"))
        with self.assertRaises(urllib.error.HTTPError) as cm:   # web 폴더 밖은 못 읽음
            urllib.request.urlopen(self.base + "/web/../safe_llm/api.py", timeout=10)
        self.assertEqual(cm.exception.code, 404)

    def test_errors(self):
        for path, code in (("/api/nope", 404), ("/api/stats?period=month", 400)):
            with self.assertRaises(urllib.error.HTTPError) as cm:
                self.get(path)
            self.assertEqual(cm.exception.code, code)


if __name__ == "__main__":
    unittest.main()
