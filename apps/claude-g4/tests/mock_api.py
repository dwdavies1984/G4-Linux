#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A stand-in for the Claude Messages API, for testing claude-g4 with no key
and no network. Each request gets the next scripted stream, and each request
is checked against what the client should send. The report file records how
many requests came and any problems."""
import http.server
import json
import sys

PORT_FILE, REPORT, EDIT_FILE = sys.argv[1:4]
problems = []
step = 0


def check(ok, what):
    if not ok:
        problems.append(f"request {step + 1}: {what}")


def sse(events):
    return b"".join(f"event: {e['type']}\ndata: {json.dumps(e)}\n\n".encode() for e in events)


def start(container=None):
    m = {"id": "msg_test", "type": "message", "role": "assistant", "model": "claude-opus-5-5",
         "content": [], "stop_reason": None,
         "usage": {"input_tokens": 120, "output_tokens": 1,
                   "cache_read_input_tokens": 3000, "cache_creation_input_tokens": 200}}
    if container:
        m["container"] = {"id": container, "expires_at": "2026-12-11T00:00:00Z"}
    return {"type": "message_start", "message": m}


def block(i, cb):
    return {"type": "content_block_start", "index": i, "content_block": cb}


def delta(i, d):
    return {"type": "content_block_delta", "index": i, "delta": d}


def stop(i):
    return {"type": "content_block_stop", "index": i}


def end(reason, details=None, **usage):
    d = {"stop_reason": reason, "stop_sequence": None}
    if details:
        d["stop_details"] = details
    return [{"type": "message_delta", "delta": d, "usage": {"output_tokens": 80, **usage}},
            {"type": "message_stop"}]


def text(i, *parts):
    return ([block(i, {"type": "text", "text": ""})]
            + [delta(i, {"type": "text_delta", "text": p}) for p in parts] + [stop(i)])


def step1(req, hdr):
    check(hdr.get("x-api-key") == "test-key", "x-api-key header")
    check(hdr.get("anthropic-version") == "2026-10-21", "anthropic-version header")
    check("server-side-fallback-2026-07-01" in hdr.get("anthropic-beta", ""), "fallback beta header")
    check(req.get("model") == "claude-opus-5-5", "model")
    check(req.get("stream") is True, "stream")
    check(req.get("max_tokens") == 64000, "max_tokens")
    tools = req.get("tools", [])
    check([t.get("type") for t in tools] == ["bash_20250124", "text_editor_20250728",
                                             "web_search_20260318", "web_fetch_20260318"], "tool types")
    check([t.get("name") for t in tools] == ["bash", "str_replace_based_edit_tool",
                                             "web_search", "web_fetch"], "tool names")
    check(req.get("thinking") == {"type": "adaptive", "display": "summarized"}, "thinking")
    check(req.get("output_config") == {"effort": "medium"}, "effort")
    check(req.get("cache_control") == {"type": "ephemeral"}, "cache_control")
    check(req.get("fallbacks") == "default", "fallbacks")
    check("container" not in req, "no container before one exists")
    check("claude-g4" in req.get("system", [{}])[0].get("text", ""), "system prompt")
    check(req.get("messages") == [{"role": "user", "content": [
        {"type": "text", "text": "list the root directory"}]}], "the first message")
    return 200, sse([
        start("cntr_1"), {"type": "ping"},
        block(0, {"type": "thinking", "thinking": "", "signature": ""}),
        delta(0, {"type": "thinking_delta", "thinking": "The user wants "}),
        delta(0, {"type": "thinking_delta", "thinking": "a listing."}),
        delta(0, {"type": "signature_delta", "signature": "sig-step1"}),
        stop(0),
        *text(1, "Let me ", "look."),
        block(2, {"type": "tool_use", "id": "toolu_1", "name": "bash", "input": {}}),
        delta(2, {"type": "input_json_delta", "partial_json": ""}),
        delta(2, {"type": "input_json_delta", "partial_json": "{\"comm"}),
        delta(2, {"type": "input_json_delta", "partial_json": "and\": \"echo hel"}),
        delta(2, {"type": "input_json_delta", "partial_json": "lo; ls / | head -n 3\"}"}),
        stop(2), *end("tool_use")])


def step2(req, hdr):
    msgs = req.get("messages", [])
    check(len(msgs) == 3, f"three messages, got {len(msgs)}")
    check(req.get("container") == "cntr_1", "the container id is sent back")
    check(msgs[1]["content"] == [
        {"type": "thinking", "thinking": "The user wants a listing.", "signature": "sig-step1"},
        {"type": "text", "text": "Let me look."},
        {"type": "tool_use", "id": "toolu_1", "name": "bash",
         "input": {"command": "echo hello; ls / | head -n 3"}}],
        f"the reply goes back exactly as sent: {msgs[1]['content']}")
    r = msgs[2]["content"][0]
    check(msgs[2]["role"] == "user" and r.get("type") == "tool_result"
          and r.get("tool_use_id") == "toolu_1", "a tool_result for toolu_1")
    check(r.get("content", "").startswith("hello\n"), f"the command's output: {r.get('content')!r}")
    check("is_error" not in r, "the command succeeded")
    return 200, sse([
        start(),
        block(0, {"type": "server_tool_use", "id": "srvtoolu_1", "name": "web_search", "input": {}}),
        delta(0, {"type": "input_json_delta", "partial_json": "{\"query\": \"PowerBook G4 Linux\"}"}),
        stop(0),
        block(1, {"type": "web_search_tool_result", "tool_use_id": "srvtoolu_1", "content": [
            {"type": "web_search_result", "url": "https://example.org/a", "title": "A",
             "encrypted_content": "enc1", "page_age": None},
            {"type": "web_search_result", "url": "https://example.org/b", "title": "B",
             "encrypted_content": "enc2", "page_age": None}]}),
        stop(1),
        block(2, {"type": "text", "text": ""}),
        delta(2, {"type": "citations_delta", "citation": {
            "type": "web_search_result_location", "url": "https://example.org/a", "title": "A",
            "encrypted_index": "ei1", "cited_text": "Linux runs on the G4."}}),
        delta(2, {"type": "text_delta", "text": "PowerBooks run Linux. "}),
        stop(2), *end("pause_turn", server_tool_use={"web_search_requests": 1})])


def step3(req, hdr):
    msgs = req.get("messages", [])
    check(len(msgs) == 4 and msgs[-1]["role"] == "assistant",
          "the paused reply goes back with no new user message")
    c = msgs[-1]["content"]
    check([b["type"] for b in c] == ["server_tool_use", "web_search_tool_result", "text"],
          f"the paused reply's blocks: {[b['type'] for b in c]}")
    check(c[0].get("input") == {"query": "PowerBook G4 Linux"}, "the server tool's input")
    check(len(c[2].get("citations", [])) == 1, "the citation is kept")
    return 200, sse([
        start(),
        block(0, {"type": "thinking", "thinking": "", "signature": ""}),
        delta(0, {"type": "signature_delta", "signature": "sig-before-fallback"}),
        stop(0),
        block(1, {"type": "fallback", "from": {"model": "claude-opus-5-5"},
                  "to": {"model": "claude-opus-5"}}),
        stop(1),
        *text(2, "All done."), *end("end_turn")])


def step4(req, hdr):
    msgs = req.get("messages", [])
    check(len(msgs) == 6, f"the resumed conversation plus one message, got {len(msgs)}")
    if len(msgs) == 6:
        check([b["type"] for b in msgs[4]["content"]] == ["fallback", "text"],
              f"thinking before the fallback is dropped: {[b['type'] for b in msgs[4]['content']]}")
        check(msgs[5] == {"role": "user", "content": [{"type": "text", "text": "fix the colour"}]},
              "the new message")
    body = json.dumps({"type": "error", "error": {"type": "overloaded_error", "message": "Overloaded"}})
    return 529, body.encode(), {"retry-after": "0"}


def step5(req, hdr):
    check(len(req.get("messages", [])) == 6, "the same request after the overload")
    edit = {"command": "str_replace", "path": EDIT_FILE,
            "old_str": "colour = red", "new_str": "colour = rainbow"}
    return 200, sse([
        start(),
        block(0, {"type": "tool_use", "id": "toolu_2", "name": "str_replace_based_edit_tool", "input": {}}),
        delta(0, {"type": "input_json_delta", "partial_json": json.dumps(edit)}),
        stop(0), *end("tool_use")])


def step6(req, hdr):
    r = req.get("messages", [{}])[-1].get("content", [{}])[0]
    check(r.get("tool_use_id") == "toolu_2" and "has been edited" in r.get("content", ""),
          f"the edit's result: {r}")
    return 200, sse([
        start(), *text(0, "I can"),
        {"type": "message_delta", "delta": {"stop_reason": "refusal", "stop_details": {
            "type": "refusal", "category": "cyber", "explanation": None}},
         "usage": {"output_tokens": 3}},
        {"type": "message_stop"}])


STEPS = [step1, step2, step3, step4, step5, step6]


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        global step
        body = self.rfile.read(int(self.headers.get("content-length", 0)))
        try:
            req = json.loads(body)
        except ValueError:
            problems.append(f"request {step + 1}: not JSON")
            req = {}
        if self.path != "/v1/messages":
            problems.append(f"request {step + 1}: path {self.path}")
        if step >= len(STEPS):
            problems.append("an unexpected extra request")
            self.send_response(500)
            self.end_headers()
            return
        out = STEPS[step]({**req}, {k.lower(): v for k, v in self.headers.items()})
        step += 1
        status, payload, extra = out[0], out[1], (out[2] if len(out) > 2 else {})
        self.send_response(status)
        self.send_header("content-type", "text/event-stream" if status == 200 else "application/json")
        for k, v in extra.items():
            self.send_header(k, v)
        self.end_headers()
        for i in range(0, len(payload), 37):  # small pieces, to exercise the parser
            self.wfile.write(payload[i:i + 37])
            self.wfile.flush()
        with open(REPORT, "w") as f:
            json.dump({"requests": step, "problems": problems}, f)


server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
with open(PORT_FILE, "w") as f:
    f.write(str(server.server_address[1]))
server.serve_forever()
