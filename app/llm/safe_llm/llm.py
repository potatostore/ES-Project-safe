"""llama-server (OpenAI 호환 /v1/chat/completions) 호출.

Ollama도 같은 형식의 /v1/chat/completions를 지원하므로 llm_url만 바꾸면 그대로 쓸 수 있다.
"""

import json
import time
import urllib.error
import urllib.request


class LLMError(Exception):
    pass


def chat(cfg, messages, max_tokens=None, temperature=None, json_schema=None):
    """messages: [{"role": "system"|"user"|"assistant", "content": "..."}]
    json_schema: 주면 모델이 그 JSON 형식으로만 답하게 강제 (llama-server 문법 제약)
    반환: {"text": 생성 문장, "elapsed_sec": 걸린 시간, "usage": 토큰 수}"""
    body = {
        "model": cfg["llm_model"],
        "messages": messages,
        "max_tokens": max_tokens or cfg["llm_max_tokens"],
        "temperature": cfg["llm_temperature"] if temperature is None else temperature,
        "stream": False,
        # EXAONE 4.0, Qwen3 같은 "생각 모드" 모델에서 생각 과정을 끈다 (llama-server --jinja 필요)
        "chat_template_kwargs": {"enable_thinking": False},
    }
    if json_schema:
        body["response_format"] = {"type": "json_schema",
                                   "json_schema": {"name": "output", "schema": json_schema}}
    req = urllib.request.Request(
        cfg["llm_url"].rstrip("/") + "/v1/chat/completions",
        data=json.dumps(body).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    t0 = time.monotonic()
    try:
        with urllib.request.urlopen(req, timeout=cfg["llm_timeout_sec"]) as resp:
            data = json.loads(resp.read().decode("utf-8"))
    except (urllib.error.URLError, TimeoutError, OSError) as e:
        raise LLMError(f"LLM 서버에 연결할 수 없음: {e}") from e
    except json.JSONDecodeError as e:
        raise LLMError(f"LLM 응답이 JSON이 아님: {e}") from e
    try:
        text = data["choices"][0]["message"]["content"]
    except (KeyError, IndexError, TypeError) as e:
        raise LLMError(f"LLM 응답 형식이 다름: {data}") from e
    return {"text": text, "elapsed_sec": round(time.monotonic() - t0, 1),
            "usage": data.get("usage", {})}


def health(cfg, timeout=3):
    """LLM 서버가 살아 있는지."""
    try:
        with urllib.request.urlopen(cfg["llm_url"].rstrip("/") + "/health", timeout=timeout) as r:
            return r.status == 200
    except (urllib.error.URLError, TimeoutError, OSError):
        return False
