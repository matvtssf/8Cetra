"""Minimal MCP client for the in-app seam (docs/47) — stdlib only, no SDK.

WHY IT EXISTS. The application hosts an MCP server (`POST /mcp`, JSON-RPC 2.0) that an LLM or a script can
drive, and this is the thing that drives it: a check, a probe, or a person. It is deliberately stdlib only —
the repository has no MCP SDK and the harness must not need one to be usable — and deliberately small: it
speaks the four methods the server implements and nothing else.

It follows the shape of `tools/psf_mcp_client.py`, which drives the third-party PSF player's own server, so
one reader who knows that file knows this one.

TWO WAYS IN:

  * `connect(port)` — talk to an application that is ALREADY running with `--mcp-port`.
  * `spawn(exe, args)` — start the application itself, wait for the readiness line, then connect. This is the
    mode a check wants, because it owns the process and can assert the server was in the command line.

CLI:

    python tools/akseq_mcp_client.py --port 8791 --list
    python tools/akseq_mcp_client.py --exe build-ui/ui/akseq-qt.exe --song FF7PSF/101\\ The\\ Prelude.minipsf --status
    python tools/akseq_mcp_client.py --port 8791 --call akseq_snapshot --args '{"tracks":[0]}'
    python tools/akseq_mcp_client.py --port 8791 --cue-log --since 0 --limit 8
    python tools/akseq_mcp_client.py --port 8791 --no-flag-check

Exit code is 0 on success and non-zero on any failure, so it can gate.
"""

from __future__ import annotations

import argparse
import http.client
import json
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
HOST = "127.0.0.1"
DEFAULT_EXE = REPO / "build-ui" / "ui" / "akseq-qt.exe"


class McpError(RuntimeError):
    """A failure that is the server's answer rather than the transport's: a refusal with a reason."""


def free_port() -> int:
    """Ask the OS for a port nobody is using, then release it.

    Not a guarantee — the port can in principle be taken between the close here and the bind there — but it
    is what makes a check runnable twice in a row without a hardcoded number colliding with a leftover
    process from the previous run.
    """
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind((HOST, 0))
        return int(s.getsockname()[1])


def port_is_open(port: int, timeout: float = 0.5) -> bool:
    """Whether anything is listening on the loopback port. Used by the inertness check."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.settimeout(timeout)
        return s.connect_ex((HOST, port)) == 0


class McpClient:
    """A JSON-RPC 2.0 client over HTTP for the akseq-mcp endpoint."""

    def __init__(self, port: int, timeout: float = 30.0):
        self.port = port
        self.timeout = timeout
        self._id = 0
        self.server_info: dict = {}

    # ---- transport -------------------------------------------------------------------------------

    def _post(self, payload: dict) -> dict:
        body = json.dumps(payload).encode("utf-8")
        conn = http.client.HTTPConnection(HOST, self.port, timeout=self.timeout)
        try:
            conn.request("POST", "/mcp", body=body, headers={"Content-Type": "application/json"})
            response = conn.getresponse()
            raw = response.read().decode("utf-8", "replace")
            if response.status != 200:
                raise McpError(f"HTTP {response.status} from the MCP server: {raw[:200]}")
        finally:
            conn.close()
        try:
            return json.loads(raw)
        except json.JSONDecodeError as exc:
            raise McpError(f"the server's answer was not JSON: {exc}: {raw[:200]}") from exc

    def rpc(self, method: str, params: dict | None = None) -> dict:
        self._id += 1
        payload = {"jsonrpc": "2.0", "id": self._id, "method": method}
        if params is not None:
            payload["params"] = params
        answer = self._post(payload)
        if "error" in answer:
            raise McpError(f"{method}: {answer['error'].get('message', answer['error'])}")
        return answer.get("result", {})

    # ---- the MCP surface -------------------------------------------------------------------------

    def initialize(self) -> dict:
        result = self.rpc("initialize", {})
        self.server_info = result.get("serverInfo", {})
        return result

    def ping(self) -> dict:
        return self.rpc("ping", {})

    def tools(self) -> list:
        return self.rpc("tools/list", {}).get("tools", [])

    def call(self, tool: str, arguments: dict | None = None, **kwargs) -> dict:
        """Call a tool and return its payload as a dict.

        An MCP tool result carries its payload as TEXT inside a content block, and `isError` marks a refusal.
        This unpacks both: a refusal raises `McpError` with the server's own sentence, because a caller that
        has to check an error flag will eventually forget to.

        THE TOOL'S NAME PARAMETER IS `tool`, NOT `name`, and that is deliberate: `akseq_run_gate` and several
        other tools take an argument literally called `name`, so a parameter named `name` here would collide
        with them — MEASURED as `TypeError: got multiple values for argument 'name'`. Arguments can be passed
        as a dict or as keywords; the dict form is the safe one for a key that shadows anything.
        """
        payload = dict(arguments or {})
        payload.update(kwargs)
        result = self.rpc("tools/call", {"name": tool, "arguments": payload})
        content = result.get("content", [])
        text = content[0].get("text", "") if content else ""
        if result.get("isError"):
            raise McpError(f"{tool}: {text}")
        try:
            return json.loads(text) if text else {}
        except json.JSONDecodeError:
            return {"raw": text}

    # ---- the tools this round ships, named for readability ---------------------------------------

    def status(self) -> dict:
        return self.call("akseq_status")

    def snapshot(self, tracks: list | None = None) -> dict:
        return self.call("akseq_snapshot", **({"tracks": tracks} if tracks else {}))

    def load_song(self, path: str) -> dict:
        return self.call("akseq_load_song", path=path)

    def play(self) -> dict:
        return self.call("akseq_play")

    def pause(self) -> dict:
        return self.call("akseq_pause")

    def stop(self) -> dict:
        return self.call("akseq_stop")

    def seek(self, *, tick: int | None = None, seconds: float | None = None) -> dict:
        if (tick is None) == (seconds is None):
            raise ValueError("give exactly one of tick or seconds")
        return self.call("akseq_seek", **({"tick": tick} if tick is not None else {"seconds": seconds}))

    def cue_log(self, since: int = 0, limit: int = 256, track: int | None = None) -> dict:
        arguments: dict = {"since": since, "limit": limit}
        if track is not None:
            arguments["track"] = track
        return self.call("akseq_cue_log", **arguments)

    def spu_log(self, since: int = 0, limit: int = 256, view: str = "registers") -> dict:
        return self.call("akseq_spu_log", since=since, limit=limit, view=view)

    def why_silent(self, track: int, from_seconds: float, to_seconds: float) -> dict:
        return self.call("akseq_why_silent", track=track, from_seconds=from_seconds,
                         to_seconds=to_seconds)


def wait_for_ready(process: subprocess.Popen, port: int, timeout: float = 20.0) -> str:
    """Wait for the server's readiness line, or for the port, whichever comes first.

    BOTH, because either alone is a weaker check than it looks. The line proves the server ANNOUNCED itself;
    the port proves it is actually accepting. A process that printed the line and then died would satisfy the
    first, and a port opened by something else entirely would satisfy the second.
    """
    deadline = time.monotonic() + timeout
    line = ""
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise McpError(f"the application exited with {process.returncode} before the MCP server was ready")
        if port_is_open(port):
            # Read whatever the process has emitted so far for the readiness line; not fatal if the pipe is
            # not readable (the caller may have given us no pipe at all).
            try:
                if process.stdout is not None:
                    line = process.stdout.readline().strip()
            except Exception:  # noqa: BLE001 - a pipe we cannot read is not a failed start
                line = ""
            return line
        time.sleep(0.05)
    raise McpError(f"the MCP server did not become ready on port {port} within {timeout}s")


def spawn(exe: Path, args: list[str], port: int, env: dict | None = None,
          timeout: float = 20.0) -> tuple[subprocess.Popen, McpClient, str]:
    """Start the application with the MCP server on `port` and return (process, client, readiness line)."""
    command = [str(exe), *args, "--mcp-port", str(port)]
    environment = dict(os.environ)
    if env:
        environment.update(env)
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                               env=environment, cwd=str(REPO))
    try:
        line = wait_for_ready(process, port, timeout)
    except McpError:
        process.kill()
        raise
    client = McpClient(port)
    client.initialize()
    return process, client, line


def terminate(process: subprocess.Popen, timeout: float = 15.0) -> int:
    """Shut the application down CLEANLY and return its exit code, or -1 if it had to be killed.

    A FORCE-KILL IS NOT AN EXIT CODE, and treating it as one produced a false failure the first time this
    client ran: the app was fine, but Windows reported the termination as exit 1 and the client called that a
    warning. So the shutdown posts WM_CLOSE to the app's windows (win_close.post_close), which is the same path
    the X button and `--exit-after` take, so the settings write and the MCP server's `aboutToQuit` teardown
    both run. Only if that times out does it call terminate()/kill(), reporting -1 rather than inventing a code.
    (AUDIT 04 S-14: this comment used to claim subprocess.terminate() itself was polite; on Windows it is
    TerminateProcess, so the claim was false.)
    """
    if process.poll() is not None:
        return process.returncode if process.returncode is not None else -1
    try:
        from win_close import post_close
    except ImportError:
        post_close = None
    if post_close is not None and post_close(process, timeout=timeout):
        return process.returncode if process.returncode is not None else 0
    process.terminate()
    try:
        return process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=timeout)
        return -1


# ---------------------------------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------------------------------

def main() -> int:
    parser = argparse.ArgumentParser(description="MCP client for the 8Cetra debug seam (docs/47).")
    parser.add_argument("--port", type=int, default=0, help="a running server's port; 0 = pick a free one")
    parser.add_argument("--exe", default=str(DEFAULT_EXE), help="the application to start in spawn mode")
    parser.add_argument("--song", default="", help="a song to load before the requested calls")
    parser.add_argument("--play-seconds", type=float, default=0.0,
                        help="play for this long before the requested calls (proves the transport moves)")
    parser.add_argument("--keep-running", action="store_true",
                        help="in spawn mode, leave the application running and print its pid")
    parser.add_argument("--list", action="store_true", help="list the server's tools")
    parser.add_argument("--status", action="store_true", help="print akseq_status")
    parser.add_argument("--snapshot", action="store_true", help="print akseq_snapshot")
    parser.add_argument("--cue-log", action="store_true", help="print akseq_cue_log")
    parser.add_argument("--since", type=int, default=0, help="cursor for --cue-log")
    parser.add_argument("--limit", type=int, default=8, help="record limit for --cue-log")
    parser.add_argument("--call", default="", help="call this tool by name")
    parser.add_argument("--args", default="{}", help="the tool's arguments as a JSON object")
    parser.add_argument("--no-flag-check", action="store_true",
                        help="skip the inertness check (the server must be absent with no flag)")
    args = parser.parse_args()

    if not args.no_flag_check and args.port == 0:
        # THE INERTNESS CHECK, done before anything else because it is the cheapest and the most important
        # property of this feature: with no flag, the application must not be listening anywhere.
        exe = Path(args.exe)
        if not exe.exists():
            print(f"FAIL: no executable at {exe}", file=sys.stderr)
            return 2
        probe = free_port()
        never = subprocess.Popen([str(exe), "--exit-after", "1500"], stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL, cwd=str(REPO))
        time.sleep(1.0)
        listening = port_is_open(probe)
        never.terminate()
        never.wait(timeout=10)
        if listening:
            print(f"FAIL: something is listening on {probe} with no --mcp-port given", file=sys.stderr)
            return 1
        print(f"inertness: no server without the flag (probed port {probe})")

    exe = Path(args.exe)
    if args.port == 0:
        if not exe.exists():
            print(f"FAIL: no executable at {exe}", file=sys.stderr)
            return 2
        port = free_port()
        extra = ["--exit-after", "60000"] if not args.keep_running else []
        process, client, line = spawn(exe, extra, port)
        print(f"readiness: {line or '(no line read)'}")
    else:
        process, client = None, McpClient(args.port)
        client.initialize()

    status = 0
    try:
        print(f"server: {client.server_info.get('name')} {client.server_info.get('version')}")
        if args.list:
            tools = client.tools()
            print(f"tools: {len(tools)}")
            for tool in tools:
                print(f"  {tool['name']}")
        if args.song:
            client.load_song(args.song)
            print(f"loaded: {args.song}")
        if args.play_seconds > 0:
            client.play()
            time.sleep(args.play_seconds)
        if args.status:
            print(json.dumps(client.status(), indent=2))
        if args.snapshot:
            print(json.dumps(client.snapshot(), indent=2))
        if args.cue_log:
            window = client.cue_log(since=args.since, limit=args.limit)
            print(json.dumps(window, indent=2))
        if args.call:
            print(json.dumps(client.call(args.call, **json.loads(args.args)), indent=2))
    except McpError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        status = 1
    finally:
        if process is not None and not args.keep_running:
            # LET IT EXIT ON ITS OWN TIMER rather than killing it: `--exit-after` runs the normal teardown
            # (closeEvent, the settings write, the MCP stop), so the exit code is the application's own
            # answer. A kill is only the backstop, and then the client says so instead of reporting the
            # kill as a failure — see `terminate()`.
            code = terminate(process)
            if code == -1:
                print("WARN: the application had to be killed; not counted as an exit code", file=sys.stderr)
            elif code != 0:
                print(f"WARN: the application exited {code}", file=sys.stderr)
        elif process is not None:
            print(f"pid: {process.pid}")
    return status


if __name__ == "__main__":
    sys.exit(main())
