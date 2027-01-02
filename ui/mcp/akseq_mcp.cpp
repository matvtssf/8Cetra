// akseq_mcp.cpp — loopback MCP (JSON-RPC 2.0 over HTTP) endpoint for 8Cetra. See akseq_mcp.h and
// docs/47-mcp-and-debugging.md.
//
// STRUCTURE, so a reader can find things:
//   §1  small helpers        JSON escaping, string/number formatting
//   §2  a minimal JSON reader (objects, arrays, strings with escapes, numbers, literals)
//   §3  the tool table       name + inputSchema + description, each description stating its own limits
//   §4  the job queue        enqueue -> postEvent -> customEvent drains on the GUI thread -> deadline
//   §5  the tool dispatch    one function per tool, called on the GUI thread
//   §6  the JSON-RPC layer   initialize / tools/list / tools/call / ping
//   §7  the HTTP transport   request framing, loopback check, lifecycle
//
// PHASE 1 SCOPE (docs/47 §6): transport, state, trace, and the analysis wrappers. The P2 audio/UI tools
// are declared in tools/list and refused BY NAME by `DebugSeam::invoke`, so a client sees "not
// implemented in this build" rather than an empty success. That is deliberate: a tool listed and silently
// doing nothing is the failure mode this whole document is written against.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// NOMINMAX IS NOT OPTIONAL HERE. `windows.h` defines `min` and `max` as function-like macros, and
// `core/include/akseq/chip/spu_reverb.h` uses `std::max(...)` — so without this the macro eats the call,
// the brace after it is misparsed, and the compiler then reports a hundred cascading errors that look like
// a broken STL (`'uint8_t': is not a member of 'akseq::chip::spu::std'`) rather than one macro. The first
// error in the log is the only real one: `spu_reverb.h: illegal token on right side of '::'`.
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "akseq_mcp.h"

#include "akseq/play/player.h"

#include <QCoreApplication>
#include <QEvent>
#include <QObject>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#endif

namespace akseq::mcp {
namespace {

constexpr const char* kServerName = "akseq-mcp";
constexpr const char* kServerVersion = "0.1.0";
constexpr const char* kProtocolVersion = "2024-11-05";

// THE DEADLINES. 5 s is the reference implementation's number and the right one for a state read: a GUI
// thread that cannot answer a snapshot within 5 s is wedged, and the honest outcome is an error. The
// analysis wrappers decode and hash whole files, so they get their own, longer, DOCUMENTED deadline
// rather than being squeezed into the transport's — the tool description names it.
constexpr int kJobTimeoutMs = 5000;
constexpr int kAnalysisTimeoutMs = 60000;
constexpr std::size_t kMaxPendingJobs = 64;

// ============================================================================
// §1  small helpers
// ============================================================================

// ---- the server's own state. `g_seam` and the dispatcher live further down, with the queue. ----
std::atomic<bool> g_running{false};
std::atomic<long long> g_requests{0};
std::atomic<long long> g_jobs{0};
std::atomic<long long> g_clientsActive{0};
std::atomic<long long> g_clientsTotal{0};
int g_listenPort = 0;
std::uint64_t g_startTick = 0;

std::mutex g_errorMutex;
std::string g_errorText = "none";

void g_setError(const std::string& message) {
  std::lock_guard<std::mutex> lock(g_errorMutex);
  g_errorText = message.empty() ? "none" : message;
}
std::string g_lastError() {
  std::lock_guard<std::mutex> lock(g_errorMutex);
  return g_errorText;
}
std::uint64_t steadyMillis() {
  using namespace std::chrono;
  return static_cast<std::uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

std::uint64_t g_uptimeSeconds() {
  if (!g_running.load()) return 0;
  const std::uint64_t now = steadyMillis();
  return now > g_startTick ? (now - g_startTick) / 1000ULL : 0;
}

void jsonEscape(std::string& out, const std::string& s) {
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
}

void kvStr(std::string& o, const char* key, const std::string& v, bool comma = true) {
  o += '"';
  o += key;
  o += "\":\"";
  jsonEscape(o, v);
  o += comma ? "\"," : "\"";
}
void kvInt(std::string& o, const char* key, long long v, bool comma = true) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%lld", v);
  o += '"';
  o += key;
  o += "\":";
  o += buf;
  o += comma ? "," : "";
}
void kvUint(std::string& o, const char* key, unsigned long long v, bool comma = true) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%llu", v);
  o += '"';
  o += key;
  o += "\":";
  o += buf;
  o += comma ? "," : "";
}
void kvBool(std::string& o, const char* key, bool v, bool comma = true) {
  o += '"';
  o += key;
  o += "\":";
  o += v ? "true" : "false";
  o += comma ? "," : "";
}
// Six significant decimals is enough for seconds, Hz and semitones, and it keeps a snapshot small enough
// to read. The `%g` form avoids a trailing-zero wall.
void kvNum(std::string& o, const char* key, double v, bool comma = true) {
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%.6g", v);
  o += '"';
  o += key;
  o += "\":";
  o += buf;
  o += comma ? "," : "";
}
void kvRaw(std::string& o, const char* key, const std::string& raw, bool comma = true) {
  o += '"';
  o += key;
  o += "\":";
  o += raw;
  o += comma ? "," : "";
}

// ============================================================================
// §2  a minimal JSON reader
// ============================================================================
//
// Hand-written rather than pulled in: the repository has no JSON dependency and adding one to serve a
// debug seam would be a new shipped dependency for a few hundred lines of parsing (docs/47 §4 item 7).
// It handles what MCP and these tools actually use — objects, arrays, strings with escapes, numbers,
// true/false/null — and REJECTS what it does not understand rather than guessing, because a tool argument
// silently read as the wrong value is worse than a refusal.

struct Json {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string str;
  std::vector<Json> items;                  // Array
  std::vector<std::pair<std::string, Json>> fields;  // Object

  [[nodiscard]] const Json* find(const char* key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& f : fields) {
      if (f.first == key) return &f.second;
    }
    return nullptr;
  }
  [[nodiscard]] bool isNum() const { return type == Type::Number; }
  [[nodiscard]] bool isStr() const { return type == Type::String; }
};

class JsonParser {
 public:
  explicit JsonParser(const std::string& s) : s_(s) {}

  bool parse(Json* out) {
    skipWs();
    if (!value(out)) return false;
    skipWs();
    return i_ >= s_.size();  // trailing junk is a malformed request, not a partial one
  }

  [[nodiscard]] const std::string& error() const { return error_; }

 private:
  void skipWs() {
    while (i_ < s_.size() &&
           (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) {
      ++i_;
    }
  }
  void fail(const char* why) {
    if (error_.empty()) {
      char buf[128];
      std::snprintf(buf, sizeof(buf), "%s at offset %zu", why, i_);
      error_ = buf;
    }
  }
  bool value(Json* out) {
    if (i_ >= s_.size()) {
      fail("unexpected end of input");
      return false;
    }
    const char c = s_[i_];
    if (c == '{') return object(out);
    if (c == '[') return array(out);
    if (c == '"') {
      out->type = Json::Type::String;
      return string(&out->str);
    }
    if (c == 't' || c == 'f') {
      if (s_.compare(i_, 4, "true") == 0) {
        out->type = Json::Type::Bool;
        out->boolean = true;
        i_ += 4;
        return true;
      }
      if (s_.compare(i_, 5, "false") == 0) {
        out->type = Json::Type::Bool;
        out->boolean = false;
        i_ += 5;
        return true;
      }
      fail("bad literal");
      return false;
    }
    if (c == 'n') {
      if (s_.compare(i_, 4, "null") == 0) {
        out->type = Json::Type::Null;
        i_ += 4;
        return true;
      }
      fail("bad literal");
      return false;
    }
    return number(&out->number) ? (out->type = Json::Type::Number, true) : false;
  }
  bool object(Json* out) {
    if (depth_ >= kMaxDepth) {
      fail("nesting too deep");
      return false;
    }
    ++depth_;
    struct DepthGuard {
      int& d;
      ~DepthGuard() { --d; }
    } guard{depth_};
    out->type = Json::Type::Object;
    ++i_;  // '{'
    skipWs();
    if (i_ < s_.size() && s_[i_] == '}') {
      ++i_;
      return true;
    }
    for (;;) {
      skipWs();
      std::string key;
      if (i_ >= s_.size() || s_[i_] != '"') {
        fail("expected a key");
        return false;
      }
      if (!string(&key)) return false;
      skipWs();
      if (i_ >= s_.size() || s_[i_] != ':') {
        fail("expected ':'");
        return false;
      }
      ++i_;
      skipWs();
      Json v;
      if (!value(&v)) return false;
      out->fields.emplace_back(std::move(key), std::move(v));
      skipWs();
      if (i_ < s_.size() && s_[i_] == ',') {
        ++i_;
        continue;
      }
      if (i_ < s_.size() && s_[i_] == '}') {
        ++i_;
        return true;
      }
      fail("expected ',' or '}'");
      return false;
    }
  }
  bool array(Json* out) {
    if (depth_ >= kMaxDepth) {
      fail("nesting too deep");
      return false;
    }
    ++depth_;
    struct DepthGuard {
      int& d;
      ~DepthGuard() { --d; }
    } guard{depth_};
    out->type = Json::Type::Array;
    ++i_;  // '['
    skipWs();
    if (i_ < s_.size() && s_[i_] == ']') {
      ++i_;
      return true;
    }
    for (;;) {
      skipWs();
      Json v;
      if (!value(&v)) return false;
      out->items.push_back(std::move(v));
      skipWs();
      if (i_ < s_.size() && s_[i_] == ',') {
        ++i_;
        continue;
      }
      if (i_ < s_.size() && s_[i_] == ']') {
        ++i_;
        return true;
      }
      fail("expected ',' or ']'");
      return false;
    }
  }
  bool string(std::string* out) {
    ++i_;  // opening quote
    out->clear();
    while (i_ < s_.size()) {
      const char c = s_[i_++];
      if (c == '"') return true;
      if (c != '\\') {
        *out += c;
        continue;
      }
      if (i_ >= s_.size()) break;
      const char n = s_[i_++];
      switch (n) {
        case 'n': *out += '\n'; break;
        case 'r': *out += '\r'; break;
        case 't': *out += '\t'; break;
        case 'b': *out += '\b'; break;
        case 'f': *out += '\f'; break;
        case '"': *out += '"'; break;
        case '\\': *out += '\\'; break;
        case '/': *out += '/'; break;
        case 'u': {
          // Only the BMP, and only as UTF-8: a surrogate pair is decoded as two code points, which is
          // wrong for an astral character and right for every path and name this server handles. Said out
          // loud rather than silently mangled.
          if (i_ + 4 > s_.size()) {
            fail("truncated \\u escape");
            return false;
          }
          unsigned cp = 0;
          for (int k = 0; k < 4; ++k) {
            const char h = s_[i_ + static_cast<std::size_t>(k)];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
            else {
              fail("bad \\u escape");
              return false;
            }
          }
          i_ += 4;
          if (cp < 0x80) {
            *out += static_cast<char>(cp);
          } else if (cp < 0x800) {
            *out += static_cast<char>(0xC0 | (cp >> 6));
            *out += static_cast<char>(0x80 | (cp & 0x3F));
          } else {
            *out += static_cast<char>(0xE0 | (cp >> 12));
            *out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            *out += static_cast<char>(0x80 | (cp & 0x3F));
          }
          break;
        }
        default: fail("unknown escape"); return false;
      }
    }
    fail("unterminated string");
    return false;
  }
  bool number(double* out) {
    const std::size_t start = i_;
    if (i_ < s_.size() && (s_[i_] == '-' || s_[i_] == '+')) ++i_;
    while (i_ < s_.size() &&
           ((s_[i_] >= '0' && s_[i_] <= '9') || s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E' ||
            s_[i_] == '-' || s_[i_] == '+')) {
      ++i_;
    }
    if (i_ == start) {
      fail("expected a value");
      return false;
    }
    *out = std::atof(s_.substr(start, i_ - start).c_str());
    return true;
  }

  static constexpr int kMaxDepth = 64;
  const std::string& s_;
  std::size_t i_ = 0;
  int depth_ = 0;
  std::string error_;
};

// ---- typed lookups on a parsed argument object. A missing key and a wrong-typed key are distinguished:
// the first is often a default, the second is always a client bug and is reported. ----

bool argString(const Json& args, const char* key, std::string* out, bool required,
               std::string* error) {
  const Json* v = args.find(key);
  if (v == nullptr) {
    if (required) {
      *error = std::string("missing string '") + key + "'";
      return false;
    }
    return false;  // optional and absent: `out` untouched
  }
  if (!v->isStr()) {
    *error = std::string("'") + key + "' must be a string";
    return false;
  }
  *out = v->str;
  return true;
}

bool argNumber(const Json& args, const char* key, double* out, bool required, std::string* error) {
  const Json* v = args.find(key);
  if (v == nullptr) {
    if (required) {
      *error = std::string("missing number '") + key + "'";
      return false;
    }
    return false;
  }
  if (!v->isNum()) {
    *error = std::string("'") + key + "' must be a number";
    return false;
  }
  *out = v->number;
  return true;
}

bool argInt(const Json& args, const char* key, long long* out, bool required, std::string* error) {
  double d = 0.0;
  if (!argNumber(args, key, &d, required, error)) return false;
  *out = static_cast<long long>(d);
  return true;
}

bool argBool(const Json& args, const char* key, bool* out, bool required, std::string* error) {
  const Json* v = args.find(key);
  if (v == nullptr) {
    if (required) {
      *error = std::string("missing boolean '") + key + "'";
      return false;
    }
    return false;
  }
  if (v->type != Json::Type::Bool) {
    *error = std::string("'") + key + "' must be true or false";
    return false;
  }
  *out = v->boolean;
  return true;
}

}  // namespace
}  // namespace akseq::mcp

// The rest of this file is inside the namespace again; splitting it keeps the helpers above private.
namespace akseq::mcp {
namespace {

// ============================================================================
// §3  the tool table
// ============================================================================
//
// EVERY DESCRIPTION STATES WHAT THE TOOL CANNOT DO. That is not a style choice: a caller with only the
// description to go on will otherwise assume the returned window is the whole history and a diagnostic
// will be built on a silent gap (docs/47 §3, and docs/20 §20.10.1 for the same defect in `--disasm`).

struct ToolDef {
  const char* name;
  const char* schema;
  const char* desc;
  // Whether the handler marshals to the GUI thread. Everything does except `ping`/`tools/list`; the flag
  // exists so the dispatch is explicit about it rather than relying on which branch was taken.
  bool gui;
};

const char* kNoArgs = "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}";

const ToolDef kTools[] = {
    {"akseq_status", kNoArgs,
     "Transport and MCP health in one call: playing/paused/stopped, song path and name, format, driver, "
     "bank, tick, seconds, output frames, tempo (BPM and seconds per tick), meter, loop state and loop "
     "ticks, master volume, mute/solo masks, audio-device status, and the server's own uptime/requests/"
     "jobs/clients. CANNOT: report a sample-accurate position (the frame counter is read while the audio "
     "thread advances it, so two consecutive calls can report the same frame), and cannot say WHY a "
     "transport is stopped.",
     true},
    {"akseq_song_fingerprint",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"a file to "
     "fingerprint; omit for the loaded song\"}},\"additionalProperties\":false}",
     "Provenance fingerprint: path, size, payload hash, a hash of the flattened PSF image, the decoder's "
     "own digest, track count and note count - so two revisions can be compared before anything is "
     "diffed. CANNOT: say what changed (only that it did). A decode digest identifies a DECODE, so two "
     "different payloads that decode to the same sequence share it.",
     true},
    {"akseq_snapshot",
     "{\"type\":\"object\",\"properties\":{\"tracks\":{\"type\":\"array\",\"items\":{\"type\":"
     "\"integer\"},\"description\":\"track indices to include; omit for all\"}},"
     "\"additionalProperties\":false}",
     "Live per-track state: declared and sounding program, articulation, volume, pan, mute/solo state, "
     "transpose, tuning, the key the track last keyed, its primary voice with pitch and envelope level, "
     "overlay and alternate voices, drum kit, the ADSR fields in force, and the vibrato/tremolo it has "
     "ARMED (rate Hz and depth). CANNOT: report history (use akseq_cue_log) or a value fresher than the "
     "last rendered block.",
     true},
    {"akseq_track",
     "{\"type\":\"object\",\"properties\":{\"track\":{\"type\":\"integer\"},\"offset\":{\"type\":"
     "\"integer\",\"description\":\"first event index, default 0\"},\"limit\":{\"type\":\"integer\","
     "\"description\":\"events to return, <= 512, default 128\"}},\"required\":[\"track\"],"
     "\"additionalProperties\":false}",
     "One track's DECODED events, paged, each with its byte offset, tick, opcode, mnemonic, category, key "
     "and duration, plus that track's current state. CANNOT: say which event the sequencer is about to "
     "apply (this reads the decoded sequence, not the live cursor), and is not a whole-song verdict - use "
     "the psfinfo CLI for termination and per-track endTick across a song.",
     true},
    {"akseq_load_song",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "Load a song through the same path the Open dialog takes, without starting playback. Refuses a path "
     "it cannot open, naming why. CANNOT: be undone - a successful load REPLACES the current song.",
     true},
    {"akseq_play", kNoArgs, "Start or resume playback of the loaded song.", true},
    {"akseq_pause", kNoArgs,
     "Pause playback, preserving the position for a resume. Does nothing when already stopped. CANNOT: "
     "stop the reverb tail that is already in flight (that is what a stop's ring-out is).",
     true},
    {"akseq_stop", kNoArgs, "Stop playback and land where playback last started.", true},
    {"akseq_seek",
     "{\"type\":\"object\",\"properties\":{\"tick\":{\"type\":\"integer\"},\"seconds\":{\"type\":"
     "\"number\"}},\"additionalProperties\":false}",
     "Seek to a tick or to a time in seconds (exactly one). The seek is a REQUEST the render thread "
     "applies, so with no device rendering the cursor does not move and the result says so rather than "
     "pretending it landed. CANNOT: seek past the song's declared window.",
     true},
    {"akseq_set_loop",
     "{\"type\":\"object\",\"properties\":{\"on\":{\"type\":\"boolean\"}},\"required\":[\"on\"],"
     "\"additionalProperties\":false}",
     "Turn the song's counted loop on or off. Returns the RESULTING state, not the requested one, because "
     "a song with no counted loop cannot loop. CANNOT: change where the loop point is.",
     true},
    {"akseq_mute",
     "{\"type\":\"object\",\"properties\":{\"track\":{\"type\":\"integer\"},\"on\":{\"type\":"
     "\"boolean\"}},\"required\":[\"track\",\"on\"],\"additionalProperties\":false}",
     "Mute or unmute one track. Muting silences a HELD note as well as the next one, via the voice's own "
     "release. CANNOT: address a track past 63 (the mask is 64 bits).",
     true},
    {"akseq_solo",
     "{\"type\":\"object\",\"properties\":{\"track\":{\"type\":\"integer\"},\"on\":{\"type\":"
     "\"boolean\"}},\"required\":[\"track\",\"on\"],\"additionalProperties\":false}",
     "Solo or unsolo one track, through the same mask logic the transport buttons use. CANNOT: solo more "
     "than one track at a time (a second solo replaces the first, as in the UI).",
     true},
    {"akseq_panic", kNoArgs,
     "Stop playback and release every voice. Not an undo: it cannot restore a previous position.", true},
    {"akseq_cue_log",
     "{\"type\":\"object\",\"properties\":{\"since\":{\"type\":\"number\",\"description\":\"cursor from "
     "a previous call's next_since; 0 or omitted starts at the oldest retained record\"},\"limit\":{"
     "\"type\":\"integer\",\"description\":\"records to return, <= 512, default 256\"},\"track\":{"
     "\"type\":\"integer\",\"description\":\"filter to one track\"}},\"additionalProperties\":false}",
     "THE INTENT LOG: frame-stamped cues the sequencer emitted - note on/off, volume, expression, pan, "
     "pitch, ADSR, program, vibrato, tremolo, reverb, drum, overlay, alternate - each with the track, the "
     "chip voice it landed on, the cue's own operands, and THE VOICE'S REGISTERS IMMEDIATELY AFTER it was "
     "applied. Cursor semantics: pass next_since back; aged-out records are REPORTED in `aged_out` and "
     "never silently dropped. CANNOT: report what the hardware did (that is the same records' register "
     "values, and a divergence between operand and register is the finding), cannot see anything from "
     "before recording started, and starts from the server's enable time.",
     true},
    {"akseq_spu_log",
     "{\"type\":\"object\",\"properties\":{\"since\":{\"type\":\"number\"},\"limit\":{\"type\":"
     "\"integer\"},\"track\":{\"type\":\"integer\"},\"view\":{\"type\":\"string\",\"description\":"
     "\"registers (default), modulation, or rates\"}},\"additionalProperties\":false}",
     "THE HARDWARE VIEW, three ways. view=registers returns the register state each cue produced (the two "
     "ADSR half-words the SPU actually takes, pitch, per-side volume, envelope level), aligned on the "
     "same frames as the cue log. view=modulation returns the modulation trajectory - one record per "
     "LFO step per modulating track, with pitch and volume - which is the only way to answer 'the vibrato "
     "is wrong', because a cue log arms an LFO and then says nothing until the note ends. view=rates adds "
     "the row facts to each modulation record - the row's stored rate, its loop body in stored frames, the "
     "stored frames/second the voice consumes, and the looped fundamental f0_hz - which is how a PITCH "
     "register becomes a Hz answer without leaving the app (docs/135 section 6). CANNOT: "
     "interpret registers musically beyond that chain, and cannot see a write the model never made - an "
     "absent register is a finding, not a gap in the log.",
     true},
    {"akseq_why_silent",
     "{\"type\":\"object\",\"properties\":{\"track\":{\"type\":\"integer\"},\"from_seconds\":{\"type\":"
     "\"number\"},\"to_seconds\":{\"type\":\"number\"}},\"required\":[\"track\",\"from_seconds\","
     "\"to_seconds\"],\"additionalProperties\":false}",
     "A DIAGNOSTIC, not a dump: given a track and a time window, answers why nothing was heard - one of "
     "no_note, note_ended, envelope_at_zero, voice_stolen, track_muted, release_finished, "
     "sample_missing, past_loop, not_silent - WITH the evidence for the answer (the cue window, the "
     "envelope levels, the mute mask, the articulation). CANNOT: say what the intended audio was; if the "
     "sequence holds no note in the window the verdict is no_note and that is the whole answer.",
     true},
    {"akseq_decode",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "Decode a PSF: track and event counts, per-track endTick and termination, id, ppqn, track bits, note "
     "count. These numbers are the same core decoder psfinfo --disasm uses and MUST equal its summary "
     "(docs/47 §6). CANNOT: list events (use akseq_track) and does not apply the --disasm truncation "
     "rules, because it never truncates.",
     false},
    {"akseq_coverage",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "Decoder byte coverage for one file: model-determined, reachable and gap bytes. The same "
     "measurement psfinfo --coverage makes. CANNOT: explain a gap - a gap is a byte the single-path walk "
     "never reached, and which opcode it is remains a separate investigation.",
     false},
    {"akseq_roundtrip",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "Decode then re-encode a file and report whether the result is byte-identical, with the first "
     "differing offset. CANNOT: test the encoder's behaviour on a sequence no file contains.",
     false},
    {"akseq_digest",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"expect\":{\"type\":"
     "\"string\",\"description\":\"a digest to compare against\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "The decoder's digest for a file, and whether it matches `expect` when given. The digest's "
     "definition belongs to psfinfo --digest; this calls the same function so the numbers cannot "
     "disagree. CANNOT: say what changed when a digest differs.",
     false},
    {"akseq_bank",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "The sample bank a file carries: per-articulation start and loop blocks, size, unity key, ADSR "
     "fields, and a HASH of the sample bytes. CANNOT: show sample data (hashes only, deliberately - a "
     "bank returned inline would be megabytes) and so cannot show HOW two banks differ beyond their "
     "offsets and sizes.",
     false},
};

// ---- P2 and P3: LISTED, and refused by name until implemented (docs/47 §6) ----
const ToolDef kToolsP2[] = {
    {"akseq_mixer_render",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"seconds\":{\"type\":\"number\","
     "\"description\":\"capture length, default 5, max 60\"},\"mute_mask\":{\"type\":\"number\","
     "\"description\":\"bit N mutes track N (all others muted = solo one track)\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "Render the LIVE software-mixer engine (the IT target's actual voices, filters and sample rows) from "
     "tick 0 to a WAV and return peak/RMS/max sample step/click counts plus the engine's build summary. "
     "CANNOT run while the transport is playing, and CANNOT capture the Player path: this is the engine the "
     "MCP snapshot cannot see.",
     true},
    {"akseq_render",
     "{\"type\":\"object\",\"properties\":{\"from_seconds\":{\"type\":\"number\"},\"to_seconds\":{"
     "\"type\":\"number\"},\"path\":{\"type\":\"string\"},\"mute_mask\":{\"type\":\"number\"},"
     "\"window_ms\":{\"type\":\"number\",\"description\":\"fixed analysis window in ms (default: "
     "duration/8)\"}},\"required\":[\"from_seconds\",\"to_seconds\",\"path\"],"
     "\"additionalProperties\":false}",
     "Render a time window to a WAV with a mute mask, returning the path and per-window RMS/pitch "
     "statistics (zero-crossing pitch plus an autocorrelation f0_hz; window_ms fixes the window length, "
     "e.g. 8 for a per-step SFX sweep). CANNOT (when implemented): reproduce a device-only defect - it "
     "renders offline through the same Player.",
     true},
    {"akseq_analyze",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"from_seconds\":{\"type\":"
     "\"number\"},\"to_seconds\":{\"type\":\"number\"}},\"additionalProperties\":false}",
     "Pitch trajectory, RMS envelope, spectral centroid and onsets. CANNOT: be proof of pitch - the "
     "zero-crossing estimator here could not see a known octave change (docs/22 §3.1.1), which is why "
     "akseq_snapshot reports the register instead; when the two disagree, the register wins.",
     true},
    {"akseq_ab_render",
     "{\"type\":\"object\",\"properties\":{\"patches\":{\"type\":\"array\",\"items\":{\"type\":"
     "\"object\"}},\"from_seconds\":{\"type\":\"number\"},\"to_seconds\":{\"type\":\"number\"}},"
     "\"additionalProperties\":false}",
     "Apply byte patches to a COPY, render both sides and return the structured diff (count deltas, first "
     "divergence frame). The method that settled slur-vs-legato by hand. CANNOT: patch the live sequence, "
     "and a difference in audio with no difference in the logs means the change was below the cue layer.",
     true},
    {"akseq_oracle_trace",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],"
     "\"additionalProperties\":false}",
     "Run tools\\psf_trace.ps1 on the same song and return the real driver's key-on/key-off/pitch "
     "summary. CANNOT: say anything about NES or SNES imports - there is no repeatable hardware trace "
     "for those (docs/20 §20.11) and this refuses rather than returning an empty success.",
     true},
    {"akseq_screenshot",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"include_base64\":{\"type\":"
     "\"boolean\"}},\"additionalProperties\":false}",
     "Capture the window as a PNG and report its path and pixel size. CANNOT: prove a widget is "
     "interactive, unclipped or on top - it is evidence about pixels, not about state.",
     true},
    {"akseq_ui_state", kNoArgs,
     "Non-widget state: selection, current tab and rail page, pane zoom/scroll, edit mode, dirty flag, "
     "undo depth, driver, last status string. CANNOT: report anything the shell does not hold.", true},
    {"akseq_ui_geometry",
     "{\"type\":\"object\",\"properties\":{\"object\":{\"type\":\"string\"}},\"required\":[\"object\"],"
     "\"additionalProperties\":false}",
     "A widget's rect in window coordinates, visibility, enablement and whether a parent clips it. "
     "CANNOT: say whether it PAINTS - a widget can have a correct rect and draw nothing, which is a "
     "shipped failure mode here (AGENTS.md §6).",
     true},
    {"akseq_ui_top_at",
     "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"}},"
     "\"required\":[\"x\",\"y\"],\"additionalProperties\":false}",
     "Which widget would really receive a click at a point, with its ancestor chain. CANNOT: account for "
     "a native window drawn over the widget tree by the window manager.", true},
    {"akseq_ui_click",
     "{\"type\":\"object\",\"properties\":{\"object\":{\"type\":\"string\"},\"x\":{\"type\":\"integer\"},"
     "\"y\":{\"type\":\"integer\"}},\"required\":[\"object\"],\"additionalProperties\":false}",
     "Click a widget with an IN-PROCESS Qt event and return what changed. CANNOT: prove a user could "
     "reach the control - a disabled or covered widget still receives a synthetic event. Use "
     "akseq_ui_top_at as the cross-check.",
     true},
    {"akseq_ui_key",
     "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\"},\"repeat\":{\"type\":"
     "\"integer\"}},\"required\":[\"key\"],\"additionalProperties\":false}",
     "Send a key to the focused widget and return what changed. CANNOT: emulate an IME composition.", true},
    {"akseq_ui_drag",
     "{\"type\":\"object\",\"properties\":{\"object\":{\"type\":\"string\"},\"from_x\":{\"type\":"
     "\"integer\"},\"from_y\":{\"type\":\"integer\"},\"to_x\":{\"type\":\"integer\"},\"to_y\":{\"type\":"
     "\"integer\"}},\"required\":[\"object\",\"from_x\",\"from_y\",\"to_x\",\"to_y\"],"
     "\"additionalProperties\":false}",
     "Drag from one point to another as real press/move/release events and return what changed. CANNOT: "
     "reproduce the speed of a human drag, which some handlers use.", true},
    {"akseq_ui_wheel",
     "{\"type\":\"object\",\"properties\":{\"object\":{\"type\":\"string\"},\"x\":{\"type\":\"integer\"},"
     "\"y\":{\"type\":\"integer\"},\"delta\":{\"type\":\"integer\"}},\"required\":[\"object\",\"x\","
     "\"y\",\"delta\"],\"additionalProperties\":false}",
     "Send a wheel event at a point and return what changed. CANNOT: emulate a touchpad's pixel-delta "
     "mode, which Qt delivers differently.", true},
    {"akseq_run_gate",
     "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"],"
     "\"additionalProperties\":false}",
     "Run one named ctest gate and return pass/fail with the failing assertion. CANNOT: run a gate that "
     "needs a fixture the build did not have, and is bounded - a tool that can run any process is not a "
     "debug seam.",
     false},
    {"akseq_experiment",
     "{\"type\":\"object\",\"properties\":{\"patches\":{\"type\":\"array\",\"items\":{\"type\":"
     "\"object\"}},\"request\":{\"type\":\"object\"}},\"additionalProperties\":false}",
     "Generalizes the patch-then-request experiment: apply byte patches to a copy, run a tool request "
     "against both sides, return both results and the diff. CANNOT: change engine behaviour, only bytes.",
     true},
    {"akseq_list_drivers", kNoArgs,
     "List all registered music system drivers with channel/ARAM budgets, plus the session's current "
     "source and output drivers. CANNOT: report external plugins not registered in this build.",
     false},
    {"akseq_set_output_driver",
     "{\"type\":\"object\",\"properties\":{\"driver\":{\"type\":\"string\"}},"
     "\"required\":[\"driver\"],\"additionalProperties\":false}",
     "Switch the session's output driver (e.g. genesis, segacd, genesis32x, segacd32x, ff7, ff6, smw, it) "
     "through the real shell path with interactive modals suppressed. Returns driver state plus "
     "has_converted_genesis and has_unbaked_fm flags.",
     true},
    {"akseq_sample_to_fm_analyze",
     "{\"type\":\"object\",\"properties\":{\"row\":{\"type\":\"integer\"},\"target\":{\"type\":\"string\"}},"
     "\"additionalProperties\":false}",
     "Analyze one bank row (row >= 0) or all convertible sample rows (row omitted or -1) from the pristine "
     "pre-conversion source bank for Samples-to-FM conversion, reporting detected timbre class, pitch, "
     "attack transient ratio, square/noise metrics, recommended mode/destination, and existing conversion status.",
     true},
    {"akseq_sample_to_fm_convert",
     "{\"type\":\"object\",\"properties\":{\"row\":{\"type\":\"integer\"},\"all\":{\"type\":\"boolean\"},"
     "\"used_only\":{\"type\":\"boolean\"},\"target\":{\"type\":\"string\"},\"mode\":{\"type\":\"string\"},"
     "\"destination\":{\"type\":\"string\"},\"timbre_hint\":{\"type\":\"string\"},"
     "\"quality\":{\"type\":\"string\"},\"seed\":{\"type\":\"integer\"},\"apply\":{\"type\":\"boolean\"}},"
     "\"additionalProperties\":false}",
     "Convert one bank row or all convertible sample rows to Mega Drive FM/PSG/DAC (with optional target, "
     "mode, destination, timbre_hint for LLM-assisted sound classification, quality, and seed). When apply "
     "is true, commits to the session bank while preserving the original source bank for reconversion, "
     "reloads Genesis playback, and live-swaps any active Genesis preview.",
     true},
    {"akseq_fm_to_sample_analyze",
     "{\"type\":\"object\",\"properties\":{\"target\":{\"type\":\"string\"},\"preset\":{\"type\":\"string\"}},"
     "\"additionalProperties\":false}",
     "Inspect FM/PSG instruments in the loaded Genesis-family bank and return the default FM-to-Sample "
     "conversion plan (loop modes, detune handling, RAM budget, chord groups, root/played key ranges).",
     true},
    {"akseq_fm_to_sample_bake",
     "{\"type\":\"object\",\"properties\":{\"target\":{\"type\":\"string\"},\"preset\":{\"type\":\"string\"},"
     "\"auto_fit_budget\":{\"type\":\"boolean\"},\"apply\":{\"type\":\"boolean\"}},"
     "\"additionalProperties\":false}",
     "Bake FM/PSG instruments in the loaded Genesis-family bank into sampled instruments for a non-FM "
     "target (SNES/PS1/IT/etc.) using the chosen preset. When apply is true, installs the baked bank, "
     "volume envelopes, and sequence automations and reloads playback on non-Genesis targets.",
     true},
};

[[nodiscard]] std::size_t toolCountAll() {
  return sizeof(kTools) / sizeof(kTools[0]) + sizeof(kToolsP2) / sizeof(kToolsP2[0]);
}

[[nodiscard]] const ToolDef* findTool(const std::string& name) {
  for (const ToolDef& t : kTools) {
    if (name == t.name) return &t;
  }
  for (const ToolDef& t : kToolsP2) {
    if (name == t.name) return &t;
  }
  return nullptr;
}

[[nodiscard]] bool isP2Tool(const std::string& name) {
  for (const ToolDef& t : kToolsP2) {
    if (name == t.name) return true;
  }
  return false;
}

// PUT A PARSED ARGUMENT OBJECT BACK INTO A STRING, for the seam's `invoke` door.
//
// The server parses the request JSON once (so a malformed request is rejected with a code rather than a
// half-read key), and the P2 seam tools take their optional parameters as one object. Writing that object back
// out is a few lines and keeps ONE parser in the process: the alternative — a second hand-written reader on
// the shell side for every tool's arguments — is a second thing to get wrong, which is exactly what the
// per-tool typed virtuals were avoided to prevent.
void serializeJsonValue(std::string& out, const Json& value) {
  switch (value.type) {
    case Json::Type::Null: out += "null"; return;
    case Json::Type::Bool: out += value.boolean ? "true" : "false"; return;
    case Json::Type::Number: {
      char buf[40];
      // Integers print without a decimal point, so `offset: 16` reaches the seam as 16 and not as 16.000000 —
      // the seam's reader uses strtoull for offsets, and it stops at the '.'.
      if (value.number == static_cast<double>(static_cast<long long>(value.number))) {
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(value.number));
      } else {
        std::snprintf(buf, sizeof(buf), "%.17g", value.number);
      }
      out += buf;
      return;
    }
    case Json::Type::String:
      out += '"';
      jsonEscape(out, value.str);
      out += '"';
      return;
    case Json::Type::Array: {
      out += '[';
      for (std::size_t i = 0; i < value.items.size(); ++i) {
        if (i != 0) out += ',';
        serializeJsonValue(out, value.items[i]);
      }
      out += ']';
      return;
    }
    case Json::Type::Object: {
      out += '{';
      for (std::size_t i = 0; i < value.fields.size(); ++i) {
        if (i != 0) out += ',';
        out += '"';
        jsonEscape(out, value.fields[i].first);
        out += "\":";
        serializeJsonValue(out, value.fields[i].second);
      }
      out += '}';
      return;
    }
  }
}

std::string serializeJson(const Json& value) {
  std::string out;
  serializeJsonValue(out, value);
  return out;
}

// ============================================================================
// §4  the job queue — the one hop from the transport thread to the GUI thread
// ============================================================================

struct Job {
  std::string tool;
  Json args;
  int timeoutMs = kJobTimeoutMs;
  // THE RESULT IS GUARDED BY THE JOB'S OWN MUTEX, not by the queue's. The dispatcher signals completion
  // while holding it, which is what makes the waiter's wake-up see a finished result rather than a
  // half-written one.
  std::mutex m;
  std::condition_variable cv;
  bool done = false;
  // AUDIT UI-21: set when the waiter gives up. The JobEvent may still be in the GUI queue; customEvent
  // checks this before running it, so a timeout cannot mutate the song after the client was told it failed.
  std::atomic<bool> cancelled{false};
  JsonBody body;
  bool ok = true;
  std::string error;
};

// The event that carries a job to the GUI thread. `QEvent::User` is the base of Qt's user range.
constexpr QEvent::Type kJobEventType = static_cast<QEvent::Type>(QEvent::User + 1);

class JobEvent : public QEvent {
 public:
  explicit JobEvent(std::shared_ptr<Job> job)
      : QEvent(kJobEventType), job_(std::move(job)) {}
  [[nodiscard]] const std::shared_ptr<Job>& job() const { return job_; }

 private:
  std::shared_ptr<Job> job_;
};

// THE PENDING-JOB QUEUE, declared before the Dispatcher so `customEvent` can retire its own entry
// (UI-01: it used to be popped only by stop(), so the 65th call of a session was refused for ever and
// the error blamed the application for not draining a queue the application never drained).
std::mutex g_queueMutex;
std::deque<std::shared_ptr<Job>> g_queue;

// Remove one job from the pending queue, if it is still there. Under the queue mutex; called on the GUI
// thread from the dispatcher and on the transport thread from submitAndWait.
void retireQueuedJob(const std::shared_ptr<Job>& job) {
  std::lock_guard<std::mutex> lock(g_queueMutex);
  for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
    if (*it == job) {
      g_queue.erase(it);
      return;
    }
  }
}

// LIVES ON THE GUI THREAD. Its only job is to drain the queue on the thread that owns the engine and the
// widgets, which is the whole threading contract (akseq_mcp.h rules 1-2).
class Dispatcher : public QObject {
 public:
  using Runner = void (*)(Job&);

  explicit Dispatcher(Runner runner) : runner_(runner) {}

 protected:
  void customEvent(QEvent* event) override {
    if (event->type() != kJobEventType) {
      QObject::customEvent(event);
      return;
    }
    auto* jobEvent = static_cast<JobEvent*>(event);
    const std::shared_ptr<Job>& job = jobEvent->job();
    // A CANCELLED JOB IS RETIRED, NOT RUN (audit UI-21). The waiter timed out or the post failed; running it
    // now would mutate the song after the client was told the call failed.
    if (job->cancelled.load(std::memory_order_acquire)) {
      retireQueuedJob(job);
      return;
    }
    // NO REENTRANT DISPATCH. The oracle/gate tools spin a nested Qt event loop while their QProcess runs
    // (they must not freeze the window), which means a job posted during that wait could re-enter here.
    // Re-post it instead and let the outer dispatch finish first.
    static thread_local bool t_inDispatch = false;
    if (t_inDispatch) {
      QCoreApplication::postEvent(this, new JobEvent(job));
      return;
    }
    t_inDispatch = true;
    // RUN, THEN PUBLISH, THEN WAKE. In that order and under the job's mutex, so the waiter cannot observe
    // `done` before the result it is about to read.
    runner_(*job);
    t_inDispatch = false;
    {
      std::lock_guard<std::mutex> lock(job->m);
      job->done = true;
    }
    job->cv.notify_all();
    // AND RETIRE IT. The job is no longer pending once it has run; leaving it in the queue was the leak
    // that made the 65th tool call fail for the rest of the session.
    retireQueuedJob(job);
  }

 private:
  Runner runner_;
};

Dispatcher* g_dispatcher = nullptr;

// AUDIT UI-20: delete the dispatcher on every failed start. It has no QObject parent, so the old code leaked
// one object per failed start and left g_dispatcher non-null while g_seam was null -- a later request would
// take the queue path through a dispatcher whose server never started.
void releaseDispatcher() {
  delete g_dispatcher;
  g_dispatcher = nullptr;
}

// THE SEAM, SET ONCE BY `start` ON THE GUI THREAD AND READ BY `runJob` ON THE SAME THREAD. It lives here
// rather than at the top of the file because only the dispatch needs it, and a pointer that is `nullptr`
// until the server is enabled is the honest representation of "the seam is not attached".
DebugSeam* g_seam = nullptr;

// Enqueue and wait. Returns false when the GUI thread did not answer within the job's deadline; the job
// is then abandoned with a job body naming the timeout, which is a structured error rather than a hang.
bool submitAndWait(const std::shared_ptr<Job>& job) {
  {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    if (g_queue.size() >= kMaxPendingJobs) {
      job->ok = false;
      job->error = "the MCP job queue is full (64 pending): the application is not draining it";
      return false;
    }
    g_queue.push_back(job);
  }
  Dispatcher* dispatcher = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    dispatcher = g_dispatcher;
  }
  if (dispatcher == nullptr) {
    job->ok = false;
    job->error = "the MCP dispatcher is not running";
    retireQueuedJob(job);  // never queued for real: the queue is a pending list, not a leak
    return false;
  }
  // Qt 6's postEvent returns void, so delivery failure cannot be observed here; the timeout branch below is
  // what bounds the consequence (the job is cancelled and will not run even if the event is queued).
  QCoreApplication::postEvent(dispatcher, new JobEvent(job));
  std::unique_lock<std::mutex> lock(job->m);
  if (!job->cv.wait_for(lock, std::chrono::milliseconds(job->timeoutMs), [&] { return job->done; })) {
    job->ok = false;
    // CANCELLED, not merely abandoned: if the event is still queued, customEvent will retire it instead of
    // running a mutation the client was already told had failed (audit UI-21).
    job->cancelled.store(true, std::memory_order_release);
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "the GUI thread did not answer within %d ms (busy or wedged); the job was cancelled",
                  job->timeoutMs);
    job->error = buf;
    return false;
  }
  return true;
}

// ============================================================================
// §5  the tool dispatch — runs on the GUI THREAD
// ============================================================================

// ---- serializers: one per record type, so the JSON shape is stated once ----

void writeCue(std::string& o, const akseq::play::Player::CueRecord& r) {
  o += "{";
  kvUint(o, "frame", r.frame);
  kvUint(o, "kind", r.kind);
  kvStr(o, "kind_name", akseq::play::cueKindName(r.kind));
  kvInt(o, "track", r.track);
  if (r.voice == 0xFF) {
    kvStr(o, "voice", "none");
  } else {
    kvInt(o, "voice", r.voice);
  }
  kvInt(o, "a", r.a);
  kvInt(o, "b", r.b);
  kvBool(o, "slur", (r.flags & 1) != 0);
  // THE REGISTER SNAPSHOT, under its own key so a reader can tell intent from hardware view.
  o += "\"regs\":{";
  kvInt(o, "adsr_low", r.adsrLow);
  kvInt(o, "adsr_high", r.adsrHigh);
  kvInt(o, "pitch", r.pitch);
  kvInt(o, "volume_left", r.volumeLeft);
  kvInt(o, "volume_right", r.volumeRight);
  kvInt(o, "envelope_level", r.envelopeLevel, false);
  o += "}";
  o += "}";
}

void writeTrackState(std::string& o, const TrackState& t) {
  o += "{";
  kvInt(o, "index", t.index);
  kvBool(o, "exists", t.exists);
  kvInt(o, "declared_program", t.declaredProgram);
  kvInt(o, "sounding_program", t.soundingProgram);
  kvInt(o, "articulation", t.articulation);
  kvInt(o, "volume", t.volume);
  kvInt(o, "pan", t.pan);
  kvInt(o, "mute_state", t.muteState);
  kvInt(o, "transpose", t.transpose);
  kvInt(o, "tuning", t.tuning);
  kvInt(o, "current_key", t.currentKey);
  kvInt(o, "voice", t.voice);
  kvInt(o, "pitch", t.pitch);
  kvInt(o, "envelope_level", t.envelopeLevel);
  kvBool(o, "sounding", t.sounding);
  kvBool(o, "has_overlay", t.hasOverlay);
  kvInt(o, "overlay_voice", t.overlayVoice);
  kvInt(o, "overlay_articulation", t.overlayArticulation);
  kvBool(o, "has_alternate", t.hasAlternate);
  kvInt(o, "alternate_voice", t.alternateVoice);
  kvInt(o, "drum_kit", t.drumKit);
  o += "\"vibrato\":{";
  kvBool(o, "armed", t.vibratoArmed);
  kvNum(o, "rate_hz", t.vibratoRateHz);
  kvNum(o, "depth_semitones_sixteenths", t.vibratoDepth, false);
  o += "},";
  o += "\"tremolo\":{";
  kvBool(o, "armed", t.tremoloArmed);
  kvNum(o, "rate_hz", t.tremoloRateHz);
  kvNum(o, "depth_full_scale_sixteenths", t.tremoloDepth, false);
  o += "},";
  o += "\"adsr_fields\":[";
  for (int i = 0; i < 8; ++i) {
    o += std::to_string(t.adsrFields[i]);
    if (i != 7) o += ",";
  }
  o += "]";
  o += "}";
}

void writeStatus(std::string& o, const StatusInfo& s) {
  kvBool(o, "loaded", s.loaded);
  kvBool(o, "playing", s.playing);
  kvBool(o, "paused", s.paused);
  kvBool(o, "stopped", s.stopped);
  kvStr(o, "path", s.path);
  kvStr(o, "display_name", s.displayName);
  kvStr(o, "format", s.format);
  kvStr(o, "driver", s.driverId);
  kvStr(o, "bank", s.bankName);
  kvStr(o, "audio_status", s.audioStatus);
  kvInt(o, "tick", s.tick);
  kvInt(o, "last_tick", s.lastTick);
  kvNum(o, "seconds", s.seconds);
  kvNum(o, "total_seconds", s.totalSeconds);
  kvUint(o, "frames", s.frames);
  kvNum(o, "bpm", s.bpm);
  kvNum(o, "seconds_per_tick", s.secondsPerTick);
  kvStr(o, "meter", s.meter);
  kvInt(o, "tracks", s.tracks);
  kvBool(o, "has_loop", s.hasLoop);
  kvBool(o, "looping", s.looping);
  kvInt(o, "loop_start_tick", s.loopStartTick);
  kvInt(o, "loop_end_tick", s.loopEndTick);
  kvUint(o, "loop_count", s.loopCount);
  kvInt(o, "master_volume_percent", s.masterVolumePercent);
  kvUint(o, "muted_mask", s.mutedMask);
  kvUint(o, "solo_mask", s.soloMask);
  kvBool(o, "trace_recording", s.traceRecording);
  kvUint(o, "cues_recorded", s.cuesRecorded);
  // The MCP's own health, in the same call, so one request answers "what is playing" and "is the seam
  // itself healthy" (docs/47 §2.1).
  o += "\"mcp\":{";
  char buf[512];
  std::snprintf(buf, sizeof(buf),
                "\"running\":%s,\"port\":%d,\"uptime_s\":%llu,\"requests\":%llu,\"jobs\":%llu,"
                "\"clients_active\":%lld,\"clients_total\":%llu,\"last_error\":",
                g_running.load() ? "true" : "false", g_listenPort, (unsigned long long)g_uptimeSeconds(),
                (unsigned long long)g_requests.load(), (unsigned long long)g_jobs.load(),
                (long long)g_clientsActive.load(), (unsigned long long)g_clientsTotal.load());
  o += buf;
  o += '"';
  std::string err = g_lastError();
  jsonEscape(o, err);
  o += "\"}";
}

// ---- one handler per tool ----

bool toolStatus(Job& job, std::string& error) {
  const StatusInfo s = g_seam->status();
  std::string o = "{";
  writeStatus(o, s);
  o += "}";
  job.body = o;
  (void)error;
  return true;
}

bool toolSongFingerprint(Job& job, std::string& error) {
  std::string path;
  if (!argString(job.args, "path", &path, false, &error)) {
    // absent is fine here; a WRONG TYPE is not, and argString reports it through `error`.
    if (!error.empty()) return false;
  }
  job.body = g_seam->songFingerprint(path, &error);
  return error.empty();
}

bool toolSnapshot(Job& job, std::string& error) {
  std::vector<int> tracks;
  if (const Json* t = job.args.find("tracks"); t != nullptr) {
    if (t->type != Json::Type::Array) {
      error = "'tracks' must be an array of integers";
      return false;
    }
    for (const Json& item : t->items) {
      if (!item.isNum()) {
        error = "'tracks' must contain integers";
        return false;
      }
      tracks.push_back(static_cast<int>(item.number));
    }
  }
  const SnapshotInfo snap = g_seam->snapshot(tracks);
  std::string o = "{\"status\":{";
  writeStatus(o, snap.status);
  o += "},\"sounding_voice_mask\":";
  o += std::to_string(snap.soundingVoiceMask);
  o += ",\"tracks\":[";
  for (std::size_t i = 0; i < snap.tracks.size(); ++i) {
    writeTrackState(o, snap.tracks[i]);
    if (i + 1 != snap.tracks.size()) o += ",";
  }
  o += "]}";
  job.body = o;
  return true;
}

bool toolTrack(Job& job, std::string& error) {
  long long track = 0;
  if (!argInt(job.args, "track", &track, true, &error)) return false;
  long long offset = 0;
  long long limit = 128;
  if (!argInt(job.args, "offset", &offset, false, &error)) {
    if (!error.empty()) return false;
  }
  if (!argInt(job.args, "limit", &limit, false, &error)) {
    if (!error.empty()) return false;
  }
  if (limit <= 0 || limit > 512) limit = 512;
  TrackInfo info;
  if (!g_seam->track(static_cast<int>(track), static_cast<std::size_t>(std::max<long long>(offset, 0)),
                     static_cast<std::size_t>(limit), &info, &error)) {
    return false;
  }
  std::string o = "{";
  kvInt(o, "track", info.index);
  kvInt(o, "track_count", info.trackCount);
  kvUint(o, "offset_bytes", info.offset);
  kvInt(o, "end_tick", info.endTick);
  kvBool(o, "reached_end", info.reachedEnd);
  kvBool(o, "loops", info.loops);
  kvUint(o, "loop_point", info.loopPoint);
  kvUint(o, "event_count", info.eventCount);
  kvUint(o, "from", info.from);
  o += "\"events\":[";
  for (std::size_t i = 0; i < info.events.size(); ++i) {
    const EventInfo& e = info.events[i];
    o += "{";
    kvUint(o, "offset", e.offset);
    kvInt(o, "tick", e.tick);
    kvInt(o, "opcode", e.opcode);
    kvStr(o, "mnemonic", e.mnemonic);
    kvInt(o, "category", e.category);
    kvInt(o, "key", e.key);
    kvInt(o, "duration", e.duration);
    kvInt(o, "delta", e.deltaTime, false);
    o += "}";
    if (i + 1 != info.events.size()) o += ",";
  }
  o += "],\"state\":";
  writeTrackState(o, info.state);
  o += "}";
  job.body = o;
  return true;
}

bool toolSimpleOk(Job& job, bool (DebugSeam::*fn)(std::string*), std::string& error) {
  if (!(g_seam->*fn)(&error)) return false;
  std::string o = "{";
  kvBool(o, "ok", true, false);
  o += "}";
  job.body = o;
  return true;
}

// A helper that returns the resulting status alongside an action's ok, because "did it work" and "what
// state is it in now" are different questions and a caller usually wants both.
std::string actionResult(const char* what) {
  const StatusInfo s = g_seam->status();
  std::string o = "{";
  kvBool(o, "ok", true);
  kvStr(o, "action", what);
  o += "\"status\":{";
  writeStatus(o, s);
  o += "}}";
  return o;
}

bool toolTransport(Job& job, const std::string& name, std::string& error) {
  if (name == "akseq_load_song") {
    std::string path;
    if (!argString(job.args, "path", &path, true, &error)) return false;
    if (!g_seam->loadSong(path, &error)) return false;
    job.body = actionResult("load_song");
    return true;
  }
  if (name == "akseq_play") {
    if (!g_seam->play(&error)) return false;
    job.body = actionResult("play");
    return true;
  }
  if (name == "akseq_pause") {
    if (!g_seam->pause(&error)) return false;
    job.body = actionResult("pause");
    return true;
  }
  if (name == "akseq_stop") {
    if (!g_seam->stop(&error)) return false;
    job.body = actionResult("stop");
    return true;
  }
  if (name == "akseq_panic") {
    if (!g_seam->panic(&error)) return false;
    job.body = actionResult("panic");
    return true;
  }
  if (name == "akseq_seek") {
    double tick = 0.0;
    double seconds = 0.0;
    const bool hasTick = argNumber(job.args, "tick", &tick, false, &error);
    if (!error.empty()) return false;
    const bool hasSeconds = argNumber(job.args, "seconds", &seconds, false, &error);
    if (!error.empty()) return false;
    if (hasTick == hasSeconds) {
      error = "give exactly one of 'tick' or 'seconds'";
      return false;
    }
    if (!g_seam->seek(hasTick ? tick : seconds, hasSeconds, &error)) return false;
    job.body = actionResult("seek");
    return true;
  }
  if (name == "akseq_set_loop") {
    bool on = false;
    if (!argBool(job.args, "on", &on, true, &error)) return false;
    if (!g_seam->setLoop(on, &error)) return false;
    job.body = actionResult("set_loop");
    return true;
  }
  if (name == "akseq_mute" || name == "akseq_solo") {
    long long track = 0;
    bool on = false;
    if (!argInt(job.args, "track", &track, true, &error)) return false;
    if (!argBool(job.args, "on", &on, true, &error)) return false;
    const bool ok = (name == "akseq_mute") ? g_seam->setMute(static_cast<int>(track), on, &error)
                                           : g_seam->setSolo(static_cast<int>(track), on, &error);
    if (!ok) return false;
    job.body = actionResult(name == "akseq_mute" ? "mute" : "solo");
    return true;
  }
  error = "internal: unhandled transport tool";
  return false;
}

bool toolCueLog(Job& job, std::string& error) {
  double since = 0.0;
  long long limit = 256;
  long long trackFilter = -1;
  if (!argNumber(job.args, "since", &since, false, &error)) {
    if (!error.empty()) return false;
  }
  if (!argInt(job.args, "limit", &limit, false, &error)) {
    if (!error.empty()) return false;
  }
  if (!argInt(job.args, "track", &trackFilter, false, &error)) {
    if (!error.empty()) return false;
  }
  if (limit <= 0 || limit > 512) limit = 512;
  const CueWindow w = g_seam->cues(static_cast<std::uint64_t>(since < 0 ? 0 : since),
                                   static_cast<std::size_t>(limit), static_cast<int>(trackFilter));
  std::string o = "{";
  kvUint(o, "next_since", w.nextSince);
  kvUint(o, "aged_out", w.skipped);
  kvUint(o, "total_recorded", w.totalRecorded);
  // THE SEQUENCE RANGE THE RETURNED RECORDS OCCUPY, half-open. A caller proves the cursor is contiguous from
  // these numbers; the records themselves cannot prove it, because thousands of cues in one song share the
  // same (frame, track, kind, operands) — the first version of the probe tried to compare record content and
  // reported correct behaviour as a duplicate.
  kvUint(o, "from", w.from);
  kvUint(o, "to", w.to);
  kvBool(o, "recording", w.recording);
  o += "\"records\":[";
  bool first = true;
  for (std::size_t i = 0; i < w.records.size(); ++i) {
    if (!first) o += ",";
    first = false;
    writeCue(o, w.records[i]);
  }
  o += "]}";
  job.body = o;
  return true;
}

bool toolSpuLog(Job& job, std::string& error) {
  std::string view = "registers";
  if (!argString(job.args, "view", &view, false, &error)) {
    if (!error.empty()) return false;
  }
  double since = 0.0;
  long long limit = 256;
  long long trackFilter = -1;
  if (!argNumber(job.args, "since", &since, false, &error)) {
    if (!error.empty()) return false;
  }
  if (!argInt(job.args, "limit", &limit, false, &error)) {
    if (!error.empty()) return false;
  }
  if (!argInt(job.args, "track", &trackFilter, false, &error)) {
    if (!error.empty()) return false;
  }
  if (limit <= 0 || limit > 512) limit = 512;
  std::string o = "{";
  kvStr(o, "view", view);
  if (view == "modulation") {
    const ModWindow w = g_seam->modulation(static_cast<std::uint64_t>(since < 0 ? 0 : since),
                                          static_cast<std::size_t>(limit),
                                          static_cast<int>(trackFilter));
    kvUint(o, "next_since", w.nextSince);
    kvUint(o, "aged_out", w.skipped);
    kvUint(o, "from", w.from);
    kvUint(o, "to", w.to);
    kvBool(o, "recording", w.recording);
    kvUint(o, "step_frames", akseq::play::Player::kModulationStepFrames);
    o += "\"records\":[";
    for (std::size_t i = 0; i < w.records.size(); ++i) {
      const auto& r = w.records[i];
      o += "{";
      kvUint(o, "frame", r.frame);
      kvInt(o, "track", r.track);
      if (r.voice == 0xFF) {
        kvStr(o, "voice", "none");
      } else {
        kvInt(o, "voice", r.voice);
      }
      kvInt(o, "pitch", r.pitch);
      kvInt(o, "volume_left", r.volumeLeft);
      kvInt(o, "volume_right", r.volumeRight);
      kvBool(o, "vibrato", r.vibrato);
      kvBool(o, "tremolo", r.tremolo);
      kvBool(o, "pitch_slide", r.pitchSlide);
      kvBool(o, "pan_lfo", r.panLfo, false);
      o += "}";
      if (i + 1 != w.records.size()) o += ",";
    }
    o += "]}";
    job.body = o;
    return true;
  }
  if (view != "registers" && view != "modulation" && view != "rates") {
    error = "'view' must be 'registers', 'modulation' or 'rates'";
    return false;
  }
  if (view == "rates") {
    // THE PITCH-RATE VIEW: the modulation records enriched with the row facts a register alone cannot
    // answer. `stored_frames_per_sec = (pitch/4096) * 44100` is what the chip consumes; `f0_hz` divides it
    // by the row's loop body in stored frames. This is the chain that located the looped-END-block pitch
    // error (docs/135 section 6) — previously it existed only as hand-run numpy outside the app.
    const ModWindow w = g_seam->modulation(static_cast<std::uint64_t>(since < 0 ? 0 : since),
                                           static_cast<std::size_t>(limit),
                                           static_cast<int>(trackFilter));
    kvUint(o, "next_since", w.nextSince);
    kvUint(o, "aged_out", w.skipped);
    kvUint(o, "from", w.from);
    kvUint(o, "to", w.to);
    kvBool(o, "recording", w.recording);
    kvUint(o, "step_frames", akseq::play::Player::kModulationStepFrames);
    o += "\"records\":[";
    for (std::size_t i = 0; i < w.records.size(); ++i) {
      const auto& r = w.records[i];
      const std::uint32_t storedRate = i < w.storedRateHz.size() ? w.storedRateHz[i] : 0;
      const std::uint32_t loopSource = i < w.loopSourceSamples.size() ? w.loopSourceSamples[i] : 0;
      // THE CHAIN, ONE LINE EACH: the chip consumes stored frames; the row was stored from a 32000 Hz
      // S-DSP source at `storedRate`; the loop repeats `loopSource` source samples.
      const double storedFps = r.pitch > 0 ? (static_cast<double>(r.pitch) / 4096.0) * 44100.0 : 0.0;
      const double sourceFps = (storedRate > 0 && storedFps > 0.0)
          ? storedFps * 32000.0 / static_cast<double>(storedRate)
          : 0.0;
      const double f0 = loopSource > 0 ? sourceFps / static_cast<double>(loopSource) : 0.0;
      o += "{";
      kvUint(o, "frame", r.frame);
      kvInt(o, "track", r.track);
      if (r.voice == 0xFF) {
        kvStr(o, "voice", "none");
      } else {
        kvInt(o, "voice", r.voice);
      }
      kvInt(o, "pitch", r.pitch);
      kvUint(o, "stored_rate_hz", storedRate);
      kvUint(o, "loop_source_samples", loopSource);
      o += "\"stored_frames_per_sec\":" + std::to_string(storedFps) + ",";
      o += "\"source_frames_per_sec\":" + std::to_string(sourceFps) + ",";
      o += "\"f0_hz\":" + std::to_string(f0);
      o += "}";
      if (i + 1 != w.records.size()) o += ",";
    }
    o += "]}";
    job.body = o;
    return true;
  }
  // The register view IS the cue log's own records, projected onto the register fields — deliberately not
  // a second funnel, so the two can never disagree about frames.
  const CueWindow w = g_seam->cues(static_cast<std::uint64_t>(since < 0 ? 0 : since),
                                   static_cast<std::size_t>(limit), static_cast<int>(trackFilter));
  kvUint(o, "next_since", w.nextSince);
  kvUint(o, "aged_out", w.skipped);
  kvBool(o, "recording", w.recording);
  o += "\"records\":[";
  for (std::size_t i = 0; i < w.records.size(); ++i) {
    const auto& r = w.records[i];
    o += "{";
    kvUint(o, "frame", r.frame);
    kvInt(o, "track", r.track);
    if (r.voice == 0xFF) {
      kvStr(o, "voice", "none");
    } else {
      kvInt(o, "voice", r.voice);
    }
    kvStr(o, "cause", akseq::play::cueKindName(r.kind));
    kvInt(o, "adsr_low", r.adsrLow);
    kvInt(o, "adsr_high", r.adsrHigh);
    kvInt(o, "pitch", r.pitch);
    kvInt(o, "volume_left", r.volumeLeft);
    kvInt(o, "volume_right", r.volumeRight);
    kvInt(o, "envelope_level", r.envelopeLevel, false);
    o += "}";
    if (i + 1 != w.records.size()) o += ",";
  }
  o += "]}";
  job.body = o;
  return true;
}

// ---- akseq_why_silent: the reasoning, with its evidence attached ----
//
// A VERDICT PLUS THE EVIDENCE FOR IT. The order of the checks is the order of the questions a person asks,
// and each branch names the fact that decided it, because a verdict without its evidence is a guess
// wearing a label.
bool toolWhySilent(Job& job, std::string& error) {
  long long track = 0;
  double from = 0.0;
  double to = 0.0;
  if (!argInt(job.args, "track", &track, true, &error)) return false;
  if (!argNumber(job.args, "from_seconds", &from, true, &error)) return false;
  if (!argNumber(job.args, "to_seconds", &to, true, &error)) return false;
  if (to <= from) {
    error = "'to_seconds' must be greater than 'from_seconds'";
    return false;
  }

  const SnapshotInfo snap = g_seam->snapshot({static_cast<int>(track)});
  const TrackState* ts = nullptr;
  for (const TrackState& t : snap.tracks) {
    if (t.index == static_cast<int>(track)) ts = &t;
  }
  if (ts == nullptr || !ts->exists) {
    error = "no such track in the loaded song";
    return false;
  }

  // The cue window covering [from, to]. Reads the retained ring; if the window is older than the ring the
  // evidence is incomplete and that is REPORTED rather than silently narrowing the answer.
  const CueWindow w = g_seam->cues(0, 512, static_cast<int>(track));
  if (!w.recording && w.records.empty()) {
    error =
        "no cue records are retained for this track: recording starts when the MCP server does, and the "
        "track may not have played since. Play the window again with the server enabled.";
    return false;
  }

  // Which cues fall inside the window. The frame-to-seconds conversion uses the OUTPUT RATE, which is the
  // clock the trace itself is stamped in — the cue log is in output frames by construction (see
  // `Player::CueRecord::frame`), so this is the same conversion the render makes and not a second opinion
  // about time.
  constexpr double kFramesPerSecond = 44100.0;
  std::size_t notesIn = 0;
  std::size_t offsIn = 0;
  std::uint64_t firstOffFrame = 0;
  bool sawAnyOff = false;
  for (const auto& r : w.records) {
    const double s = static_cast<double>(r.frame) / kFramesPerSecond;
    if (s < from || s > to) continue;
    const std::string kind = akseq::play::cueKindName(r.kind);
    if (kind == "NoteOn") ++notesIn;
    if (kind == "NoteOff") {
      ++offsIn;
      if (!sawAnyOff) {
        firstOffFrame = r.frame;
        sawAnyOff = true;
      }
    }
  }

  // The verdict, in the order the questions come. Order matters as much as the checks: "the track is
  // muted" explains silence that has nothing to do with the sequence, so it is asked before anything about
  // cues; and a note that ENDED inside the window is a different finding from a window with no note at all.
  std::string verdict;
  std::string why;
  const bool noteInWindow = notesIn > 0;
  const bool offInWindow = offsIn > 0;
  if (ts->muteState != 0) {
    verdict = "track_muted";
    why = ts->muteState == 2 ? "the track is the solo selection and its mask silences it"
                             : "the track is muted, so no cue in this window can be heard";
  } else if (!noteInWindow && !offInWindow) {
    verdict = "no_note";
    why = "the sequencer emitted no NoteOn or NoteOff for this track inside the window";
  } else if (noteInWindow && offInWindow) {
    verdict = "note_ended";
    why = "a NoteOn and a NoteOff both fall inside the window, so the note ended within it";
  } else if (ts->voice < 0) {
    verdict = "voice_stolen";
    why = "a note was emitted in the window but the track holds no chip voice at the snapshot instant";
  } else if (!ts->sounding && ts->envelopeLevel == 0) {
    verdict = "envelope_at_zero";
    why = "the voice is not audible and its envelope level is zero: the note was released or its "
          "envelope ran out";
  } else if (ts->articulation < 0) {
    verdict = "sample_missing";
    why = "the track's articulation did not resolve, so the voice has no sample to play; check akseq_bank";
  } else {
    verdict = "not_silent";
    why = "the evidence does not show silence: the track has a voice and a non-zero envelope level";
  }

  std::string o = "{";
  kvStr(o, "verdict", verdict);
  kvStr(o, "why", why);
  kvInt(o, "track", track);
  kvNum(o, "from_seconds", from);
  kvNum(o, "to_seconds", to);
  o += "\"evidence\":{";
  kvInt(o, "note_on_cues_in_window", static_cast<long long>(notesIn));
  kvInt(o, "note_off_cues_in_window", static_cast<long long>(offsIn));
  kvBool(o, "any_note_off_seen", sawAnyOff);
  kvUint(o, "first_note_off_frame", sawAnyOff ? firstOffFrame : 0);
  kvInt(o, "mute_state", ts->muteState);
  kvBool(o, "sounding", ts->sounding);
  kvInt(o, "envelope_level", ts->envelopeLevel);
  kvInt(o, "voice", ts->voice);
  kvInt(o, "articulation", ts->articulation);
  kvInt(o, "current_key", ts->currentKey);
  kvUint(o, "records_scanned", static_cast<unsigned long long>(w.records.size()));
  kvUint(o, "records_aged_out_before_window", w.skipped);
  kvBool(o, "recording", w.recording);
  kvUint(o, "next_since", w.nextSince, false);
  o += "}}";
  job.body = o;
  return true;
}

bool toolAnalysis(Job& job, const std::string& name, std::string& error) {
  std::string path;
  if (!argString(job.args, "path", &path, true, &error)) return false;
  if (name == "akseq_decode") return g_seam->decodeFile(path, &job.body, &error);
  if (name == "akseq_coverage") return g_seam->coverageFile(path, &job.body, &error);
  if (name == "akseq_roundtrip") return g_seam->roundtripFile(path, &job.body, &error);
  if (name == "akseq_bank") return g_seam->bankFile(path, &job.body, &error);
  if (name == "akseq_digest") {
    std::string expected;
    if (!argString(job.args, "expect", &expected, false, &error)) {
      if (!error.empty()) return false;
    }
    return g_seam->digestFile(path, expected, &job.body, &error);
  }
  error = "internal: unhandled analysis tool";
  return false;
}

// THE RUNNER. Executed by `Dispatcher::customEvent`, i.e. on the GUI thread. It sets `job.body` or
// `job.error`, and the dispatcher publishes the result afterwards.
void runJob(Job& job) {
  if (g_seam == nullptr) {
    job.ok = false;
    job.error = "the MCP seam is not attached (the window was not constructed?)";
    return;
  }
  const ToolDef* def = findTool(job.tool);
  if (def == nullptr) {
    job.ok = false;
    job.error = "unknown tool '" + job.tool + "'";
    return;
  }
  if (isP2Tool(job.tool)) {
    // A P2 TOOL IS SPECIALISED AND HAS MANY OPTIONAL PARAMETERS, so it goes through the seam's single
    // `invoke` door rather than a typed virtual per tool (see `DebugSeam::invoke` for why). The seam answers
    // false with a SENTENCE for a name it does not implement, so a tool listed in `tools/list` and not built
    // is a named refusal rather than an empty success — which was this branch's whole content before the P2
    // tools landed, and is still what an unimplemented one gets.
    const std::string name = job.tool;
    const bool ok = g_seam->invoke(name, serializeJson(job.args), &job.body, &job.error);
    job.ok = ok;
    if (!ok && job.error.empty()) {
      job.error = "'" + name + "' failed without a reason (this is a defect)";
    }
    return;
  }
  const std::string name = job.tool;
  bool ok = false;
  if (name == "akseq_status") ok = toolStatus(job, job.error);
  else if (name == "akseq_song_fingerprint") ok = toolSongFingerprint(job, job.error);
  else if (name == "akseq_snapshot") ok = toolSnapshot(job, job.error);
  else if (name == "akseq_track") ok = toolTrack(job, job.error);
  else if (name == "akseq_cue_log") ok = toolCueLog(job, job.error);
  else if (name == "akseq_spu_log") ok = toolSpuLog(job, job.error);
  else if (name == "akseq_why_silent") ok = toolWhySilent(job, job.error);
  else if (name.rfind("akseq_", 0) == 0 &&
           (name == "akseq_load_song" || name == "akseq_play" || name == "akseq_pause" ||
            name == "akseq_stop" || name == "akseq_seek" || name == "akseq_set_loop" ||
            name == "akseq_mute" || name == "akseq_solo" || name == "akseq_panic")) {
    ok = toolTransport(job, name, job.error);
  } else {
    ok = toolAnalysis(job, name, job.error);
  }
  job.ok = ok;
  if (!ok && job.error.empty()) job.error = "the tool failed without a reason (this is a defect)";
}

// ============================================================================
// §6  the JSON-RPC layer
// ============================================================================

std::string rpcResult(const std::string& idRaw, const std::string& resultJson) {
  std::string o = "{\"jsonrpc\":\"2.0\",\"id\":";
  o += idRaw.empty() ? "null" : idRaw;
  o += ",\"result\":";
  o += resultJson;
  o += "}";
  return o;
}

std::string rpcError(const std::string& idRaw, int code, const std::string& message) {
  std::string o = "{\"jsonrpc\":\"2.0\",\"id\":";
  o += idRaw.empty() ? "null" : idRaw;
  o += ",\"error\":{\"code\":";
  o += std::to_string(code);
  o += ",\"message\":\"";
  jsonEscape(o, message);
  o += "\"}}";
  return o;
}

// An MCP tool result: the payload as text, plus `isError` when the tool refused. The payload is JSON in a
// string, which is the shape MCP uses and the shape the reference server uses, so a client written
// against either works with both.
std::string toolContent(const std::string& payloadJson, bool isError) {
  std::string o = "{\"content\":[{\"type\":\"text\",\"text\":\"";
  jsonEscape(o, payloadJson);
  o += "\"}],\"isError\":";
  o += isError ? "true" : "false";
  o += "}";
  return o;
}

std::string handleRpcDocument(const std::string& body) {
  g_requests.fetch_add(1);
  Json root;
  JsonParser parser(body);
  if (!parser.parse(&root) || root.type != Json::Type::Object) {
    g_setError("malformed JSON-RPC request");
    return rpcError("", -32700, std::string("parse error: ") + parser.error());
  }
  const Json* id = root.find("id");
  std::string idRaw;
  if (id != nullptr) {
    if (id->isNum()) {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(id->number));
      idRaw = buf;
    } else if (id->isStr()) {
      idRaw = "\"";
      jsonEscape(idRaw, id->str);
      idRaw += "\"";
    }
  }
  const Json* methodJson = root.find("method");
  if (methodJson == nullptr || !methodJson->isStr()) {
    return rpcError(idRaw, -32600, "invalid request: 'method' must be a string");
  }
  const std::string method = methodJson->str;

  if (method == "initialize") {
    std::string o = "{\"protocolVersion\":\"";
    o += kProtocolVersion;
    o += "\",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"";
    o += kServerName;
    o += "\",\"version\":\"";
    o += kServerVersion;
    o += "\"},\"instructions\":\"8Cetra debug seam. Tools are prefixed akseq_. Read docs/47-mcp-and-"
         "debugging.md section 5 for diagnosis recipes. The log tools use a cursor: pass next_since back; "
         "aged_out reports records that have left the ring.\"}";
    return rpcResult(idRaw, o);
  }
  if (method == "ping") return rpcResult(idRaw, "{}");
  if (method == "tools/list") {
    // A LOCAL STRUCT RATHER THAN A LAMBDA, and it is not a style choice: MSVC rejects `const auto emit =
    // [&](...)` here with C2513 ("'const auto': no variable declared before '='"), so the loop is written
    // out with a plain helper function instead. Nothing about the output changes.
    std::string o = "{\"tools\":[";
    bool first = true;
    const auto appendTool = [](std::string& out, bool& firstTool, const ToolDef& t) {
      if (!firstTool) out += ",";
      firstTool = false;
      out += "{\"name\":\"";
      out += t.name;
      out += "\",\"description\":\"";
      jsonEscape(out, t.desc);
      out += "\",\"inputSchema\":";
      out += t.schema;
      out += "}";
    };
    for (const ToolDef& t : kTools) appendTool(o, first, t);
    for (const ToolDef& t : kToolsP2) appendTool(o, first, t);
    o += "]}";
    return rpcResult(idRaw, o);
  }
  if (method != "tools/call") {
    return rpcError(idRaw, -32601, "method not found: " + method);
  }

  // tools/call
  const Json* params = root.find("params");
  if (params == nullptr || params->type != Json::Type::Object) {
    return rpcError(idRaw, -32602, "invalid params: 'params' must be an object");
  }
  const Json* nameJson = params->find("name");
  if (nameJson == nullptr || !nameJson->isStr()) {
    return rpcError(idRaw, -32602, "invalid params: 'name' must be a string");
  }
  auto job = std::make_shared<Job>();
  job->tool = nameJson->str;
  if (const Json* argsJson = params->find("arguments"); argsJson != nullptr) {
    if (argsJson->type != Json::Type::Object) {
      return rpcError(idRaw, -32602, "invalid params: 'arguments' must be an object");
    }
    job->args = *argsJson;
  } else {
    job->args.type = Json::Type::Object;
  }
  const ToolDef* def = findTool(job->tool);
  if (def == nullptr) {
    return rpcResult(idRaw, toolContent(
                                std::string("{\"error\":\"unknown tool '") + job->tool + "'\"}", true));
  }
  // The analysis wrappers decode and hash whole files, so they get their own deadline. A caller reading
  // the tool description knows which tools are slow. The P2 tools get it too: a render, an oracle trace and a
  // bounded gate run are all seconds-long by nature, and a 5 s deadline would refuse work that is progressing
  // — MEASURED as `akseq_ui_click` timing out, because one slow window render in the same run held the GUI
  // thread past the deadline for every other queued job.
  // The two process-running tools are slower than the analysis deadline by nature and now wait with a
  // pumped event loop instead of blocking the GUI thread; their job deadlines are raised to match the wait
  // (UI-02). Everything else slow keeps the 60 s analysis deadline.
  if (job->tool == "akseq_run_gate") {
    job->timeoutMs = 310000;
  } else if (job->tool == "akseq_oracle_trace") {
    job->timeoutMs = 190000;
  } else if (!def->gui || isP2Tool(job->tool) || std::string(def->name).rfind("akseq_decode", 0) == 0 ||
      std::string(def->name).rfind("akseq_coverage", 0) == 0 ||
      std::string(def->name).rfind("akseq_roundtrip", 0) == 0 ||
      std::string(def->name).rfind("akseq_bank", 0) == 0 ||
      std::string(def->name).rfind("akseq_digest", 0) == 0) {
    job->timeoutMs = kAnalysisTimeoutMs;
  }
  // WITHOUT A RUNNING SERVER, RUN THE JOB HERE. This is the in-process test path (see
  // `handleRpcForTest`): there is no dispatcher because `start()` was never called, and the caller IS the
  // GUI thread — which is the thread the dispatcher would have marshalled to, so running it directly is the
  // same execution, minus the hop. With a server running, the normal queue-and-wait path is used.
  if (g_dispatcher == nullptr) {
    runJob(*job);
    g_jobs.fetch_add(1);
    if (!job->ok) {
      std::string payload = "{\"error\":\"";
      jsonEscape(payload, job->error);
      payload += "\"}";
      return rpcResult(idRaw, toolContent(payload, true));
    }
    return rpcResult(idRaw, toolContent(job->body.empty() ? "{}" : job->body, false));
  }
  const bool answered = submitAndWait(job);
  if (!answered) {
    std::string payload = "{\"error\":\"";
    jsonEscape(payload, job->error);
    payload += "\"}";
    return rpcResult(idRaw, toolContent(payload, true));
  }
  g_jobs.fetch_add(1);
  if (!job->ok) {
    std::string payload = "{\"error\":\"";
    jsonEscape(payload, job->error);
    payload += "\"}";
    return rpcResult(idRaw, toolContent(payload, true));
  }
  return rpcResult(idRaw, toolContent(job->body.empty() ? "{}" : job->body, false));
}

// ============================================================================
// §7  the HTTP transport and the lifecycle
// ============================================================================
//
// ONE CLIENT AT A TIME, on the transport thread. The reference implementation accepts, serves and closes
// in a loop too, and a second concurrent client simply waits — which is the right trade for a debug seam:
// no per-connection state to leak, no pool, and the deadline still bounds a wedged reader to 5 s.

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
using SockLen = int;
void closeSocket(SocketHandle s) { closesocket(s); }
int lastSocketError() { return WSAGetLastError(); }
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
using SockLen = socklen_t;
void closeSocket(SocketHandle s) {
  ::shutdown(s, SHUT_RDWR);
  ::close(s);
}
int lastSocketError() { return errno; }
#endif

SocketHandle g_listenSocket = kInvalidSocket;
std::thread g_serverThread;
std::atomic<bool> g_threadAlive{false};

void httpSend(SocketHandle s, int code, const char* status, const std::string& body,
              const char* contentType) {
  char header[512];
  int n = std::snprintf(header, sizeof(header),
                        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
                        "Connection: close\r\n\r\n",
                        code, status, contentType, static_cast<int>(body.size()));
  // snprintf returns the WOULD-BE length on truncation and a negative value on failure; either fed to
  // `send` reads past (or before) the buffer. Clamp to what is actually in `header`.
  if (n < 0) n = 0;
  if (n > static_cast<int>(sizeof(header)) - 1) n = static_cast<int>(sizeof(header)) - 1;
  send(s, header, n, 0);
  std::size_t sent = 0;
  while (sent < body.size()) {
    const int k = static_cast<int>(send(s, body.data() + sent, static_cast<int>(body.size() - sent), 0));
    if (k <= 0) break;
    sent += static_cast<std::size_t>(k);
  }
}

// Read one request, bounded. Returns false on timeout, oversize, or a closed socket — the repo's "never
// spin without a global deadline" rule, applied to serving as well as to probing.
bool httpReadRequest(SocketHandle s, std::string& method, std::string& target, std::string& body) {
  std::string raw;
  char buf[4096];
  std::size_t headerEnd = std::string::npos;
  const std::uint64_t deadline = steadyMillis() + kJobTimeoutMs;
  while (headerEnd == std::string::npos) {
    if (steadyMillis() > deadline) return false;
    const int n = static_cast<int>(recv(s, buf, static_cast<int>(sizeof(buf)), 0));
    if (n <= 0) return false;
    raw.append(buf, static_cast<std::size_t>(n));
    if (raw.size() > 65536) return false;
    headerEnd = raw.find("\r\n\r\n");
  }
  const std::string head = raw.substr(0, headerEnd + 2);
  const std::string already = raw.substr(headerEnd + 4);

  const std::size_t sp1 = head.find(' ');
  const std::size_t sp2 = head.find(' ', sp1 == std::string::npos ? 0 : sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
  method = head.substr(0, sp1);
  target = head.substr(sp1 + 1, sp2 - sp1 - 1);

  std::string lower;
  lower.reserve(head.size());
  for (char c : head) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  // AUDIT 06 L-07: refuse a browser-originated request outright. The seam is a local debug endpoint, not
  // a web API; the wildcard CORS header that used to be sent let a malicious page POST a simple
  // `text/plain` request (no preflight) and read the answer, i.e. drive akseq_load_song/play/etc. on the
  // user's machine. No local tool sends Origin, so rejecting it costs nothing legitimate.
  if (lower.find("\norigin:") != std::string::npos) return false;
  // DNS rebinding defense-in-depth: if Host is sent, require a loopback hostname.
  if (const std::size_t hostPos = lower.find("\nhost:"); hostPos != std::string::npos) {
    const std::size_t valStart = hostPos + 6;
    const std::size_t lineEnd = lower.find('\r', valStart);
    std::string host = lower.substr(valStart, lineEnd == std::string::npos ? std::string::npos : lineEnd - valStart);
    while (!host.empty() && (host.front() == ' ' || host.front() == '\t')) host.erase(host.begin());
    while (!host.empty() && (host.back() == ' ' || host.back() == '\t')) host.pop_back();
    if (!host.empty() && host.front() == '[') {
      const std::size_t closeBracket = host.find(']');
      if (closeBracket == std::string::npos) return false;
      host = host.substr(0, closeBracket + 1);
    } else if (const std::size_t colon = host.find(':'); colon != std::string::npos) {
      host.resize(colon);
    }
    if (host != "127.0.0.1" && host != "localhost" && host != "[::1]") return false;
  }
  std::size_t contentLength = 0;
  if (const std::size_t cl = lower.find("content-length:"); cl != std::string::npos) {
    contentLength = static_cast<std::size_t>(std::atoll(head.c_str() + cl + 15));
  }
  if (contentLength > 262144) return false;
  body = already;
  while (body.size() < contentLength) {
    if (steadyMillis() > deadline) return false;
    const int n = static_cast<int>(recv(s, buf, static_cast<int>(sizeof(buf)), 0));
    if (n <= 0) return false;
    body.append(buf, static_cast<std::size_t>(n));
    if (body.size() > 262144) return false;
  }
  body.resize(contentLength);
  return true;
}

void serverThreadMain() {
  for (;;) {
    sockaddr_in peer{};
    SockLen peerLen = sizeof(peer);
    const SocketHandle client =
        accept(g_listenSocket, reinterpret_cast<sockaddr*>(&peer), &peerLen);
    if (client == kInvalidSocket) break;  // the listener was closed: stop
    // LOOPBACK ONLY. A peer that is not 127.0.0.1 is closed without being served, so the seam cannot be
    // reached from another machine even if the port is guessed.
    if (peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
      closeSocket(client);
      continue;
    }
    g_clientsActive.fetch_add(1);
    g_clientsTotal.fetch_add(1);
#ifdef _WIN32
    DWORD timeout = kJobTimeoutMs;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
    timeval timeout{};
    timeout.tv_sec = kJobTimeoutMs / 1000;
    timeout.tv_usec = (kJobTimeoutMs % 1000) * 1000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif

    std::string method;
    std::string target;
    std::string body;
    if (httpReadRequest(client, method, target, body)) {
      if (method == "POST" && (target == "/mcp" || target == "/")) {
        httpSend(client, 200, "OK", handleRpcDocument(body), "application/json");
      } else if (method == "POST") {
        httpSend(client, 404, "Not Found",
                 "{\"error\":\"POST to /mcp (this server speaks JSON-RPC, not REST)\"}", "application/json");
      } else if (method == "GET") {
        std::string page = std::string(kServerName) + " " + kServerVersion +
                           " - POST JSON-RPC 2.0 to /mcp (initialize, tools/list, tools/call, ping)\n";
        httpSend(client, 200, "OK", page, "text/plain");
      } else if (method == "OPTIONS") {
        httpSend(client, 204, "No Content", "", "text/plain");
      } else {
        httpSend(client, 405, "Method Not Allowed", "{\"error\":\"use POST /mcp\"}", "application/json");
      }
    }
    closeSocket(client);
    g_clientsActive.fetch_sub(1);
  }
  g_threadAlive.store(false);
}

}  // namespace
}  // namespace akseq::mcp

// ============================================================================
// the public surface (akseq_mcp.h)
// ============================================================================
namespace akseq::mcp {

bool start(int port, DebugSeam* seam) {
  if (port <= 0) {
    // INERT: no WSAStartup, no thread, no socket. This is the line that makes `--mcp-port 0` free.
    std::printf("[akseq-mcp] disabled (no --mcp-port / AKSEQ_MCP_PORT)\n");
    std::fflush(stdout);
    return false;
  }
  if (running()) return true;
  if (seam == nullptr) {
    std::printf("[akseq-mcp] refused: no debug seam was supplied\n");
    std::fflush(stdout);
    g_setError("no debug seam supplied");
    return false;
  }
  g_seam = seam;

#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::printf("[akseq-mcp] WSAStartup failed\n");
    std::fflush(stdout);
    g_setError("WSAStartup failed");
    return false;
  }
#endif

  // THE DISPATCHER IS CREATED HERE, ON THE GUI THREAD — which is what makes every tool call run on the
  // thread that owns the widgets and the Player. `main()` calls this after the window exists and before
  // `app.exec()`, so the object outlives every job it will receive.
  g_dispatcher = new Dispatcher(&runJob);

  g_listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (g_listenSocket == kInvalidSocket) {
    std::printf("[akseq-mcp] socket() failed\n");
    g_setError("socket() failed");
    releaseDispatcher();
#ifdef _WIN32
    WSACleanup();
#endif
    return false;
  }
  int noDelay = 1;
  setsockopt(g_listenSocket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay),
             sizeof(noDelay));
  // SO_REUSEADDR so a restart during development does not need a minute of TIME_WAIT.
  int reuse = 1;
  setsockopt(g_listenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
             sizeof(reuse));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // 127.0.0.1 ONLY
  addr.sin_port = htons(static_cast<std::uint16_t>(port));
  if (bind(g_listenSocket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    std::printf("[akseq-mcp] bind 127.0.0.1:%d failed (%d) - port in use?\n", port, lastSocketError());
    std::fflush(stdout);
    g_setError("bind failed - port in use");
    closeSocket(g_listenSocket);
    g_listenSocket = kInvalidSocket;
    releaseDispatcher();
#ifdef _WIN32
    WSACleanup();
#endif
    return false;
  }
  if (listen(g_listenSocket, 4) != 0) {
    std::printf("[akseq-mcp] listen failed (%d)\n", lastSocketError());
    g_setError("listen failed");
    closeSocket(g_listenSocket);
    g_listenSocket = kInvalidSocket;
    releaseDispatcher();
#ifdef _WIN32
    WSACleanup();
#endif
    return false;
  }

  g_listenPort = port;
  g_startTick = steadyMillis();
  g_setError("none");
  g_running.store(true);
  g_threadAlive.store(true);
  g_serverThread = std::thread(&serverThreadMain);

  // ONE LINE ON STDOUT, FLUSHED, so a `.ps1` can wait for readiness exactly as it waits for Mesen's.
  std::printf("[akseq-mcp] listening on http://127.0.0.1:%d/mcp\n", port);
  std::fflush(stdout);
  return true;
}

void stop() {
  if (!g_threadAlive.load() && g_listenSocket == kInvalidSocket) return;
  g_running.store(false);
  if (g_listenSocket != kInvalidSocket) {
    closeSocket(g_listenSocket);  // unblocks accept()
    g_listenSocket = kInvalidSocket;
  }
  if (g_serverThread.joinable()) g_serverThread.join();
  g_threadAlive.store(false);

  // DRAIN ANYTHING STILL QUEUED so a waiter cannot be left waiting: a job posted just before the shutdown
  // would otherwise time out against a dispatcher nobody is pumping any more.
  for (;;) {
    std::shared_ptr<Job> job;
    {
      std::lock_guard<std::mutex> lock(g_queueMutex);
      if (g_queue.empty()) break;
      job = g_queue.front();
      g_queue.pop_front();
    }
    if (job) {
      {
        std::lock_guard<std::mutex> lock(job->m);
        job->ok = false;
        if (job->error.empty()) job->error = "the MCP server stopped before this job ran";
        job->done = true;
      }
      job->cv.notify_all();
    }
  }

  delete g_dispatcher;
  g_dispatcher = nullptr;
  g_seam = nullptr;
  if (g_listenPort != 0) {
    std::printf("[akseq-mcp] stopped (requests=%lld jobs=%lld)\n", g_requests.load(), g_jobs.load());
    std::fflush(stdout);
  }
  g_listenPort = 0;
#ifdef _WIN32
  WSACleanup();
#endif
}

bool running() { return g_running.load() && g_threadAlive.load(); }

int port() { return g_listenPort; }

int statusJson(char* buf, int cap) {
  if (buf == nullptr || cap <= 0) return -1;
  std::string o = "{";
  kvBool(o, "running", running());
  kvInt(o, "port", g_listenPort);
  kvUint(o, "uptime_s", g_uptimeSeconds());
  kvUint(o, "requests", static_cast<unsigned long long>(g_requests.load()));
  kvUint(o, "jobs", static_cast<unsigned long long>(g_jobs.load()));
  kvInt(o, "clients_active", g_clientsActive.load());
  kvUint(o, "clients_total", static_cast<unsigned long long>(g_clientsTotal.load()));
  kvStr(o, "last_error", g_lastError());
  kvInt(o, "tools", static_cast<long long>(toolCountAll()), false);
  o += "}";
  if (static_cast<int>(o.size()) + 1 > cap) return -1;
  std::memcpy(buf, o.c_str(), o.size() + 1);
  return static_cast<int>(o.size());
}

// THE TEST HOOK: the real dispatch, without a socket. It is on the CALLING thread, so a caller must be the
// GUI thread (or must have pumped the event loop); the gate uses it from the application itself, and the
// socket-based probe covers the framed path.
std::string handleRpcForTest(const std::string& requestBody) { return handleRpcDocument(requestBody); }

void attachSeamForTest(DebugSeam* seam) { g_seam = seam; }

int toolCount() { return static_cast<int>(toolCountAll()); }

}  // namespace akseq::mcp


