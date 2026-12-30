#!/usr/bin/env python3
"""
End-to-end integration tests and runtime measurements for n210-gemini
inside an isolated tmux 128x35 50/50 split against a local mock Gemini
v1 Interactions SSE server.

Run via:
    make e2e
or:
    python3 tests/e2e_tmux_test.py
"""

from __future__ import annotations

import errno
import fcntl
import http.server
import json
import os
import pty
import queue
import re
import shutil
import socketserver
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Dict, List, Optional, Tuple


REPO_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
DEFAULT_BIN = os.path.join(REPO_DIR, "n210-gemini")
TMUX_CONF = os.path.join(REPO_DIR, "packaging", "tmux.conf")
TMUX_SOCKET = f"e2e-n210-{os.getpid()}"
SESSION_NAME = "n210-e2e"


@dataclass
class RecordedRequest:
    method: str
    path: str
    headers: Dict[str, str]
    body_raw: str
    body_json: Optional[Dict[str, Any]]


@dataclass
class MockPlan:
    handler: Callable[[http.server.BaseHTTPRequestHandler, Dict[str, Any], threading.Event], None]


class MockGeminiServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, server_address: Tuple[str, int]):
        self.requests: List[RecordedRequest] = []
        self.plans: "queue.Queue[MockPlan]" = queue.Queue()
        self.stop_event = threading.Event()
        self.lock = threading.Lock()
        super().__init__(server_address, MockGeminiHandler)


class MockGeminiHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: Any) -> None:
        return

    def do_POST(self) -> None:
        srv: MockGeminiServer = self.server  # type: ignore[assignment]
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace") if length > 0 else ""
        parsed = None
        try:
            parsed = json.loads(raw) if raw else None
        except json.JSONDecodeError:
            parsed = None

        req = RecordedRequest(
            method=self.command,
            path=self.path,
            headers={k.lower(): v for k, v in self.headers.items()},
            body_raw=raw,
            body_json=parsed,
        )
        with srv.lock:
            srv.requests.append(req)

        try:
            plan = srv.plans.get(timeout=2.0)
        except queue.Empty:
            body = json.dumps({"error": {"code": 500, "message": "No mock plan queued"}}).encode()
            self.send_response(500)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        try:
            plan.handler(self, parsed or {}, srv.stop_event)
        except (BrokenPipeError, ConnectionResetError, OSError):
            # Expected on client-initiated mid-stream cancellation (Esc)
            pass


def start_sse_response(h: http.server.BaseHTTPRequestHandler) -> None:
    h.close_connection = True
    h.send_response(200)
    h.send_header("Content-Type", "text/event-stream; charset=utf-8")
    h.send_header("Cache-Control", "no-cache")
    h.send_header("Connection", "close")
    h.end_headers()


def send_sse_event(h: http.server.BaseHTTPRequestHandler, event_name: str, payload: Any) -> None:
    data = json.dumps(payload, ensure_ascii=False)
    msg = f"event: {event_name}\ndata: {data}\n\n".encode("utf-8")
    h.wfile.write(msg)
    h.wfile.flush()


def send_http_error(h: http.server.BaseHTTPRequestHandler, code: int, message: str, status: str = "") -> None:
    err_obj: Dict[str, Any] = {"code": code, "message": message}
    if status:
        err_obj["status"] = status
    body = json.dumps({"error": err_obj}, ensure_ascii=False).encode("utf-8")
    h.send_response(code)
    h.send_header("Content-Type", "application/json")
    h.send_header("Content-Length", str(len(body)))
    h.end_headers()
    h.wfile.write(body)
    h.wfile.flush()


def run_tmux(*args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    cmd = ["tmux", "-L", TMUX_SOCKET, *args]
    return subprocess.run(cmd, check=check, text=True, capture_output=True)


def capture_pane(target: str) -> str:
    res = run_tmux("capture-pane", "-p", "-t", target)
    return res.stdout


def wait_until(
    predicate: Callable[[], Optional[Any]],
    timeout: float = 8.0,
    interval: float = 0.05,
    desc: str = "condition",
) -> Any:
    deadline = time.monotonic() + timeout
    last_err: Optional[Exception] = None
    while time.monotonic() < deadline:
        try:
            val = predicate()
            if val:
                return val
        except Exception as exc:  # pragma: no cover - diagnostic
            last_err = exc
        time.sleep(interval)
    raise AssertionError(f"Timed out after {timeout:.1f}s waiting for {desc}" + (f" ({last_err})" if last_err else ""))


def wait_for_pane_text(target: str, needle: str, timeout: float = 8.0) -> str:
    def _check() -> Optional[str]:
        txt = capture_pane(target)
        return txt if needle in txt else None

    try:
        return wait_until(_check, timeout=timeout, desc=f"pane {target} containing {needle!r}")
    except AssertionError as exc:
        snap = capture_pane(target)
        raise AssertionError(f"{exc}\n--- pane {target} snapshot ---\n{snap}\n---") from None


def send_keys_literal(target: str, text: str) -> None:
    run_tmux("send-keys", "-t", target, "-l", text)


def send_keys(target: str, *keys: str) -> None:
    run_tmux("send-keys", "-t", target, *keys)


def get_pane_info() -> List[Dict[str, str]]:
    out = run_tmux(
        "list-panes",
        "-t",
        SESSION_NAME,
        "-F",
        "#{pane_index}|#{pane_id}|#{pane_width}|#{pane_height}|#{pane_active}|#{pane_pid}|#{pane_current_command}",
    ).stdout.strip()
    panes = []
    for line in out.splitlines():
        idx, pid_str, w, h, active, proc_pid, cmd = line.split("|")
        panes.append(
            {
                "index": idx,
                "id": pid_str,
                "width": w,
                "height": h,
                "active": active,
                "pid": proc_pid,
                "cmd": cmd,
            }
        )
    return panes


def read_proc_stat_ticks(pid: int) -> int:
    with open(f"/proc/{pid}/stat", "r", encoding="utf-8") as f:
        data = f.read()
    rparen = data.rfind(")")
    fields = data[rparen + 2 :].split()
    # After state (index 0): utime is index 11, stime is index 12
    utime = int(fields[11])
    stime = int(fields[12])
    return utime + stime


def find_app_pid(pane_pid: int) -> int:
    # pane_pid may be sh -c '... n210-gemini ...' or n210-gemini directly
    out = subprocess.check_output(["ps", "-eo", "pid,ppid,comm"], text=True)
    for line in out.splitlines()[1:]:
        parts = line.split()
        if len(parts) < 3:
            continue
        p, pp, comm = int(parts[0]), int(parts[1]), parts[2]
        if comm == "n210-gemini" and (p == pane_pid or pp == pane_pid):
            return p
    return pane_pid


def measure_runtime_metrics(app_pid: int, tmux_pid: int, bash_pid: int) -> Dict[str, Any]:
    pids = [str(app_pid), str(tmux_pid), str(bash_pid)]
    ps_out = subprocess.check_output(
        ["ps", "-o", "pid,rss,vsz,comm", "-p", ",".join(pids)], text=True
    ).strip()

    rss_kb: Dict[int, int] = {}
    vsz_kb: Dict[int, int] = {}
    for line in ps_out.splitlines()[1:]:
        parts = line.split()
        if len(parts) >= 4:
            p = int(parts[0])
            rss_kb[p] = int(parts[1])
            vsz_kb[p] = int(parts[2])

    clk_tck = os.sysconf("SC_CLK_TCK")
    t0_app = read_proc_stat_ticks(app_pid)
    t0_tmux = read_proc_stat_ticks(tmux_pid)
    t0_bash = read_proc_stat_ticks(bash_pid)
    w0 = time.monotonic()
    time.sleep(2.1)
    w1 = time.monotonic()
    t1_app = read_proc_stat_ticks(app_pid)
    t1_tmux = read_proc_stat_ticks(tmux_pid)
    t1_bash = read_proc_stat_ticks(bash_pid)

    dt = w1 - w0
    app_cpu_pct = ((t1_app - t0_app) / clk_tck) / dt * 100.0
    tmux_cpu_pct = ((t1_tmux - t0_tmux) / clk_tck) / dt * 100.0
    bash_cpu_pct = ((t1_bash - t0_bash) / clk_tck) / dt * 100.0

    return {
        "ps_table": ps_out,
        "rss_kb": rss_kb,
        "vsz_kb": vsz_kb,
        "idle_window_s": dt,
        "clk_tck": clk_tck,
        "app_ticks_delta": t1_app - t0_app,
        "tmux_ticks_delta": t1_tmux - t0_tmux,
        "bash_ticks_delta": t1_bash - t0_bash,
        "app_idle_cpu_pct": app_cpu_pct,
        "tmux_idle_cpu_pct": tmux_cpu_pct,
        "bash_idle_cpu_pct": bash_cpu_pct,
    }


def main() -> int:
    app_bin = os.environ.get("N210_BIN", DEFAULT_BIN)
    if not os.path.isfile(app_bin) or not os.access(app_bin, os.X_OK):
        print(f"ERROR: executable not found at {app_bin}", file=sys.stderr)
        return 1
    if not os.path.isfile(TMUX_CONF):
        print(f"ERROR: tmux.conf not found at {TMUX_CONF}", file=sys.stderr)
        return 1

    tmpdir = tempfile.mkdtemp(prefix="n210_e2e_")
    server = MockGeminiServer(("127.0.0.1", 0))
    port = server.server_address[1]
    mock_url = f"http://127.0.0.1:{port}/v1/interactions"

    srv_thread = threading.Thread(target=server.serve_forever, daemon=True)
    srv_thread.start()

    pty_master: Optional[int] = None
    attach_proc: Optional[subprocess.Popen[bytes]] = None
    pty_stop = threading.Event()

    try:
        home_dir = os.path.join(tmpdir, "home")
        xdg_cfg = os.path.join(tmpdir, "xdg_config")
        xdg_data = os.path.join(tmpdir, "xdg_data")
        os.makedirs(home_dir, mode=0o700)
        os.makedirs(xdg_cfg, mode=0o700)
        os.makedirs(xdg_data, mode=0o700)

        env = os.environ.copy()
        env["HOME"] = home_dir
        env["XDG_CONFIG_HOME"] = xdg_cfg
        env["XDG_DATA_HOME"] = xdg_data
        env["GEMINI_API_KEY"] = "test-e2e-key-1234"
        env["N210_GEMINI_URL"] = mock_url
        env["LANG"] = "en_US.UTF-8"
        env["LC_ALL"] = "en_US.UTF-8"
        env["TERM"] = "xterm-256color"

        # 1. Start isolated tmux server + right bash pane at 128x35
        run_tmux(
            "-f",
            TMUX_CONF,
            "new-session",
            "-d",
            "-s",
            SESSION_NAME,
            "-x",
            "128",
            "-y",
            "35",
            "-e",
            f"HOME={home_dir}",
            "-e",
            "LANG=en_US.UTF-8",
            "-e",
            "LC_ALL=en_US.UTF-8",
            "bash",
            "--norc",
            "--noprofile",
            "-i",
        )
        right_pane_id = run_tmux(
            "display-message", "-p", "-t", f"{SESSION_NAME}:0.0", "#{pane_id}"
        ).stdout.strip()

        # Set clean deterministic bash prompt in right pane
        send_keys_literal(right_pane_id, "export PS1='E2E_SH$ '; stty -ixon 2>/dev/null || true; clear")
        send_keys(right_pane_id, "Enter")
        wait_for_pane_text(right_pane_id, "E2E_SH$", timeout=5.0)

        # 2. Split 50/50 horizontally before right pane and launch n210-gemini in left pane
        t_start = time.monotonic()
        run_tmux(
            "split-window",
            "-h",
            "-b",
            "-l",
            "50%",
            "-t",
            f"{SESSION_NAME}:0.0",
            "-e",
            f"HOME={home_dir}",
            "-e",
            f"XDG_CONFIG_HOME={xdg_cfg}",
            "-e",
            f"XDG_DATA_HOME={xdg_data}",
            "-e",
            "GEMINI_API_KEY=test-e2e-key-1234",
            "-e",
            f"N210_GEMINI_URL={mock_url}",
            "-e",
            f"N210_TERM_PANE={right_pane_id}",
            "-e",
            f"N210_TMUX_SOCKET={TMUX_SOCKET}",
            "-e",
            "LANG=en_US.UTF-8",
            "-e",
            "LC_ALL=en_US.UTF-8",
            app_bin,
        )
        left_pane_id = run_tmux(
            "display-message", "-p", "-t", f"{SESSION_NAME}:0.0", "#{pane_id}"
        ).stdout.strip()

        # Ensure exact 63 cols left + 64 cols right (exercises SIGWINCH resize as well)
        run_tmux("resize-pane", "-t", left_pane_id, "-x", "63")

        # Attach a real 128x35 PTY client so tmux client keybindings (F12) & rendering run live
        pty_master, pty_slave = pty.openpty()
        fcntl.ioctl(pty_slave, termios.TIOCSWINSZ, struct.pack("HHHH", 35, 128, 0, 0))
        attach_proc = subprocess.Popen(
            ["tmux", "-L", TMUX_SOCKET, "attach-session", "-t", SESSION_NAME],
            stdin=pty_slave,
            stdout=pty_slave,
            stderr=pty_slave,
            env=env,
            close_fds=True,
        )
        os.close(pty_slave)

        def drain_pty() -> None:
            assert pty_master is not None
            while not pty_stop.is_set():
                try:
                    data = os.read(pty_master, 4096)
                    if not data:
                        break
                except OSError as e:
                    if e.errno in (errno.EIO, errno.EBADF):
                        break
                    time.sleep(0.01)

        threading.Thread(target=drain_pty, daemon=True).start()

        # Wait for n210-gemini initial render & prompt
        wait_for_pane_text(left_pane_id, "[helium]", timeout=5.0)
        wait_for_pane_text(left_pane_id, "IDLE", timeout=5.0)
        startup_ms = (time.monotonic() - t_start) * 1000.0

        panes = get_pane_info()
        assert len(panes) == 2, f"Expected 2 panes, got {panes}"
        assert panes[0]["width"] == "63" and panes[0]["height"] == "35", f"Left pane mismatch: {panes[0]}"
        assert panes[1]["width"] == "64" and panes[1]["height"] == "35", f"Right pane mismatch: {panes[1]}"
        assert panes[0]["active"] == "1", f"Left pane should start focused: {panes}"

        app_pid = find_app_pid(int(panes[0]["pid"]))
        bash_pid = int(panes[1]["pid"])
        tmux_pid = int(run_tmux("display-message", "-p", "#{pid}").stdout.strip())

        print(f"[PASS] Startup & 128x35 split (63+64) ready in {startup_ms:.1f} ms")

        # 3. Runtime metrics (RSS + 2.1s Idle CPU)
        metrics = measure_runtime_metrics(app_pid, tmux_pid, bash_pid)
        assert metrics["app_idle_cpu_pct"] < 1.0, f"Unexpected idle CPU: {metrics['app_idle_cpu_pct']:.2f}%"
        print("[PASS] Runtime metrics:")
        for line in metrics["ps_table"].splitlines():
            print(f"       {line}")
        print(
            f"       Idle CPU ({metrics['idle_window_s']:.2f}s, CLK_TCK={metrics['clk_tck']}): "
            f"n210-gemini={metrics['app_idle_cpu_pct']:.3f}% ({metrics['app_ticks_delta']} ticks), "
            f"tmux={metrics['tmux_idle_cpu_pct']:.3f}% ({metrics['tmux_ticks_delta']} ticks), "
            f"bash={metrics['bash_idle_cpu_pct']:.3f}% ({metrics['bash_ticks_delta']} ticks)"
        )

        # 4. Turn 1: SSE stream with step.start, Ukrainian UTF-8, thought_summary, bash code block, total_tokens
        def turn1_handler(h: http.server.BaseHTTPRequestHandler, _body: Dict[str, Any], _stop: threading.Event) -> None:
            start_sse_response(h)
            send_sse_event(h, "interaction.created", {"interaction": {"id": "int_turn1"}})
            send_sse_event(
                h,
                "step.start",
                {"step": {"content": [{"type": "text", "text": "Початок відповіді: "}]}},
            )
            send_sse_event(
                h,
                "step.delta",
                {"delta": {"thought_summary": "Аналізую запит користувача українською мовою"}},
            )
            send_sse_event(
                h,
                "step.delta",
                {
                    "delta": {
                        "text": "перевірка українського UTF-8 перенесення рядків на панелі N210.\n```bash\necho \"N210_OK_ТЕСТ\"\n```\n"
                    }
                },
            )
            send_sse_event(h, "step.stop", {})
            send_sse_event(
                h,
                "interaction.completed",
                {"interaction": {"id": "int_turn1", "status": "completed", "usage": {"total_tokens": 1240}}},
            )

        server.plans.put(MockPlan(turn1_handler))
        send_keys_literal(left_pane_id, "Привіт! Покажи команду перевірки")
        send_keys(left_pane_id, "Enter")

        snap1 = wait_for_pane_text(left_pane_id, "1.2k tok", timeout=6.0)
        wait_for_pane_text(left_pane_id, "IDLE", timeout=4.0)
        snap1 = capture_pane(left_pane_id)

        assert "Привіт! Покажи команду перевірки" in snap1
        assert "Початок відповіді:" in snap1
        assert "перевірка українського UTF-8" in snap1
        assert "#1 bash [F6]" in snap1
        assert 'echo "N210_OK_ТЕСТ"' in snap1

        req1 = server.requests[0]
        assert req1.headers.get("x-goog-api-key") == "test-e2e-key-1234"
        assert req1.body_json is not None
        assert req1.body_json.get("model") == "gemini-helium"
        assert req1.body_json.get("stream") is True
        assert "previous_interaction_id" not in req1.body_json
        sys_inst_1 = req1.body_json.get("system_instruction", "")
        assert "Samsung N210" in sys_inst_1 and "українською мовою" in sys_inst_1
        assert req1.body_json.get("input") == "Привіт! Покажи команду перевірки"

        hist_path = os.path.join(xdg_data, "n210-gemini", "history.jsonl")
        assert os.path.isfile(hist_path), "history.jsonl should be written on turn completion"
        print("[PASS] Turn 1 SSE streaming (Ukrainian UTF-8, step.start, thought_summary, bash block, 1.2k tok)")

        # 5. Toggle thoughts (F4)
        send_keys(left_pane_id, "F4")
        snap_th = wait_for_pane_text(left_pane_id, "[T]", timeout=3.0)
        assert "Аналізую запит" in snap_th, f"Thought summary not visible after F4:\n{snap_th}"
        send_keys(left_pane_id, "F4")
        wait_until(lambda: "[T]" not in capture_pane(left_pane_id), timeout=3.0, desc="thoughts hidden after F4")
        print("[PASS] F4 thought_summary toggle on/off")

        # 6. Model switch (F2 -> neon) + Turn 2 previous_interaction_id + system_instruction re-transmission
        send_keys(left_pane_id, "F2")
        wait_for_pane_text(left_pane_id, "[neon]", timeout=3.0)

        def turn2_handler(h: http.server.BaseHTTPRequestHandler, _body: Dict[str, Any], _stop: threading.Event) -> None:
            start_sse_response(h)
            send_sse_event(h, "interaction.created", {"interaction": {"id": "int_turn2"}})
            send_sse_event(h, "step.delta", {"delta": {"text": "Друга відповідь успішна."}})
            send_sse_event(
                h,
                "interaction.completed",
                {"interaction": {"id": "int_turn2", "status": "completed", "usage": {"total_tokens": 2500}}},
            )

        server.plans.put(MockPlan(turn2_handler))
        send_keys_literal(left_pane_id, "Продовжуй українською")
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "2.5k tok", timeout=6.0)
        wait_for_pane_text(left_pane_id, "Друга відповідь успішна.", timeout=4.0)

        req2 = server.requests[1]
        assert req2.body_json is not None
        assert req2.body_json.get("model") == "gemini-4-neon"
        assert req2.body_json.get("previous_interaction_id") == "int_turn1"
        assert req2.body_json.get("system_instruction") == sys_inst_1
        print("[PASS] F2 model switch + Turn-2 previous_interaction_id & system_instruction re-transmission")

        # 7. F3 (/grab) + /send (F6) + /run confirmation
        send_keys_literal(right_pane_id, 'echo "RIGHT_PANE_DIAG_99"')
        send_keys(right_pane_id, "Enter")
        wait_for_pane_text(right_pane_id, "RIGHT_PANE_DIAG_99", timeout=4.0)
        time.sleep(0.15)

        send_keys(left_pane_id, "F3")
        snap_grab = wait_for_pane_text(left_pane_id, "[G]", timeout=4.0)
        assert "RIGHT_PANE_DIAG_99" in snap_grab
        assert "Термінал (/grab):" in snap_grab

        def turn3_handler(h: http.server.BaseHTTPRequestHandler, _body: Dict[str, Any], _stop: threading.Event) -> None:
            start_sse_response(h)
            send_sse_event(h, "interaction.created", {"interaction": {"id": "int_turn3"}})
            send_sse_event(h, "step.delta", {"delta": {"text": "Контекст проаналізовано."}})
            send_sse_event(
                h,
                "interaction.completed",
                {"interaction": {"id": "int_turn3", "status": "completed", "usage": {"total_tokens": 2700}}},
            )

        server.plans.put(MockPlan(turn3_handler))
        send_keys_literal(left_pane_id, "Що в терміналі?")
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "2.7k tok", timeout=6.0)
        req3 = server.requests[2]
        assert req3.body_json is not None
        assert "RIGHT_PANE_DIAG_99" in req3.body_json.get("input", "")
        assert "Контекст терміналу:" in req3.body_json.get("input", "")
        assert req3.body_json.get("previous_interaction_id") == "int_turn2"

        # F6 /send -> must paste WITHOUT executing (\n)
        send_keys(left_pane_id, "F6")
        wait_for_pane_text(left_pane_id, "Блок #1 вставлено у термінал", timeout=4.0)
        time.sleep(0.2)
        right_after_send = capture_pane(right_pane_id)
        # Only 1 occurrence (the typed command on the prompt line), NOT executed output line
        occurrences = right_after_send.count("N210_OK_ТЕСТ")
        assert occurrences == 1, f"Expected F6 /send not to execute (count=1), got {occurrences}:\n{right_after_send}"

        # Clear right pane input line cleanly before testing /run
        send_keys(right_pane_id, "C-u")
        time.sleep(0.1)

        # /run 1 -> must ask inline confirmation and NOT execute until Enter
        send_keys_literal(left_pane_id, "/run 1")
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "[Enter: Виконати #1 / Esc: Ні]", timeout=4.0)
        assert capture_pane(right_pane_id).count("N210_OK_ТЕСТ") == 0

        # Cancel /run with Esc first
        send_keys(left_pane_id, "Escape")
        wait_for_pane_text(left_pane_id, "Запуск скасовано", timeout=4.0)
        assert capture_pane(right_pane_id).count("N210_OK_ТЕСТ") == 0

        # Now confirm /run 1 with Enter -> must execute!
        send_keys_literal(left_pane_id, "/run 1")
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "[Enter: Виконати #1 / Esc: Ні]", timeout=4.0)
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "Блок #1 запущено у терміналі", timeout=4.0)
        right_after_run = wait_for_pane_text(right_pane_id, "N210_OK_ТЕСТ", timeout=4.0)
        # Wait for output line (both command line + output line = 2 occurrences)
        wait_until(
            lambda: capture_pane(right_pane_id).count("N210_OK_ТЕСТ") >= 2,
            timeout=4.0,
            desc="executed output N210_OK_ТЕСТ in right pane",
        )
        _ = right_after_run
        print("[PASS] F3 /grab + F6 /send (no execute) + /run inline confirmation & execution")

        # 8. HTTP 429 & HTTP 400 expired-ID error handling
        server.plans.put(MockPlan(lambda h, _b, _s: send_http_error(h, 429, "Quota exceeded", "RESOURCE_EXHAUSTED")))
        send_keys_literal(left_pane_id, "Тест 429")
        send_keys(left_pane_id, "Enter")
        snap_429 = wait_for_pane_text(left_pane_id, "ERROR", timeout=5.0)
        assert "429" in snap_429

        server.plans.put(
            MockPlan(
                lambda h, _b, _s: send_http_error(
                    h, 400, "previous_interaction_id is expired or not found", "INVALID_ARGUMENT"
                )
            )
        )
        send_keys_literal(left_pane_id, "Тест 400")
        send_keys(left_pane_id, "Enter")
        snap_400 = wait_for_pane_text(left_pane_id, "Сесія діалогу застаріла", timeout=5.0)
        assert "ERROR" in snap_400

        req_400 = server.requests[4]
        assert req_400.body_json is not None
        assert req_400.body_json.get("previous_interaction_id") == "int_turn3"

        # Next request after 400 expired-ID must have cleared previous_interaction_id
        def recover_handler(h: http.server.BaseHTTPRequestHandler, _b: Dict[str, Any], _s: threading.Event) -> None:
            start_sse_response(h)
            send_sse_event(h, "interaction.created", {"interaction": {"id": "int_recovered"}})
            send_sse_event(h, "step.delta", {"delta": {"text": "Відновлено після 400."}})
            send_sse_event(
                h,
                "interaction.completed",
                {"interaction": {"id": "int_recovered", "status": "completed", "usage": {"total_tokens": 300}}},
            )

        server.plans.put(MockPlan(recover_handler))
        send_keys_literal(left_pane_id, "Після скидання")
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "Відновлено після 400.", timeout=5.0)
        wait_for_pane_text(left_pane_id, "IDLE", timeout=4.0)
        req_rec = server.requests[5]
        assert req_rec.body_json is not None
        assert "previous_interaction_id" not in req_rec.body_json
        print("[PASS] HTTP 429 & HTTP 400 expired-ID handling + previous_interaction_id reset")

        # 9. Mid-stream Esc cancellation
        stream_started = threading.Event()

        def cancel_handler(h: http.server.BaseHTTPRequestHandler, _b: Dict[str, Any], stop: threading.Event) -> None:
            start_sse_response(h)
            send_sse_event(h, "interaction.created", {"interaction": {"id": "int_cancelled"}})
            send_sse_event(h, "step.delta", {"delta": {"text": "Потік для скасування..."}})
            stream_started.set()
            # Hold stream open until client disconnects (Esc) or test stops
            for _ in range(100):
                if stop.is_set():
                    break
                time.sleep(0.05)

        server.plans.put(MockPlan(cancel_handler))
        send_keys_literal(left_pane_id, "Довгий запит")
        send_keys(left_pane_id, "Enter")
        assert stream_started.wait(timeout=5.0), "Mock stream did not start"
        wait_for_pane_text(left_pane_id, "Потік для скасування...", timeout=4.0)
        send_keys(left_pane_id, "Escape")
        snap_cancel = wait_for_pane_text(left_pane_id, "[Зупинено]", timeout=4.0)
        assert "IDLE" in snap_cancel

        # Confirm cancelled interaction ID was NOT committed as previous_interaction_id
        def post_cancel_handler(h: http.server.BaseHTTPRequestHandler, _b: Dict[str, Any], _s: threading.Event) -> None:
            start_sse_response(h)
            send_sse_event(h, "interaction.created", {"interaction": {"id": "int_final"}})
            send_sse_event(h, "step.delta", {"delta": {"text": "Після Esc все чисто."}})
            send_sse_event(
                h,
                "interaction.completed",
                {"interaction": {"id": "int_final", "status": "completed", "usage": {"total_tokens": 420}}},
            )

        server.plans.put(MockPlan(post_cancel_handler))
        send_keys_literal(left_pane_id, "Перевірка після Esc")
        send_keys(left_pane_id, "Enter")
        wait_for_pane_text(left_pane_id, "Після Esc все чисто.", timeout=5.0)
        req_post_cancel = server.requests[7]
        assert req_post_cancel.body_json is not None
        assert req_post_cancel.body_json.get("previous_interaction_id") == "int_recovered"
        print("[PASS] Mid-stream Esc cancellation + pending_id discard")

        # 10. F12 pane switch via attached PTY tmux client
        assert pty_master is not None
        os.write(pty_master, b"\x1b[24~")  # F12 -> right pane
        wait_until(
            lambda: get_pane_info()[1]["active"] == "1",
            timeout=3.0,
            desc="F12 switching focus to right pane",
        )
        os.write(pty_master, b"\x1b[24~")  # F12 -> left pane
        wait_until(
            lambda: get_pane_info()[0]["active"] == "1",
            timeout=3.0,
            desc="F12 switching focus back to left pane",
        )
        print("[PASS] F12 pane switch (Chat <-> Terminal)")

        # 11. F10 clean quit
        send_keys(left_pane_id, "F10")
        wait_until(
            lambda: len(run_tmux("list-panes", "-t", SESSION_NAME, check=False).stdout.strip().splitlines()) < 2,
            timeout=5.0,
            desc="n210-gemini clean exit on F10",
        )
        print("[PASS] F10 clean quit")
        print(f"ALL E2E TESTS PASSED ({len(server.requests)} mock API requests verified).")
        return 0

    finally:
        pty_stop.set()
        server.stop_event.set()
        if pty_master is not None:
            try:
                os.close(pty_master)
            except OSError:
                pass
        if attach_proc is not None:
            try:
                attach_proc.terminate()
                attach_proc.wait(timeout=2.0)
            except Exception:
                attach_proc.kill()
        run_tmux("kill-server", check=False)
        server.shutdown()
        server.server_close()
        shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
