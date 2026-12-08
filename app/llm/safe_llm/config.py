"""설정 읽기.

우선순위: 기본값 < config.json < 환경 변수
- config.json 위치: 환경 변수 SAFE_LLM_CONFIG, 없으면 현재 폴더의 config.json
- 환경 변수 이름: SAFE_LLM_ + 대문자 키 (예: SAFE_LLM_LOG_DIR, SAFE_LLM_LLM_URL)
"""

import json
import os

DEFAULTS = {
    "log_dir": "/var/lib/safe/logs",        # 게임이 YYYY-MM-DD.jsonl을 쓰는 곳
    "report_dir": "/var/lib/safe/reports",  # 요약 결과(JSON)를 저장하는 곳
    "llm_url": "http://127.0.0.1:8080",     # llama-server 주소
    "llm_model": "exaone-4.0-1.2b",         # API에 넘기는 모델 이름 (llama-server는 무시해도 됨)
    "llm_timeout_sec": 180,                 # 파이에서는 생성이 느리므로 넉넉하게
    "llm_max_tokens": 200,
    "llm_temperature": 0.2,
    "llm_retries": 3,                       # 검증 실패 시 고쳐 쓰기를 포함한 최대 생성 횟수
    "api_host": "0.0.0.0",
    "api_port": 8000,
    "child_name": "아이",                   # 문장에서 아이를 부르는 말
}

_INT_KEYS = {"llm_timeout_sec", "llm_max_tokens", "llm_retries", "api_port"}
_FLOAT_KEYS = {"llm_temperature"}


def load(path=None):
    cfg = dict(DEFAULTS)
    path = path or os.environ.get("SAFE_LLM_CONFIG") or "config.json"
    if os.path.isfile(path):
        with open(path, encoding="utf-8") as f:
            cfg.update(json.load(f))
    for key in DEFAULTS:
        env = os.environ.get("SAFE_LLM_" + key.upper())
        if env is None:
            continue
        if key in _INT_KEYS:
            cfg[key] = int(env)
        elif key in _FLOAT_KEYS:
            cfg[key] = float(env)
        else:
            cfg[key] = env
    return cfg
