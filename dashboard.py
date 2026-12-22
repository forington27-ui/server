#!/usr/bin/env python3
import hmac
import json
import os
import select
import signal
import subprocess
import sys
import threading
import time
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


class Game:
    def __init__(self, command):
        self._lock = threading.Lock()
        self._log = deque(maxlen=160)
        self._log_lock = threading.Lock()
        self._cache = None
        self._cache_until = 0.0
        reply_in, reply_out = os.pipe()
        cmd_in, cmd_out = os.pipe()
        environment = dict(os.environ, MC_CONTROL_IN=str(cmd_in), MC_CONTROL_OUT=str(reply_out))
        environment.pop("MC_DASHBOARD_TOKEN", None)
        try:
            self.process = subprocess.Popen(
                command, pass_fds=(cmd_in, reply_out),
                env=environment,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
        except BaseException:
            os.close(reply_in)
            os.close(cmd_out)
            raise
        finally:
            os.close(cmd_in)
            os.close(reply_out)
        self._output, self._input = cmd_out, reply_in
        self._usable = True
        threading.Thread(target=self._capture_log, daemon=True).start()

    def _capture_log(self):
        for raw in iter(self.process.stdout.readline, b""):
            line = raw.decode("utf-8", "replace").rstrip()
            self.log(line)
            print(line, flush=True)

    def log(self, line):
        with self._log_lock:
            self._log.append({"at": int(time.time()), "text": line})

    def logs(self):
        with self._log_lock:
            return list(self._log)

    def call(self, request):
        raw_request = request.encode("utf-8") + b"\n"
        if b"\n" in raw_request[:-1] or b"\x00" in raw_request or len(raw_request) > 900:
            raise ValueError("Некорректная команда.")
        with self._lock:
            if request == "public" and time.monotonic() < self._cache_until:
                return dict(self._cache)
            if not self._usable or self.process.poll() is not None:
                raise ConnectionError("Нет связи с игровым сервером.")
            try:
                os.write(self._output, raw_request)
                buf = bytearray()
                deadline = time.monotonic() + 2.0
                while len(buf) < 131072:
                    wait = max(0.0, deadline - time.monotonic())
                    if not select.select([self._input], [], [], wait)[0]:
                        break
                    block = os.read(self._input, 8192)
                    if not block:
                        break
                    buf.extend(block)
                    if buf.endswith(b"\n"):
                        parsed = json.loads(buf)
                        if request == "public":
                            self._cache = parsed
                            self._cache_until = time.monotonic() + 1.0
                        elif request.startswith("command "):
                            self._cache_until = 0
                        return dict(parsed)
            except (OSError, ValueError) as exc:
                self._usable = False
                raise ConnectionError("Игровой сервер недоступен.") from exc
            self._usable = False
            raise ConnectionError("Игровой сервер не ответил.")

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        with self._lock:
            self._usable = False
            os.close(self._input)
            os.close(self._output)


def read_memory_limit():
    for name in ("/sys/fs/cgroup/memory.max", "/sys/fs/cgroup/memory/memory.limit_in_bytes"):
        try:
            limit = int(Path(name).read_text().strip())
            if 0 < limit < 1 << 60:
                return round(limit / 1048576)
        except (ValueError, OSError):
            continue
    return None


class Dashboard(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 24

    def __init__(self, address, game, token):
        self.game = game
        self.token = token
        self.capacity = threading.BoundedSemaphore(16)
        self.memory_limit = read_memory_limit()
        self.assets = {}
        base = Path(__file__).with_name("dashboard_ui")
        for route, filename, mime in (
            ("/", "index.html", "text/html; charset=utf-8"),
            ("/style.css", "style.css", "text/css; charset=utf-8"),
            ("/app.js", "app.js", "text/javascript; charset=utf-8"),
        ):
            self.assets[route] = ((base / filename).read_bytes(), mime)
        super().__init__(address, Handler)

    def process_request(self, request, client_address):
        if not self.capacity.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self.capacity.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.capacity.release()


class Handler(BaseHTTPRequestHandler):
    server_version = "MinecraftPanel"
    sys_version = ""

    def setup(self):
        self.request.settimeout(5)
        super().setup()

    def log_message(self, *_args):
        pass

    def respond(self, status, body, mime):
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'")
        self.end_headers()
        if self.command != "HEAD":
            try:
                self.wfile.write(body)
            except OSError:
                pass

    def json(self, status, data):
        self.respond(status, json.dumps(data, ensure_ascii=False).encode("utf-8"),
                     "application/json; charset=utf-8")

    def authenticate(self):
        if not self.server.token:
            self.json(403, {"error": "Администрирование отключено. Задай MC_DASHBOARD_TOKEN."})
            return False
        given = self.headers.get("Authorization", "").encode("latin-1")
        if not hmac.compare_digest(given, b"Bearer " + self.server.token):
            self.json(401, {"error": "Требуется действующий токен."})
            return False
        return True

    def do_GET(self):
        if self.path in self.server.assets:
            body, mime = self.server.assets[self.path]
            self.respond(200, body, mime)
            return
        if self.path not in ("/api/status", "/api/admin"):
            self.json(404, {"error": "Страница не найдена."})
            return
        private = self.path == "/api/admin"
        if private and not self.authenticate():
            return
        try:
            state = self.server.game.call("private" if private else "public")
        except ConnectionError as exc:
            self.json(503, {"error": str(exc)})
            return
        state["memoryLimitMiB"] = self.server.memory_limit
        if private:
            state["logs"] = self.server.game.logs()
        self.json(200, state)

    def do_HEAD(self):
        self.do_GET()

    def do_POST(self):
        if self.path != "/api/command":
            self.json(404, {"error": "Страница не найдена."})
            return
        if not self.authenticate():
            return
        if self.headers.get_content_type() != "application/json" or self.headers.get("Transfer-Encoding"):
            self.json(415, {"error": "Ожидается JSON."})
            return
        try:
            lengths = self.headers.get_all("Content-Length", [])
            if len(lengths) != 1 or not 0 < int(lengths[0]) <= 1536:
                raise ValueError
            payload = json.loads(self.rfile.read(int(lengths[0])))
            text = payload.get("command") if isinstance(payload, dict) else None
            if not isinstance(text, str) or any(ord(c) < 32 or ord(c) == 127 for c in text):
                raise ValueError
            text = text.strip().removeprefix("/")
            if not text or len(text.encode("utf-8")) > 750:
                raise ValueError
        except (ValueError, OSError, RecursionError):
            self.json(400, {"error": "Некорректная команда."})
            return
        try:
            response = self.server.game.call("command " + text)
        except ConnectionError as exc:
            self.json(503, {"error": str(exc)})
            return
        self.server.game.log(f"[web] {text} → {response['result']}")
        print(f"[web] {text} → {response['result']}", flush=True)
        self.json(200, response)


def main():
    if len(sys.argv) < 2:
        raise SystemExit("Usage: python3 dashboard.py ./pvp-server [arguments]")
    token = os.environ.get("MC_DASHBOARD_TOKEN", "").encode("utf-8")
    if token and (len(token) < 32 or any(b < 33 or b > 126 for b in token)):
        print("Dashboard admin disabled: MC_DASHBOARD_TOKEN must contain at least 32 printable ASCII characters without spaces.",
              file=sys.stderr, flush=True)
        token = b""
    address = (os.environ.get("MC_WEB_BIND", "127.0.0.1"), int(os.environ.get("MC_WEB_PORT", "8080")))
    game = Game(sys.argv[1:])
    stopping = threading.Event()

    def stop(*_args):
        stopping.set()

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    try:
        try:
            web = Dashboard(address, game, token)
        except OSError as err:
            print(f"Cannot start dashboard on {address[0]}:{address[1]}: {err}", file=sys.stderr, flush=True)
            return 1
        with web:
            web.timeout = 0.5
            print(f"Minecraft dashboard listening on http://{address[0]}:{address[1]}", flush=True)
            while game.process.poll() is None and not stopping.is_set():
                web.handle_request()
        return 0 if stopping.is_set() else game.process.returncode or 1
    finally:
        game.close()


if __name__ == "__main__":
    sys.exit(main())
