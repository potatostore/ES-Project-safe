"""HTTP JSON API. 휴대폰 웹, PC, 앱 어디서든 같은 Wi-Fi에서 부를 수 있다.

GET  /                                         부모용 웹 화면 (web/index.html)
GET  /api/health                              서버·LLM 상태
GET  /api/logs?date=YYYY-MM-DD                그날 원본 기록 (표 그리기용)
GET  /api/stats?period=day|week&date=...      통계 (그래프용, 빠름)
GET  /api/summary?period=day|week&date=...    요약 문장 (저장된 것 우선, refresh=1이면 새로 생성)
POST /api/ask   {"question": "...", "date": "YYYY-MM-DD"(선택)}   질문 답하기 (느림)

응답은 전부 UTF-8 JSON. 오류는 {"error": "..."}와 4xx/5xx 상태 코드.
"""

import datetime as dt
import json
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from . import __version__, llm, logs, qa, report, stats

WEB_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "web")
WEB_TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8",
             ".css": "text/css; charset=utf-8", ".svg": "image/svg+xml", ".png": "image/png",
             ".ico": "image/x-icon", ".json": "application/json"}

# 파이에서 LLM 생성을 동시에 여러 개 돌리면 전부 느려지므로 한 번에 하나씩
_llm_lock = threading.Lock()


def _date(params):
    s = params.get("date", [None])[0]
    return logs.parse_date(s) if s else dt.date.today()


def _period(params):
    p = params.get("period", ["day"])[0]
    if p not in ("day", "week"):
        raise ValueError("period는 day 또는 week")
    return p


def make_handler(cfg):
    class Handler(BaseHTTPRequestHandler):
        server_version = "safe-llm/" + __version__

        def _send(self, code, obj):
            body = json.dumps(obj, ensure_ascii=False, indent=2).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Access-Control-Allow-Origin", "*")   # 다른 주소의 웹·앱에서도 호출 가능
            self.end_headers()
            self.wfile.write(body)

        def _send_file(self, rel):
            """web 폴더 안의 파일만 보낸다 (../ 로 밖을 읽지 못하게)."""
            path = os.path.realpath(os.path.join(WEB_DIR, rel))
            if not path.startswith(os.path.realpath(WEB_DIR) + os.sep) or not os.path.isfile(path):
                self._send(404, {"error": "없는 파일"})
                return
            with open(path, "rb") as f:
                body = f.read()
            self.send_response(200)
            self.send_header("Content-Type", WEB_TYPES.get(os.path.splitext(path)[1], "application/octet-stream"))
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            self.wfile.write(body)

        def do_OPTIONS(self):
            self.send_response(204)
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
            self.send_header("Access-Control-Allow-Headers", "Content-Type")
            self.end_headers()

        def do_GET(self):
            url = urlparse(self.path)
            q = parse_qs(url.query)
            try:
                if url.path in ("/", "/index.html"):
                    self._send_file("index.html")
                elif url.path.startswith("/web/"):
                    self._send_file(url.path[len("/web/"):])
                elif url.path == "/api/health":
                    self._send(200, {"ok": True, "version": __version__, "llm": llm.health(cfg),
                                     "log_dir": cfg["log_dir"]})
                elif url.path == "/api/logs":
                    day = _date(q)
                    recs = logs.read_day(cfg["log_dir"], day)
                    for r in recs:
                        r.pop("_date", None)
                    self._send(200, {"type": "logs", "date": day.isoformat(), "records": recs})
                elif url.path == "/api/stats":
                    st = stats.for_period(cfg["log_dir"], _period(q), _date(q))
                    self._send(200, {"type": "stats", "stats": st})
                elif url.path == "/api/summary":
                    period, day = _period(q), _date(q)
                    refresh = q.get("refresh", ["0"])[0] == "1"
                    saved = None if refresh else report.load_saved(cfg, period, day)
                    if saved is None:
                        with _llm_lock:
                            saved = report.summarize(cfg, period, day)
                    self._send(200, saved)
                else:
                    self._send(404, {"error": "없는 주소"})
            except ValueError as e:
                self._send(400, {"error": str(e)})
            except Exception as e:  # 서버가 죽지 않게
                self._send(500, {"error": f"{type(e).__name__}: {e}"})

        def do_POST(self):
            url = urlparse(self.path)
            try:
                if url.path != "/api/ask":
                    self._send(404, {"error": "없는 주소"})
                    return
                n = int(self.headers.get("Content-Length", 0))
                if n > 4096:
                    self._send(413, {"error": "요청이 너무 큼"})
                    return
                body = json.loads(self.rfile.read(n).decode("utf-8") or "{}")
                day = logs.parse_date(body["date"]) if body.get("date") else None
                with _llm_lock:
                    res = qa.ask(cfg, body.get("question", ""), day)
                self._send(200, res)
            except (ValueError, json.JSONDecodeError) as e:
                self._send(400, {"error": str(e)})
            except Exception as e:
                self._send(500, {"error": f"{type(e).__name__}: {e}"})

        def log_message(self, fmt, *args):
            print("[api]", self.address_string(), fmt % args, flush=True)

    return Handler


def serve(cfg):
    srv = ThreadingHTTPServer((cfg["api_host"], cfg["api_port"]), make_handler(cfg))
    print(f"[api] http://{cfg['api_host']}:{cfg['api_port']} (logs: {cfg['log_dir']}, llm: {cfg['llm_url']})",
          flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
