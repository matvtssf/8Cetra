#!/usr/bin/env python3
"""psf_mcp_client.py -- drive PSF-SPU-Player's MCP server over stdio.

Promoted from `scratch/psfmcp-recon/mcp_client.py` (verified during the PSF-SPU-Player
recon) into `tools/` because `tools/psf_trace.ps1` depends on it. It is a small,
dependency-free client that speaks the server's newline-delimited JSON-RPC directly,
so the server's five tools can be exercised without any MCP host process.

The server itself lives in the PSF-SPU-Player checkout and is NOT part of this
repository; `--mcp-server` / `AKSEQ_SPU_MCP_SERVER` point at it. Background:
C:\\AI_Work\\PSF-SPU-Player\\MCP-BUILD.md.

Usage
-----
    python tools/psf_mcp_client.py --song "FF7PSF\\101 The Prelude.minipsf" --summary
    python tools/psf_mcp_client.py --song "<path>" --all --out scratch/verify/all.json

Environment
-----------
Both variables matter when the PSF-SPU-Player checkout is not writable, which is the
normal case for an agent:

    AKSEQ_SPU_CACHE       where the server may write its .jsonl trace cache.
                          Defaulted below to scratch/verify/psf-cache if unset, so a
                          bare invocation does not try to write into the checkout.
    PSF_SPU_MCP_STATUS    where the liveness heartbeat file goes. `tools/psf_trace.ps1`
                          sets both; a bare run only gets the cache default.

Exit codes: 0 ok | 1 a tool or transport failure | 2 bad arguments.
"""
import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(HERE)

# The PSF-SPU-Player checkout. Override with AKSEQ_PSF_PLAYER if it moves.
PLAYER_REPO = os.environ.get("AKSEQ_PSF_PLAYER", r"C:\AI_Work\PSF-SPU-Player")
SERVER = os.environ.get(
    "AKSEQ_SPU_MCP_SERVER", os.path.join(PLAYER_REPO, "tools", "mcp_server.py"))
PROTOCOL = "2024-11-05"


def _default_cache_dir():
    """Keep the server's writes out of the (often read-only) player checkout."""
    cache = os.environ.get("AKSEQ_SPU_CACHE")
    if cache:
        return cache
    cache = os.path.join(REPO_ROOT, "scratch", "verify", "psf-cache")
    os.environ["AKSEQ_SPU_CACHE"] = cache
    os.makedirs(cache, exist_ok=True)
    return cache


class ToolError(RuntimeError):
    """A tool-level failure (MCP isError) as opposed to a transport failure."""


class McpClient:
    """Minimal MCP stdio client: spawn, initialize, call tools."""

    def __init__(self, server=SERVER, python=None):
        if not os.path.isfile(server):
            raise ToolError("MCP server not found: %s\n"
                            "Set AKSEQ_SPU_MCP_SERVER or AKSEQ_PSF_PLAYER. See "
                            "the PSF-SPU-Player repository's MCP-BUILD.md." % server)
        _default_cache_dir()
        self.server = server
        self.proc = subprocess.Popen(
            [python or sys.executable, server],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1,
        )
        self._id = 0
        self._rpc("initialize", {
            "protocolVersion": PROTOCOL,
            "capabilities": {},
            "clientInfo": {"name": "akseq-psf-trace", "version": "1.0"},
        })
        self._notify("notifications/initialized", {})

    def _write(self, obj):
        self.proc.stdin.write(json.dumps(obj) + "\n")
        self.proc.stdin.flush()

    def _notify(self, method, params):
        self._write({"jsonrpc": "2.0", "method": method, "params": params})

    def _rpc(self, method, params):
        """Send a request and read until the matching id comes back."""
        self._id += 1
        want = self._id
        self._write({"jsonrpc": "2.0", "id": want, "method": method, "params": params})
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise RuntimeError("server closed the stream (stderr: %s)"
                                   % self.stderr()[:500])
            line = line.strip()
            if not line:
                continue
            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                continue  # not JSON-RPC; skip rather than die
            if msg.get("id") == want:
                if "error" in msg:
                    raise RuntimeError("rpc error: %s" % msg["error"])
                return msg["result"]

    def tools(self):
        return self._rpc("tools/list", {})["tools"]

    def call(self, name, **args):
        """Call one tool; return the decoded JSON payload.

        The server returns MCP content blocks whose text is JSON. A tool-level
        failure arrives as isError, surfaced as ToolError so the caller can tell it
        apart from a transport failure.
        """
        res = self._rpc("tools/call", {"name": name, "arguments": args})
        text = "".join(b.get("text", "") for b in res.get("content", []))
        if res.get("isError"):
            raise ToolError("%s: %s" % (name, text.strip()))
        try:
            return json.loads(text)
        except json.JSONDecodeError:
            return {"_raw": text}

    def stderr(self):
        try:
            from win_close import post_close
            if not post_close(self.proc, timeout=10):
                self.proc.terminate()
            return self.proc.stderr.read()
        except Exception:
            return ""

    def close(self):
        # AUDIT 04 S-14: ask the app to close first; terminate() is TerminateProcess on Windows.
        try:
            from win_close import post_close
            if post_close(self.proc, timeout=10):
                return
        except Exception:
            pass
        try:
            self.proc.terminate()
            self.proc.wait(timeout=10)
        except Exception:
            try:
                self.proc.kill()
            except Exception:
                pass


def summary(song, seconds=12.0, client=None):
    """Voice/pitch summary of one song, as a plain dict (JSON-serialisable)."""
    own = client is None
    c = client or McpClient()
    try:
        out = {"song": song, "seconds": seconds}
        out["open_song"] = c.call("open_song", song=song, seconds=seconds)
        lv = c.call("list_voices", song=song, seconds=seconds)
        out["list_voices"] = lv

        # Follow the busiest voice that actually carries a slide.
        voices = lv.get("voices") or lv.get("result") or []
        if isinstance(voices, dict):
            voices = voices.get("voices", [])
        sliding = [v for v in voices if isinstance(v, dict) and v.get("pitch_changed")]
        sliding.sort(key=lambda v: v.get("pitch_writes", 0), reverse=True)
        out["top_sliding_voice"] = sliding[0] if sliding else None
        if sliding:
            out["pitch_trajectory"] = c.call(
                "pitch_trajectory", song=song, voice=sliding[0]["voice"],
                seconds=seconds, max_points=32)
        return out
    finally:
        if own:
            c.close()


def main():
    ap = argparse.ArgumentParser(
        description="drive the PSF-SPU-Player MCP server over stdio")
    ap.add_argument("--song", required=True,
                    help="fixture filename (found in AKSEQ_FF7PSF) or a full path")
    ap.add_argument("--seconds", type=float, default=12.0)
    ap.add_argument("--voice", type=int)
    ap.add_argument("--at", type=float, default=None, help="snapshot_at seconds")
    ap.add_argument("--all", action="store_true", help="call all five tools")
    ap.add_argument("--summary", action="store_true", help="compact JSON summary")
    ap.add_argument("--out", help="write JSON here instead of stdout")
    ap.add_argument("--mcp-server", default=SERVER,
                    help="path to the player's tools/mcp_server.py")
    a = ap.parse_args()

    if not (a.summary or a.all):
        ap.error("pick --summary or --all")

    try:
        c = McpClient(server=a.mcp_server)
    except ToolError as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 1

    try:
        if a.summary:
            payload = summary(a.song, a.seconds, client=c)
        else:
            payload = {
                "open_song": c.call("open_song", song=a.song, seconds=a.seconds),
                "list_voices": c.call("list_voices", song=a.song, seconds=a.seconds),
                "pitch_trajectory": c.call(
                    "pitch_trajectory", song=a.song,
                    voice=a.voice if a.voice is not None else 7, seconds=a.seconds,
                    max_points=8),
                "register_writes": c.call(
                    "register_writes", song=a.song, reg="PITCH",
                    voice=a.voice if a.voice is not None else 0,
                    seconds=a.seconds, max_rows=5),
                "snapshot_at": c.call(
                    "snapshot_at", song=a.song, at_seconds=a.at or 1.0,
                    seconds=a.seconds),
            }
    except (ToolError, RuntimeError) as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        c.close()
        return 1
    finally:
        try:
            c.close()
        except Exception:
            pass

    text = json.dumps(payload, indent=2)
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, "w", encoding="utf-8") as fh:
            fh.write(text)
        print("wrote %s (%d bytes)" % (a.out, len(text)))
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
