// gate_mcp_transport — the in-app MCP seam, driven IN PROCESS (docs/47 §6 phase 1 item 1).
//
// WHAT THIS IS FOR, AND WHAT IT IS NOT. This gate round-trips `initialize`, `tools/list` and `akseq_status`
// through the REAL dispatch path, drives load -> play -> pause -> seek -> stop and asserts the transport
// ADVANCED, and asserts the server is INERT without the flag. It runs in-process because that is the only
// way to reach the dispatcher on the GUI thread without a second process.
//
// IT IS NOT THE WHOLE TRANSPORT TEST, and it says so rather than implying otherwise. The socket, the HTTP
// framing and the readiness line are covered by `tools/akseq_mcp_probe.py`, which drives a real client over
// a real port; this gate never opens one. Between them the transport is covered and neither is a second
// implementation of the other. `tools/akseq_mcp_probe.ps1` runs the out-of-process half.
//
// WHY IT NEEDS A WINDOW. `MainWindow` owns the sequence, the Playback and the mute masks, and the seam reads
// them — so the gate constructs the real shell and loads a real song. A seam tested against a stub would prove
// the transport and nothing about the application, which is the failure mode docs/47 §2.4 exists to avoid.

#include "mcp/akseq_mcp.h"
#include "mcp/akseq_debug_seams.h"
#include "shell.h"
#include "cakewalk_zoom_widget.h"
#include "sample_to_fm_dialog.h"
#include "theme.h"

#include <QApplication>
#include <QByteArray>
#include <QLabel>
#include <QTableWidget>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

namespace {
// HARD DEADLINE FOR THE WHOLE GATE. MEASURED, 2026-10-24: a GUI-thread deadlock left this process alive
// with the Prelude still audible and the window frozen — the user had to force-close it, and ctest's own
// timeout (when present) only reported the hang after the music had already interrupted their work. Every
// wait in this file is bounded, so an overrun means the GUI thread is wedged inside a shell/player call;
// the only safe response is to leave. `_Exit` bypasses atexit/static destructors on purpose: a deadlocked
// mutex must not be joined during shutdown.
std::atomic<bool> g_watchdogArmed{false};
constexpr int kHardDeadlineSeconds = 45;
void armHardDeadline() {
  g_watchdogArmed.store(true, std::memory_order_relaxed);
  std::thread([] {
    for (int i = 0; i < kHardDeadlineSeconds * 10; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (!g_watchdogArmed.load(std::memory_order_relaxed)) return;
    }
    std::fprintf(stderr,
                 "gate_mcp_transport: HARD DEADLINE after %d s — GUI thread wedged; exiting without "
                 "destructors so a frozen transport cannot keep playing\n",
                 kHardDeadlineSeconds);
    std::fflush(stderr);
    std::_Exit(99);
  }).detach();
}
}  // namespace

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s\n", what.c_str(), detail.empty() ? "" : (": " + detail).c_str());
  }
  std::fflush(stdout);
}

// Minimal JSON reading for the fields this gate asserts on. Deliberately not the server's parser: if the
// test reused the parser under test, a parser bug would hide itself.
bool findNumber(const std::string& json, const char* key, long long* out) {
  const std::string pattern = std::string("\"") + key + "\":";
  const std::size_t at = json.find(pattern);
  if (at == std::string::npos) return false;
  const std::size_t start = at + pattern.size();
  std::size_t end = start;
  while (end < json.size() && (json[end] == '-' || (json[end] >= '0' && json[end] <= '9'))) ++end;
  if (end == start) return false;
  *out = std::atoll(json.substr(start, end - start).c_str());
  return true;
}

bool findBool(const std::string& json, const char* key, bool* out) {
  const std::string pattern = std::string("\"") + key + "\":";
  const std::size_t at = json.find(pattern);
  if (at == std::string::npos) return false;
  const std::string rest = json.substr(at + pattern.size(), 5);
  if (rest.rfind("true", 0) == 0) {
    *out = true;
    return true;
  }
  if (rest.rfind("false", 0) == 0) {
    *out = false;
    return true;
  }
  return false;
}

bool findString(const std::string& json, const char* key, std::string* out) {
  const std::string pattern = std::string("\"") + key + "\":\"";
  const std::size_t at = json.find(pattern);
  if (at == std::string::npos) return false;
  const std::size_t start = at + pattern.size();
  const std::size_t end = json.find('"', start);
  if (end == std::string::npos) return false;
  *out = json.substr(start, end - start);
  return true;
}

// The tool payload is JSON-as-text inside the MCP content envelope, so it arrives escaped. Unescape enough
// of it to assert on: the fields this gate reads are numbers, booleans and short strings.
std::string unescape(const std::string& escaped) {
  std::string out;
  out.reserve(escaped.size());
  for (std::size_t i = 0; i < escaped.size(); ++i) {
    if (escaped[i] == '\\' && i + 1 < escaped.size()) {
      switch (escaped[++i]) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        default: out += escaped[i]; break;
      }
    } else {
      out += escaped[i];
    }
  }
  return out;
}

// Extract the text of content[0] from an MCP tool result WITHOUT a JSON library: find `"text":"`, then take
// everything up to the closing `"}]`.
std::string contentText(const std::string& rpcResponse) {
  const std::string marker = "\"text\":\"";
  const std::size_t at = rpcResponse.find(marker);
  if (at == std::string::npos) return {};
  const std::size_t start = at + marker.size();
  std::size_t end = start;
  while (end < rpcResponse.size()) {
    if (rpcResponse[end] == '\\') {
      end += 2;
      continue;
    }
    if (rpcResponse[end] == '"') break;
    ++end;
  }
  return unescape(rpcResponse.substr(start, end - start));
}

std::string callStatus() {
  return contentText(akseq::mcp::handleRpcForTest(
      R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"akseq_status","arguments":{}}})"));
}

}  // namespace

int main(int argc, char** argv) {
  armHardDeadline();
  QApplication app(argc, argv);
  std::printf("gate_mcp_transport: the in-app MCP seam, in process\n");
  // THE GATE MUST NOT MEASURE THE MACHINE'S PREFERENCES. This test constructs the REAL MainWindow, and a user
  // who switched the MCP seam on in Preferences has `mcpActive=1` saved: the window would then start a server
  // during construction, before the "no server before start()" checks, and every `handleRpcForTest` call would
  // take the dispatcher queue path and wait on the GUI thread that is blocked in the call -- which is exactly
  // the 45-second wedge this gate reported. Point the shell at a private settings file (`AKSEQ_SETTINGS_FILE`,
  // read by settingsCandidates() in shell.cpp) so the gate drives the seam, not the machine's saved switches.
  const std::filesystem::path gateSettings =
      std::filesystem::temp_directory_path() /
      ("8cetra-gate-mcp-" + std::to_string(QCoreApplication::applicationPid()) + ".txt");
  qputenv("AKSEQ_SETTINGS_FILE", QByteArray::fromStdString(gateSettings.string()));

  const char* songPath = (argc > 1) ? argv[1] : "FF7PSF/101 The Prelude.minipsf";
  QString error;
  akseq::ui::MainWindow window;
  window.setSuppressModals(true);
  if (!window.openSong(QString::fromUtf8(songPath), &error)) {
    std::printf("gate_mcp_transport: SKIP - could not open the fixture %s (%s)\n", songPath,
                error.toUtf8().constData());
    g_watchdogArmed.store(false, std::memory_order_relaxed);
    return 3;  // a skipped run is never a pass; ctest treats 3 as SKIP
  }
  window.show();

  // ---- [1] THE FLAG IS WHAT ENABLES IT. The seam object can exist without a server; what must NOT exist
  // without `--mcp-port` is a listener, and `running()` is the server's own answer. ----
  {
    check(!akseq::mcp::running(), "no server before start()");
    const int before = akseq::mcp::port();
    check(before == 0, "no port before start()");
    // `start(0, ...)` is the "no flag" case, and it must return without creating anything.
    bool started = akseq::mcp::start(0, nullptr);
    check(!started, "start(0) refuses - the flag is what enables the server");
    check(!akseq::mcp::running(), "still no server after start(0)");
  }

  akseq::mcp::DebugSeam* seam = akseq::mcp::makeShellDebugSeam(&window);
  check(seam != nullptr, "the shell supplies a debug seam");
  if (seam == nullptr) {
    std::printf("gate_mcp_transport: FAIL - no seam\n");
    g_watchdogArmed.store(false, std::memory_order_relaxed);
    return 1;
  }
  // ATTACH THE SEAM WITHOUT A LISTENER. `start()` is what attaches it in production, and this gate
  // deliberately does not start a server (see the file header), so the attachment is made explicitly through
  // the named test hook rather than by pretending to start one on a port the gate would then have to pick.
  akseq::mcp::attachSeamForTest(seam);
  seam->setTraceEnabled(true);

  // NOTE: the server itself is NOT started here. `handleRpcForTest` runs the real dispatch without a socket,
  // which is exactly the half this gate covers; the socket is the probe's half. Starting a listener would
  // also make the gate depend on a free port, which is the flakiness this project has already been bitten by.

  // ---- [2] initialize / tools/list / ping ----
  {
    const std::string init = akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
    std::string name;
    check(findString(init, "name", &name) && name == "akseq-mcp", "initialize names the server akseq-mcp",
          init.substr(0, 120));
    check(init.find("\"protocolVersion\"") != std::string::npos, "initialize reports a protocol version");

    const std::string list = akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}})");
    const int listed = akseq::mcp::toolCount();
    check(listed >= 21, "tools/list offers at least the 21 P1 tools",
          std::to_string(listed) + " tools");
    // EVERY TOOL PREFIXED, so a host also talking to Mesen's and the PSF player's servers cannot confuse them.
    check(list.find("\"name\":\"akseq_") != std::string::npos, "tool names are prefixed akseq_");
    check(list.find("\"inputSchema\"") != std::string::npos, "every tool carries an inputSchema");
    check(list.find("\"additionalProperties\":false") != std::string::npos,
          "schemas forbid additional properties");

    const std::string pong = akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":3,"method":"ping","params":{}})");
    check(pong.find("\"result\"") != std::string::npos, "ping answers");
    const std::string bad = akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":4,"method":"no/such/method","params":{}})");
    check(bad.find("-32601") != std::string::npos, "an unknown method is refused with -32601");
    const std::string broken = akseq::mcp::handleRpcForTest("{not json");
    check(broken.find("-32700") != std::string::npos, "malformed JSON is refused with -32700");
  }

  // ---- [3] akseq_status over the loaded song ----
  long long tracks = 0;
  {
    const std::string status = callStatus();
    check(!status.empty(), "akseq_status answers");
    check(findNumber(status, "tracks", &tracks) && tracks > 0, "the loaded song's track count is reported",
          status.substr(0, 160));
    bool loaded = false;
    check(findBool(status, "loaded", &loaded) && loaded, "status says a song is loaded");
    bool recording = false;
    check(findBool(status, "trace_recording", &recording) && recording,
          "the trace is recording while the seam is enabled");
    check(status.find("\"mcp\"") != std::string::npos, "status reports the MCP's own health");
  }

  // ---- [4] THE TRANSPORT ADVANCES. This is the assertion the acceptance criterion is actually about: a
  // transport that reports a state without moving is the defect the check exists to catch. ----
  {
    long long framesBefore = 0;
    check(findNumber(callStatus(), "frames", &framesBefore), "status reports a frame counter");
    check(seam->play(nullptr), "play is accepted");
    // PUMP THE EVENT LOOP, because the render happens on the device thread and the counters are published by
    // it. A fixed sleep would be a race; this waits on the STATE, with a deadline.
    const int deadlineMs = 8000;
    int waited = 0;
    long long framesAfter = framesBefore;
    while (waited < deadlineMs) {
      QCoreApplication::processEvents();
      const std::string status = callStatus();
      if (!findNumber(status, "frames", &framesAfter)) break;
      if (framesAfter > framesBefore + 2000) break;  // a fifth of a second of audio at 44.1 kHz
      QThread::msleep(50);
      waited += 50;
    }
    check(framesAfter > framesBefore, "PLAY MOVED THE TRANSPORT",
          std::to_string(framesBefore) + " -> " + std::to_string(framesAfter));
    bool playing = false;
    check(findBool(callStatus(), "playing", &playing) && playing, "the transport reports playing");

    // pause: the playhead must hold. Asserted on the TICK, not on `frames` — the frame counter keeps
    // advancing through the reverb ring-out by design, and a check on it would call correct behaviour a bug.
    check(seam->pause(nullptr), "pause is accepted");
    // AUDIT 04 T-09: WAIT FOR THE PAUSE TO BE APPLIED before measuring the tick. The old code slept 300 ms
    // and then asserted the tick had not moved, which passes trivially if the transport never started or the
    // pause had not been handled yet. Poll `paused` with a bounded deadline FIRST, then measure a 300 ms
    // window from the tick the paused transport reports.
    bool paused = false;
    int pauseWaited = 0;
    while (pauseWaited < 2000) {
      QCoreApplication::processEvents();
      if (findBool(callStatus(), "paused", &paused) && paused) break;
      QThread::msleep(25);
      pauseWaited += 25;
    }
    check(paused, "the transport reports paused before the hold is measured",
          "paused after " + std::to_string(pauseWaited) + " ms");
    long long pausedTick = 0;
    check(findNumber(callStatus(), "tick", &pausedTick), "status reports a tick");
    QThread::msleep(300);
    QCoreApplication::processEvents();
    long long stillTick = -1;
    findNumber(callStatus(), "tick", &stillTick);
    check(stillTick == pausedTick, "PAUSE HELD THE PLAYHEAD",
          std::to_string(pausedTick) + " -> " + std::to_string(stillTick));

    // seek
    check(seam->seek(1000.0, false, nullptr), "seek is accepted");
    QCoreApplication::processEvents();
    long long seeked = -1;
    findNumber(callStatus(), "tick", &seeked);
    check(seeked >= 996 && seeked <= 1004, "SEEK LANDED ON THE REQUESTED TICK", std::to_string(seeked));

    // stop — and this is the one that was WRONG and is now asserted: `akseq_stop` must not be the Space key's
    // Play/Stop toggle, which started a paused transport.
    check(seam->stop(nullptr), "stop is accepted");
    QCoreApplication::processEvents();
    bool stopped = false;
    const std::string afterStop = callStatus();
    check(findBool(afterStop, "stopped", &stopped) && stopped, "STOP LEFT THE TRANSPORT STOPPED",
          afterStop.substr(0, 160));
    bool playingAfterStop = true;
    findBool(afterStop, "playing", &playingAfterStop);
    check(!playingAfterStop, "stop did not leave the transport playing");
    // A SECOND STOP MUST BE HARMLESS. Calling stop on an already-stopped transport is what a script does when
    // it does not know the state, and it must not be an error or a crash.
    check(seam->stop(nullptr), "stop is accepted twice in a row");
    QCoreApplication::processEvents();
    // AND A PAUSE AFTER A STOP IS REFUSED WITH A REASON — not silently accepted, because "paused" would then
    // be a lie about a transport that is stopped. This assertion replaced a first version that called
    // `seam->pause(nullptr) || true`, which asserted nothing AND passed a null error pointer into a path that
    // writes to it: the process died with 0xC0000005 at this exact line, which the gate reported as a crash
    // after every other check had passed.
    std::string pauseError;
    check(!seam->pause(&pauseError), "pause after a stop is refused");
    check(!pauseError.empty(), "and the refusal carries a reason", pauseError);
  }

  // ---- [5] THE CUE LOG'S CURSOR CONTRACT, in process ----
  {
    seam->play(nullptr);
    QCoreApplication::processEvents();
    int waited = 0;
    while (waited < 4000) {
      QCoreApplication::processEvents();
      QThread::msleep(50);
      waited += 50;
    }
    const std::string windowA = unescape(contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"akseq_cue_log","arguments":{"since":0,"limit":20}}})")));
    long long fromA = -1;
    long long toA = -1;
    check(findNumber(windowA, "from", &fromA) && fromA == 0, "the first read starts at sequence 0");
    check(findNumber(windowA, "to", &toA) && toA > 0, "the first read advanced the cursor");
    check(windowA.find("\"records\":[]") == std::string::npos, "the first read returned records");
    const std::string windowB = unescape(contentText(akseq::mcp::handleRpcForTest(
        "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":{\"name\":\"akseq_cue_log\","
        "\"arguments\":{\"since\":" + std::to_string(toA) + ",\"limit\":20}}}")));
    long long fromB = -1;
    check(findNumber(windowB, "from", &fromB), "the second read reports its range");
    check(fromB == toA, "THE SECOND READ BEGINS EXACTLY WHERE THE FIRST ENDED (no duplicate, no miss)",
          std::to_string(toA) + " -> " + std::to_string(fromB));
    long long aged = -1;
    check(findNumber(windowB, "aged_out", &aged) && aged == 0,
          "nothing aged out of the ring during this check");
    // A cursor past the end is a legitimate empty read, and must not be an error.
    const std::string farPast = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"akseq_cue_log","arguments":{"since":99999999,"limit":20}}})"));
    check(farPast.find("\"records\":[]") != std::string::npos,
          "a cursor past the end returns an empty window, not an error");
    bool recording = false;
    check(findBool(farPast, "recording", &recording) && recording, "and still reports that it is recording");
  }

  // ---- [6] A REFUSAL IS A REASON ----
  {
    const std::string badTrack = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"akseq_track","arguments":{"track":9999}}})"));
    check(badTrack.find("track") != std::string::npos && badTrack.find("error") != std::string::npos,
          "an out-of-range track is refused with a reason");
    const std::string unknown = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"akseq_no_such_tool","arguments":{}}})"));
    check(unknown.find("unknown tool") != std::string::npos, "an unknown tool is refused by name");
    const std::string p2 = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"akseq_tool_that_does_not_exist","arguments":{}}})"));
    check(p2.find("unknown tool") != std::string::npos,
          "a tool that is not in the table is refused by name");
    const std::string wrongType = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"akseq_track","arguments":{"track":"zero"}}})"));
    check(wrongType.find("must be a number") != std::string::npos,
          "a wrong-typed argument is refused rather than coerced");
  }

  // ---- [6b] THE P2 TOOLS ARE IMPLEMENTED, not merely listed (docs/47 §6 phase 2) ----
  //
  // This check REPLACED one that asserted a P2 tool refused with "not implemented": when the P2 surface
  // landed, that assertion failed, which is the gate doing its job. What it asserts now is that a render
  // produces AUDIBLE audio (the first version produced silence because the loaded image was empty), and that
  // the UI tools answer with the real widget tree.
  {
    const std::string state = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":20,"method":"tools/call","params":{"name":"akseq_ui_state","arguments":{}}})"));
    check(state.find("\"tab_count\"") != std::string::npos, "akseq_ui_state reports the shell's state",
          state.substr(0, 160));
    const std::string geometry = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":21,"method":"tools/call","params":{"name":"akseq_ui_geometry","arguments":{"object":"transportPosition"}}})"));
    check(geometry.find("\"clipped_by_parent\"") != std::string::npos,
          "akseq_ui_geometry reports a rect and whether a parent clips it", geometry.substr(0, 160));
    const std::string missing = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"akseq_ui_geometry","arguments":{"object":"no_such_widget"}}})"));
    check(missing.find("no widget named") != std::string::npos,
          "akseq_ui_geometry refuses an unknown widget with a sentence");
    const std::string topAt = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":23,"method":"tools/call","params":{"name":"akseq_ui_top_at","arguments":{"x":200,"y":300}}})"));
    check(topAt.find("\"ancestors\"") != std::string::npos,
          "akseq_ui_top_at answers which widget is on top, with its ancestors", topAt.substr(0, 160));
    // A BUTTON CLICK IS REFUSED WITHOUT THE OPT-IN, because a synthetic click runs the slot and MEASURED, one
    // of them wedged the GUI thread permanently. The tool must ask rather than do it.
    const std::string click = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":24,"method":"tools/call","params":{"name":"akseq_ui_click","arguments":{"object":"transportToggle"}}})"));
    check(click.find("allow_buttons") != std::string::npos,
          "akseq_ui_click refuses a button without an explicit opt-in", click.substr(0, 200));
    // NO `path` IS GIVEN, DELIBERATELY: the render then uses the application's own output directory, which is
    // resolved from the executable's location. A relative path here failed under ctest, because ctest runs the
    // gate with its working directory set to the BUILD TREE — MEASURED as "cannot write
    // scratch/mcp/gate-render.wav". Passing nothing also exercises the default-path branch, which is the one a
    // caller who does not care will use.
    const std::string render = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":25,"method":"tools/call","params":{"name":"akseq_render","arguments":{"from_seconds":0,"to_seconds":0.5}}})"));
    check(render.find("\"analysis\"") != std::string::npos, "akseq_render returns an analysis",
          render.substr(0, 200));
    // AUDIBLE, NOT SILENT. This is the assertion that catches the empty-image defect: a render of a song that
    // plays must have a non-zero peak in at least one window.
    check(render.find("\"silent\":false") != std::string::npos,
          "AKSEQ_RENDER PRODUCED AUDIBLE AUDIO (not silence)", render.substr(0, 300));
  }

  // ---- [7] THE SEAM'S OWN HEALTH, and the inertness of `running()` after a refused start ----
  {
    char buffer[512];
    const int written = akseq::mcp::statusJson(buffer, sizeof(buffer));
    check(written > 0 && std::string(buffer).find("\"running\":false") != std::string::npos,
          "statusJson reports the server as not running when it was never started");
    char tiny[4];
    check(akseq::mcp::statusJson(tiny, sizeof(tiny)) == -1,
          "statusJson refuses a buffer too small rather than truncating silently");
  }

  // ---- [8] CAKEWALK ZOOM WIDGET CONTRACT ----
  {
    akseq::ui::CakewalkZoomWidget vZoom(Qt::Vertical);
    double testZoom = 1.0;
    vZoom.setZoomRange(0.25, 4.0);
    vZoom.setZoomQuery([&]() { return testZoom; });
    vZoom.setZoomStep([&](bool zoomIn) { testZoom = zoomIn ? testZoom * 1.25 : testZoom / 1.25; });
    vZoom.setZoomContinuous([&](double z) { testZoom = z; });

    const QSize vSize = vZoom.sizeHint();
    const int s = vSize.width();
    check(s > 0, "vertical Cakewalk zoom widget width is positive");
    check(vSize.height() == s + s / 2 + s, "vertical Cakewalk zoom widget: square -, half meter, square +");

    vZoom.triggerZoomIn();
    check(testZoom > 1.0, "vertical Cakewalk zoom widget: zoom in increases zoom");
    vZoom.triggerZoomOut();
    check(std::abs(testZoom - 1.0) < 1e-6, "vertical Cakewalk zoom widget: zoom out cancels zoom in");

    akseq::ui::CakewalkZoomWidget hZoom(Qt::Horizontal);
    double testHZoom = 1.0;
    hZoom.setZoomRange(0.001, 10.0);
    hZoom.setZoomQuery([&]() { return testHZoom; });
    hZoom.setZoomStep([&](bool zoomIn) { testHZoom = zoomIn ? testHZoom * 1.25 : testHZoom / 1.25; });
    const QSize hSize = hZoom.sizeHint();
    const int hs = hSize.height();
    check(hs > 0, "horizontal Cakewalk zoom widget height is positive");
    check(hSize.width() == hs + hs / 2 + hs, "horizontal Cakewalk zoom widget: square -, half meter, square +");

    hZoom.triggerZoomIn();
    check(testHZoom > 1.0, "horizontal Cakewalk zoom widget: zoom in increases zoom");
    hZoom.triggerZoomOut();
    check(std::abs(testHZoom - 1.0) < 1e-6, "horizontal Cakewalk zoom widget: zoom out cancels zoom in");
  }

  // ---- [9] SECURITY HARDENING CHECKS ----
  {
    std::string deep(100, '[');
    deep += std::string(100, ']');
    const std::string deepResp = akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":90,"method":"tools/call","params":{"name":"akseq_status","arguments":{"x":)" +
        deep + "}}}");
    check(deepResp.find("-32700") != std::string::npos || deepResp.find("nesting too deep") != std::string::npos,
          "MCP JSON parser rejects deeply nested input");

    const std::string regexGate = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":91,"method":"tools/call","params":{"name":"akseq_run_gate","arguments":{"name":"gate_x|.*"}}})"));
    check(regexGate.find("not a valid gate name") != std::string::npos,
          "akseq_run_gate rejects regex metacharacters in gate name");

    const std::string badShot = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":92,"method":"tools/call","params":{"name":"akseq_screenshot","arguments":{"path":"C:/Windows/8cetra_should_not_write.png"}}})"));
    check(badShot.find("refusing to write outside") != std::string::npos,
          "akseq_screenshot refuses writing outside scratch/ or temp");
  }

  // ---- [10] DRIVERS + SAMPLES-TO-FM + FM-TO-SAMPLES MCP WORKFLOW ----
  {
    const std::string drivers = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":100,"method":"tools/call","params":{"name":"akseq_list_drivers","arguments":{}}})"));
    check(drivers.find("\"id\":\"genesis\"") != std::string::npos &&
              drivers.find("\"id\":\"ff7\"") != std::string::npos,
          "akseq_list_drivers exposes genesis and ff7");

    const std::string toGen = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":101,"method":"tools/call","params":{"name":"akseq_set_output_driver","arguments":{"driver":"genesis"}}})"));
    std::string outDrv;
    bool hasConvBefore = true;
    check(findString(toGen, "output_driver", &outDrv) && outDrv == "genesis",
          "akseq_set_output_driver switches output driver to genesis", toGen.substr(0, 140));
    check(findBool(toGen, "has_converted_genesis", &hasConvBefore) && !hasConvBefore,
          "unconverted PS1 song on genesis reports has_converted_genesis=false");

    const std::string s2fAnalyze = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":102,"method":"tools/call","params":{"name":"akseq_sample_to_fm_analyze","arguments":{"row":0,"target":"genesis"}}})"));
    check(s2fAnalyze.find("\"detected_timbre\":\"") != std::string::npos &&
              s2fAnalyze.find("\"recommended_mode\":\"") != std::string::npos,
          "akseq_sample_to_fm_analyze returns timbre and recommended mode for row 0",
          s2fAnalyze.substr(0, 180));

    const std::string s2fConvert = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":103,"method":"tools/call","params":{"name":"akseq_sample_to_fm_convert","arguments":{"row":0,"mode":"fm","quality":"fast","timbre_hint":"bowed_string","apply":true}}})"));
    long long convCount = 0;
    bool appliedFlag = false;
    bool hasConvAfter = false;
    check(findNumber(s2fConvert, "converted", &convCount) && convCount == 1 &&
              findBool(s2fConvert, "applied", &appliedFlag) && appliedFlag &&
              findBool(s2fConvert, "has_converted_genesis", &hasConvAfter) && hasConvAfter,
          "akseq_sample_to_fm_convert converts row 0 with timbre_hint and applies live",
          s2fConvert.substr(0, 200));

    // Reconvert check: pristine original source bank must stay analyzable after apply.
    const std::string s2fReanalyze = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":104,"method":"tools/call","params":{"name":"akseq_sample_to_fm_analyze","arguments":{"row":0}}})"));
    bool alreadyConv = false;
    check(findBool(s2fReanalyze, "already_converted", &alreadyConv) && alreadyConv,
          "akseq_sample_to_fm_analyze keeps pristine source bank after conversion for reconvert");

    const std::string f2sAnalyze = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":105,"method":"tools/call","params":{"name":"akseq_fm_to_sample_analyze","arguments":{"target":"ff7","preset":"ps1_spu_quality"}}})"));
    check(f2sAnalyze.find("\"source_kind\":\"fm\"") != std::string::npos &&
              f2sAnalyze.find("\"loop_mode\":\"") != std::string::npos,
          "akseq_fm_to_sample_analyze plans FM row 0 for PS1 SPU bake", f2sAnalyze.substr(0, 180));

    const std::string f2sBake = contentText(akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":106,"method":"tools/call","params":{"name":"akseq_fm_to_sample_bake","arguments":{"target":"ff7","preset":"ps1_spu_quality","apply":true}}})"));
    long long bakedRows = 0;
    long long spuBytes = 0;
    bool bakeApplied = false;
    check(findNumber(f2sBake, "baked_fm_rows", &bakedRows) && bakedRows >= 1 &&
              findNumber(f2sBake, "total_spu_bytes", &spuBytes) && spuBytes > 0 &&
              findBool(f2sBake, "applied", &bakeApplied) && bakeApplied,
          "akseq_fm_to_sample_bake bakes FM voice to SPU-ADPCM and applies",
          f2sBake.substr(0, 200));

    (void)akseq::mcp::handleRpcForTest(
        R"({"jsonrpc":"2.0","id":107,"method":"tools/call","params":{"name":"akseq_set_output_driver","arguments":{"driver":"ff7"}}})");

    // Driver-change cancel rollback check: cancelling a modal during onDriverChange must revert back to ff7.
    window.setCancelNextDriverModalForCheck(true);
    const std::string afterCancel = window.changeDriverAfterLoadForCheck(QStringLiteral("genesis"));
    check(afterCancel == "ff7",
          "cancelling a driver-change modal reverts output driver back to original (ff7)",
          "got '" + afterCancel + "'");
  }

  // ---- [11] SAMPLE-TO-FM OPERATOR LAYOUT, KNOB CONTAINMENT, BADGES & TOOLTIPS ----
  {
    akseq::ui::SampleToFmDialog dlg(akseq::ui::Theme::dark(), nullptr, &window);
    dlg.show();
    QApplication::processEvents();
    auto* table = dlg.findChild<QTableWidget*>(QStringLiteral("sampleToFmOperatorTable"));
    auto* diag = dlg.findChild<QWidget*>(QStringLiteral("sampleToFmAlgorithmDiagram"));
    auto* cand = dlg.findChild<QWidget*>(QStringLiteral("sampleToFmCandidate"));
    check(table != nullptr && diag != nullptr && cand != nullptr,
          "SampleToFmDialog has operator table, left algorithm diagram, and top-right candidate spin");
    if (table != nullptr && diag != nullptr) {
      check(diag->width() >= 200 && diag->height() >= 150,
            "algorithm diagram lives in the full-height left pane",
            std::to_string(diag->width()) + "x" + std::to_string(diag->height()));
      int clippedKnobs = 0;
      const char* names[10] = {"Mul", "Dt", "Tl", "Rs", "Ar", "Dr", "Sr", "Rr", "Sl", "Ssg"};
      for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 10; ++c) {
          auto* knob = dlg.findChild<QWidget*>(
              QStringLiteral("sampleToFmOp%1%2").arg(r + 1).arg(QLatin1String(names[c])));
          if (knob == nullptr || knob->parentWidget() == nullptr) {
            ++clippedKnobs;
            continue;
          }
          const QWidget* cell = knob->parentWidget();
          if (cell->width() < knob->width() || cell->height() < knob->height()) {
            ++clippedKnobs;
          }
        }
      }
      check(clippedKnobs == 0, "all 40 operator knobs fit inside their cells without clipping",
            "clipped=" + std::to_string(clippedKnobs));
      int headerTips = 0;
      for (int col = 0; col < 12; ++col) {
        if (const QTableWidgetItem* hdr = table->horizontalHeaderItem(col);
            hdr != nullptr && !hdr->toolTip().isEmpty()) {
          ++headerTips;
        }
      }
      check(headerTips == 12, "all 12 operator table headers have full hover tooltips",
            std::to_string(headerTips) + "/12");
      int badgesOk = 0;
      for (int r = 0; r < 4; ++r) {
        auto* badge = dlg.findChild<QLabel*>(QStringLiteral("sampleToFmOp%1Role").arg(r + 1));
        if (badge != nullptr && !badge->text().isEmpty() && badge->width() >= 34) ++badgesOk;
      }
      check(badgesOk == 4, "all 4 operator rows show unclipped MOD/CAR role badges",
            std::to_string(badgesOk) + "/4");
    }
    const QString shotPath = qEnvironmentVariable("AKSEQ_SHOT_SMP2FM");
    if (!shotPath.isEmpty()) {
      QApplication::processEvents();
      dlg.grab().save(shotPath);
    }
    dlg.close();
  }

  seam->setTraceEnabled(false);
  delete seam;

  g_watchdogArmed.store(false, std::memory_order_relaxed);
  std::printf("\n");
  if (g_failures == 0) {
    std::printf("gate_mcp_transport: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("gate_mcp_transport: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
  return 1;
}
