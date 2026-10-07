"""Does the MCP surface return the SAME NUMBERS the CLIs do?

A wrapper that silently changes the answer is worse than no wrapper, so every tool is checked against
the CLI it wraps, on the same fixture, and this script exits non-zero on any disagreement:

    python tools/vgmref/mcp_check.py

  akao_sweep             vs  vgmcompare.py --sweep             (the headline figure: 0 of 90)
  akao_compare           vs  vgmcompare.py --summary           (divergent track count)
  akao_expand_check      vs  expand_check.py                   (the result line)
  akao_reference_events  vs  vgmcompare.py --out <csv>         (visit rows in the reference CSV)
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SONG = "FF7PSF/111 Fanfare.minipsf"
MAX_EVENTS = "4000"

failures: list[str] = []
checks = 0


def check(what: str, got, want) -> None:
    global checks
    checks += 1
    if got == want:
        print(f"  [ ok ] {what}")
    else:
        failures.append(f"{what}: got {got!r}, want {want!r}")
        print(f"  [FAIL] {what}: got {got!r}, want {want!r}")


def cli(*args: str) -> str:
    proc = subprocess.run([sys.executable, *args], cwd=REPO, capture_output=True, text=True)
    if proc.returncode not in (0, 1):  # these tools return 1 to mean "divergence", which is a result
        raise RuntimeError(f"{args[0]} exited {proc.returncode}: {proc.stderr}")
    return proc.stdout


class Server:
    """The MCP stdio transport, driven directly so the check needs no SDK either."""

    def __init__(self) -> None:
        self.proc = subprocess.Popen([sys.executable, str(HERE / "mcp_server.py")], cwd=REPO,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                                     encoding="utf-8")
        self.next_id = 0

    def send(self, method: str, params=None, notification: bool = False):
        message = {"jsonrpc": "2.0", "method": method}
        if not notification:
            self.next_id += 1
            message["id"] = self.next_id
        if params is not None:
            message["params"] = params
        self.proc.stdin.write(json.dumps(message) + "\n")
        self.proc.stdin.flush()
        return None if notification else self.await_id(message["id"])

    def await_id(self, message_id: int):
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise RuntimeError("the MCP server closed its output")
            response = json.loads(line)
            if response.get("id") == message_id:
                return response

    def tool(self, name: str, arguments: dict) -> dict:
        response = self.send("tools/call", {"name": name, "arguments": arguments})
        if "error" in response:
            raise RuntimeError(f"{name}: {response['error']}")
        result = response["result"]
        text = result["content"][0]["text"]
        if result.get("isError"):
            raise RuntimeError(f"{name} reported an error: {text}")
        return json.loads(text)

    def close(self) -> None:
        self.proc.stdin.close()
        self.proc.wait(timeout=30)


def main() -> int:
    server = Server()
    try:
        handshake = server.send("initialize", {"protocolVersion": "2024-11-05",
                                               "capabilities": {},
                                               "clientInfo": {"name": "mcp_check", "version": "1"}})
        print(f"server: {handshake['result']['serverInfo']['name']} "
              f"protocol {handshake['result']['protocolVersion']}")
        server.send("notifications/initialized", notification=True)

        listed = [t["name"] for t in server.send("tools/list")["result"]["tools"]]
        print("\n[1] tools/list")
        check("the four tools are exposed", sorted(listed),
              sorted(["akao_reference_events", "akao_compare", "akao_sweep", "akao_expand_check"]))

        print("\n[2] akao_sweep vs vgmcompare.py --sweep")
        swept = server.tool("akao_sweep", {"dir": "FF7PSF", "max": int(MAX_EVENTS),
                                           "mode": "align-single-pass"})
        cli_sweep = cli("tools/vgmref/vgmcompare.py", "--sweep", "FF7PSF", "--max", MAX_EVENTS,
                        "--align-single-pass")
        cli_line = next(ln.strip() for ln in cli_sweep.splitlines() if ln.startswith("sweep result:"))
        check("the sweep result line matches the CLI", swept["result_line"], cli_line)
        check("the divergent count matches the CLI", swept["divergent"], int(cli_line.split()[2]))
        check("the file count matches the CLI", swept["files"], int(cli_line.split()[4]))
        print(f"      MCP path says: {swept['result_line']}")

        print("\n[3] akao_compare vs vgmcompare.py --summary, BOTH modes")
        # The first version of this check compared the tool's DEFAULT (align-single-pass) against a CLI
        # run with no --align-single-pass, i.e. unroll mode, and "failed" on a mode mismatch rather than
        # a wrapper bug. The mode has to be named on both sides or the numbers mean different things.
        for mode, cli_flag in (("align-single-pass", "--align-single-pass"), ("unroll", None)):
            # The mode is passed EXPLICITLY on both sides. Leaving it off one side is how the first two
            # versions of this check "failed" on a mode mismatch rather than on a wrapper bug.
            compared = server.tool("akao_compare", {"file": SONG, "max": int(MAX_EVENTS),
                                                    "mode": mode})
            cli_args = ["tools/vgmref/vgmcompare.py", SONG, "--max", MAX_EVENTS, "--summary"]
            if cli_flag:
                cli_args.append(cli_flag)
            cli_summary = cli(*cli_args)
            cli_result = next(ln.strip() for ln in cli_summary.splitlines()
                              if ln.startswith("result["))
            cli_bad = int(re.search(r"\((\d+) track", cli_result).group(1))
            check(f"[{mode}] the divergent track count matches the CLI",
                  compared["divergent_tracks"], cli_bad)
            check(f"[{mode}] the summary text is the CLI's own",
                  compared["stdout"].strip(), cli_summary.strip())
            print(f"      {mode}: {cli_result}")

        print("\n[4] akao_expand_check vs expand_check.py")
        expanded = server.tool("akao_expand_check", {"file": SONG, "max": int(MAX_EVENTS)})
        cli_expand = cli("tools/vgmref/expand_check.py", SONG, "--max", MAX_EVENTS)
        cli_expand_line = next(ln.strip() for ln in cli_expand.splitlines()
                               if ln.startswith("result:"))
        check("the expansion result line matches the CLI", expanded["result_line"], cli_expand_line)
        check("the expansion stdout is the CLI's own", expanded["stdout"].strip(), cli_expand.strip())

        print("\n[5] akao_reference_events vs the reference CSV (vgmcompare.py --out)")
        reference = server.tool("akao_reference_events", {"file": SONG, "max": int(MAX_EVENTS)})
        with tempfile.TemporaryDirectory() as scratch:
            csv_path = Path(scratch) / "ref.csv"
            cli("tools/vgmref/vgmcompare.py", SONG, "--max", MAX_EVENTS, "--out", str(csv_path))
            rows = [ln for ln in csv_path.read_text(encoding="utf-8").splitlines() if ln.strip()]
            data_rows = len(rows) - 1  # the first line is the header
        visits = sum(t["visits"] for t in reference["tracks_detail"])
        check("the reference visit count matches the CLI CSV", visits, data_rows)
        check("every track is reported", len(reference["tracks_detail"]), reference["tracks"])
    finally:
        server.close()

    print(f"\nchecks: {checks - len(failures)} passed, {len(failures)} failed")
    if failures:
        for line in failures:
            print(f"  {line}")
        return 1
    print("the MCP surface returns the CLIs' numbers")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
