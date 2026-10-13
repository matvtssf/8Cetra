// akseq_mcp.h — loopback MCP (JSON-RPC 2.0 over HTTP) endpoint hosted by 8Cetra.
//
// See docs/47-mcp-and-debugging.md for the plan, the full tool reference and the diagnosis recipes.
//
// WHAT THIS IS. `POST /mcp` with `{"jsonrpc":"2.0","id":N,"method":"tools/call","params":{...}}` and the
// four methods `initialize` / `tools/list` / `tools/call` / `ping`. Server name `akseq-mcp`, every tool
// prefixed `akseq_` so a host also talking to Mesen's and the PSF player's servers cannot confuse them.
//
// THREADING CONTRACT (the one piece that needed real care — copied from the reference implementation's
// `tracker_mcp.h` lines 9-22, translated to Qt):
//
//   - The TRANSPORT thread owns the socket and the JSON. It NEVER touches a QWidget, the Player, the
//     sequence or the Playback: a widget may only be touched from the GUI thread, and the Player's
//     mutable state may only be touched by the thread that renders it (docs/03 §3.5).
//   - Every engine or UI call is enqueued as a job and the GUI thread is woken with
//     `QCoreApplication::postEvent`; the receiving QObject's `customEvent` drains the queue. That is the
//     Qt equivalent of the reference's message-only window + `WM_MCP_JOB`.
//   - The transport thread waits on a deadline (5 s by default, longer for the render/analyze tools) and
//     returns a STRUCTURED ERROR naming the timeout when the GUI thread does not answer. A wedged UI
//     thread must produce a client-visible failure, never a hung probe.
//   - Jobs are reference-counted, so a completion that arrives after a waiter has given up frees itself
//     instead of writing into a dead object.
//   - NOTHING HERE IS IN THE AUDIO CALLBACK. The callback writes into the Player's own preallocated trace
//     rings; this file only reads them, from the GUI thread.
//
// INERT BY DEFAULT. `start(port <= 0, ...)` returns immediately: no WSAStartup, no thread, no socket, no
// event object. `--mcp-port 0` and no flag are the same thing, which is what makes the seam free for a
// user who never asked for it.

#pragma once

#include "akseq_debug_seams.h"

#include <string>

namespace akseq::mcp {

// Start the server on 127.0.0.1:port. MUST be called on the GUI thread — the dispatcher QObject it
// creates lives there, and that is what makes rule 2 above true.
//
// Returns true when the listener is up. On failure the reason is on stdout and in `statusJson`'s
// `last_error`, and the application carries on unaffected: a debug seam that cannot start must not stop
// the product from running.
bool start(int port, DebugSeam* seam);

// Stop the server and release everything. Safe to call when never started. Closing the listener
// unblocks `accept()`, and anything still queued is drained so a waiter cannot be left waiting.
void stop();

// 1 while the listener thread is alive, for the status tool and for tests.
bool running();

// The listening port, or 0.
int port();

// Fill `buf` with a JSON status object:
//   {"running":bool,"port":N,"uptime_s":N,"requests":N,"jobs":N,"clients_active":N,"clients_total":N,
//    "last_error":"..."}
// Returns the number of bytes written excluding the NUL, or -1 when the buffer is too small.
int statusJson(char* buf, int cap);

// The one test hook. `handleRpcForTest` runs one JSON-RPC request through the REAL dispatch path and
// returns the response body, WITHOUT a socket, so a check can exercise `initialize`, `tools/list`,
// `tools/call` and the error cases in-process.
//
// IT RUNS ON THE CALLING THREAD, and with no server started it executes each tool DIRECTLY. That is the same
// execution the dispatcher would perform — the caller must be the GUI thread, which is where the dispatcher
// would have marshalled to — minus the hop and the deadline. With a server running, the normal queue-and-wait
// path is used instead, so the transport is exercised either way.
//
// IT IS NOT A SECOND IMPLEMENTATION: it calls exactly the function the HTTP handler calls. What it skips is
// the socket, the HTTP framing and the readiness line — which is why `tools/akseq_mcp_probe.py` still drives
// a real client over a real port, and this exists for the cases a port-based check cannot reach cheaply.
std::string handleRpcForTest(const std::string& requestBody);

// Attach the seam WITHOUT starting a server. `start()` attaches it as part of bringing the listener up; this
// is the in-process test path, where there is deliberately no socket. Calling it twice replaces the seam, so a
// check can point the same process at a different window.
//
// It exists as a named function rather than as an optional argument to `start` so that the ONLY way to attach
// a seam outside a running server is a call whose name says it is for tests — a production path that attached
// a seam with no listener would be a seam nobody could reach.
void attachSeamForTest(DebugSeam* seam);

// The number of tools `tools/list` will report. Exposed so a check can assert the surface did not shrink.
int toolCount();

}  // namespace akseq::mcp
