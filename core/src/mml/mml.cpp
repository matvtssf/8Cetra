// Akao Sequencer — MML view of the sequence model. See `akseq/mml/mml.h` for the design, the
// dialect table, the places BRR890's handover and this project's decoder disagree, and what the
// round trip refuses to do.
//
// Two properties are worth restating here, because every line below is organised around them:
//
//   * THE TEXT AND THE MODEL ARE ONE THING. `toMml` and `fromMml` share one table of token
//     spellings, so a form that can be printed can be read and nothing else can. Where the table
//     cannot express a byte, `$XX` does, and the raw form is total.
//
//   * THE BYTES ARE THE SOURCE OF TRUTH, NOT THE TOKEN NAME. A note byte is `pitchClass * 11 +
//     lengthIndex` over all 154 bytes 0x00-0x99, which is a bijection; the suffix table is the
//     eleven length indices. Nothing here re-derives a duration, a tick or a key — the decoder owns
//     those, `fromMml` re-decodes, and that is why there is exactly one implementation of the
//     timing rule in the tree.

#include "akseq/mml/mml.h"

#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::mml {
namespace {

using codec::akao::kHeaderSize;

// ---------------------------------------------------------------------------
// Spelling tables
// ---------------------------------------------------------------------------

// The eleven length suffixes, indexed by `opcode % 11`. This is BRR890 `_ticks_to_mml_length`
// (`akao_mml.py`), which is a bijection over the eleven delta-time values
// (`codec::akao::deltaTimeTable()` = 192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4), so a suffix names the
// BYTE rather than a musical fraction to be recomputed.
constexpr std::array<std::string_view, 11> kLengthTokens{
    "1", "2", "4", "8", "16", "32", "64", "6", "12", "24", "48"};

// The pitch-class words, indexed by `opcode / 11`, i.e. 0..13. 12 is the tie, 13 the rest; the
// reference reaches the rest through `.get(pitch, 'r')`, which is this table with a default.
constexpr std::array<const char*, 14> kPitchTokens{
    "c", "c+", "d", "d+", "e", "f", "f+", "g", "g+", "a", "a+", "b", "^", "r"};

// How a token's argument list becomes operand bytes, and back.
enum class Style : std::uint8_t {
  None,     // no operands at all
  U8,       // one byte, printed unsigned decimal
  S8,       // one byte, printed signed decimal
  U8U8,     // two bytes, comma separated, unsigned
  U8x3,     // three bytes, comma separated, unsigned
  U16,      // one little-endian 16-bit value, printed unsigned decimal
  U8U16,    // u8 then a little-endian u16
  U16Hex,   // one little-endian 16-bit value, printed 0xNNNN
  U16BE,    // one BIG-endian 16-bit value, printed 0xNNNN
  U8U16BE,  // u8 then a BIG-endian u16, both printed 0xNN
  Hex8,     // one byte, printed 0xNN
};

// One spelling whose argument count is fixed by its style. `word` is the whole printable head,
// including a leading `%` where the dialect has one. Each (word, argCount) pair is unique across the
// table and each opcode appears once, which is what makes both lookups total.
struct Form {
  const char* word;
  std::uint8_t opcode;
  Style style;
};

constexpr Form kForms[] = {
    // The `@` family. `@@` and `@-` are different words, so longest-match resolves them.
    {"@", 0xA1, Style::Hex8},
    {"@@", 0xF2, Style::Hex8},
    {"@-", 0xF9, Style::None},
    {"%end", 0xA0, Style::None},

    // Level and expression. `v` is 0xA3 Volume and `%x` is 0xA8 Expression: see the header note on
    // why BRR890's FF7 decompile swap is not ported.
    {"v", 0xA3, Style::U8},
    {"m", 0xA4, Style::U8U8},  // pitch bend: mT,D
    {"o", 0xA5, Style::U8},
    {"%x", 0xA8, Style::U8},
    {"%x", 0xA9, Style::U8U8},
    {"p", 0xAA, Style::U8},
    {"p", 0xAB, Style::U8U8},
    {"%c", 0xAC, Style::U8},
    {"%A", 0xAD, Style::U8},
    {"%D", 0xAE, Style::U8},
    {"%SL", 0xAF, Style::U8},
    {"%D", 0xB0, Style::U8U8},
    {"%SR", 0xB1, Style::U8},
    {"%R", 0xB2, Style::U8},
    {"%A", 0xB3, Style::None},
    {"m", 0xB4, Style::U8x3},  // vibrato: mD,R,W (the 4-arg form is the merged pair below)
    {"M", 0xB5, Style::U8},
    {"m", 0xB6, Style::None},
    {"%AM", 0xB7, Style::U8},
    {"v", 0xB8, Style::U8x3},  // tremolo
    {"V", 0xB9, Style::U8},
    {"v", 0xBA, Style::None},
    {"%SM", 0xBB, Style::U8},
    {"%PL", 0xBC, Style::U8U8},
    {"%PLD", 0xBD, Style::U8},
    {"p", 0xBE, Style::None},
    {"%RM", 0xBF, Style::U8},
    {"%K", 0xC0, Style::S8},
    {"%k", 0xC1, Style::S8},
    {"%r1", 0xC2, Style::None},
    {"%r0", 0xC3, Style::None},
    {"%n1", 0xC4, Style::None},  // the C4+AC pair is the merged form below
    {"%n0", 0xC5, Style::None},
    {"%f1", 0xC6, Style::None},
    {"%f0", 0xC7, Style::None},
    {"%reset", 0xCB, Style::None},
    {"%s1", 0xCC, Style::None},
    {"%s0", 0xCD, Style::None},
    {"%N", 0xCE, Style::U8},
    {"%NR", 0xCF, Style::U8},
    {"%l1", 0xD0, Style::None},
    {"%l0", 0xD1, Style::None},
    {"%F", 0xD2, Style::U8},
    {"%FR", 0xD3, Style::U8},
    {"%P", 0xD8, Style::S8},
    {"%p", 0xD9, Style::S8},
    {"%po", 0xDA, Style::U8},
    {"%po", 0xDB, Style::None},
    {"M", 0xDD, Style::U8U8},
    {"V", 0xDE, Style::U8U8},
    {"P", 0xDF, Style::U8U8},
    {"t", 0xE8, Style::U16},
    {"t", 0xE9, Style::U8U16},
    {"%rv", 0xEA, Style::U16BE},
    {"%rv", 0xEB, Style::U8U16BE},
    {"%ts", 0xFD, Style::U8U8},
    {"%bar", 0xFE, Style::U16Hex},
};

// The branch family. Printed with a RESOLVED ABSOLUTE destination — which BRR890 does not do, because
// it prints `|` for 0xF0/0xF1 and stops at 0xEE, losing both operands and making a binary round trip
// impossible. The model already carries the destination as `Event::target`, so this costs nothing and
// the parser recomputes the relative field from the instruction's own offset.
constexpr std::array<std::string_view, 4> kJumpWords{"%jump", "%cpujump", "%branch", "%break"};

// The merged pairs: one printed token, two opcodes, and they are only ever printed when the model
// really holds the two events adjacent to each other. BRR890's decompiler does the same for
// 0xB4/0xB5, 0xB8/0xB9 and 0xBC/0xBD; 0xC4/0xAC is its `%n1,clock`, and 0xA1/0xF8 and 0xF2/0xF8 are
// its `@N,depth` alternate key-on ("instrument followed by F8 alternate key-on", handover §7).
struct Merged {
  const char* word;
  std::uint8_t first;
  std::uint8_t second;
  int args;  // arguments the merged token carries
};

constexpr Merged kMerged[] = {
    {"m", 0xB4, 0xB5, 4},
    {"v", 0xB8, 0xB9, 4},
    {"p", 0xBC, 0xBD, 3},
    {"%n1", 0xC4, 0xAC, 1},
    {"@", 0xA1, 0xF8, 2},
    {"@@", 0xF2, 0xF8, 2},
};

constexpr int argCountOf(Style style) noexcept {
  switch (style) {
    case Style::None: return 0;
    case Style::U8:
    case Style::S8:
    case Style::U16:
    case Style::U16Hex:
    case Style::U16BE:
    case Style::Hex8: return 1;
    case Style::U8U8:
    case Style::U8U16:
    case Style::U8U16BE: return 2;
    case Style::U8x3: return 3;
  }
  return 0;
}

// The form for an opcode, or null when the opcode is printed some other way (a note, a jump, a
// bracket) or as raw bytes.
const Form* formForOpcode(std::uint8_t opcode) noexcept {
  for (const Form& f : kForms) {
    if (f.opcode == opcode) return &f;
  }
  return nullptr;
}

// The form for a word with exactly `args` arguments, or null. Several words appear twice
// (`v`, `p`, `m`, `M`, `V`, `P`, `t`, `%x`, `%D`, `%A`, `%po`, `%rv`, `%n1`) and the argument count
// is what tells them apart — which is exactly how BRR890's own decompiler disambiguates them.
const Form* formForWord(std::string_view word, int args) noexcept {
  for (const Form& f : kForms) {
    if (word == f.word && argCountOf(f.style) == args) return &f;
  }
  return nullptr;
}

const Merged* mergedForWord(std::string_view word, int args) noexcept {
  for (const Merged& m : kMerged) {
    if (word == m.word && m.args == args) return &m;
  }
  return nullptr;
}

const Merged* mergedForFirst(std::uint8_t first) noexcept {
  for (const Merged& m : kMerged) {
    if (m.first == first) return &m;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// Emitter
// ---------------------------------------------------------------------------

std::string hexByte(std::uint8_t v) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "0x%02X", v);
  return buf;
}

std::string noteText(std::uint8_t opcode) {
  // `opcode <= 0x99` is the note range and the split is exact: 154 bytes over 14 pitch classes and
  // 11 length indices. Nothing here consults the model's category — see the 0x83 note in the header.
  const int pitchClass = opcode / 11;
  const int lengthIndex = opcode % 11;
  return std::string(pitchToken(pitchClass)) +
         std::string(kLengthTokens[static_cast<std::size_t>(lengthIndex)]);
}

std::string argumentsText(Style style, const Event& e) {
  const auto u8 = [&](std::size_t i) { return static_cast<unsigned>(e.raw[i]); };
  const auto s8 = [&](std::size_t i) {
    return static_cast<int>(static_cast<std::int8_t>(e.raw[i]));
  };
  const auto u16le = [&]() {
    return static_cast<unsigned>(e.raw[0]) | (static_cast<unsigned>(e.raw[1]) << 8);
  };
  const auto u16be = [&]() {
    return (static_cast<unsigned>(e.raw[0]) << 8) | static_cast<unsigned>(e.raw[1]);
  };
  char buf[64];
  switch (style) {
    case Style::None:
      return {};
    case Style::U8:
    case Style::Hex8:
      if (style == Style::Hex8) return hexByte(e.raw[0]);
      std::snprintf(buf, sizeof(buf), "%u", u8(0));
      return buf;
    case Style::S8:
      std::snprintf(buf, sizeof(buf), "%d", s8(0));
      return buf;
    case Style::U8U8:
      std::snprintf(buf, sizeof(buf), "%u,%u", u8(0), u8(1));
      return buf;
    case Style::U8x3:
      std::snprintf(buf, sizeof(buf), "%u,%u,%u", u8(0), u8(1), u8(2));
      return buf;
    case Style::U16:
      std::snprintf(buf, sizeof(buf), "%u", u16le());
      return buf;
    case Style::U16Hex:
      std::snprintf(buf, sizeof(buf), "0x%04X", u16le());
      return buf;
    case Style::U16BE:
      std::snprintf(buf, sizeof(buf), "0x%04X", u16be());
      return buf;
    case Style::U8U16:
      std::snprintf(buf, sizeof(buf), "%u,%u", u8(0),
                    static_cast<unsigned>(e.raw[1]) | (static_cast<unsigned>(e.raw[2]) << 8));
      return buf;
    case Style::U8U16BE:
      std::snprintf(buf, sizeof(buf), "0x%02X,0x%04X", u8(0),
                    (static_cast<unsigned>(e.raw[1]) << 8) | static_cast<unsigned>(e.raw[2]));
      return buf;
  }
  return {};
}

std::string targetText(std::uint32_t target) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "0x%X", target);
  return buf;
}

// The token for one event, or for the merged pair when `merged` says the next event is its partner.
std::string eventToken(const Event& e, const Event* next, const Merged* merged) {
  if (e.opcode <= 0x99) return noteText(e.opcode);

  if (merged != nullptr) {
    char buf[64];
    switch (merged->first) {
      case 0xB4:
      case 0xB8:
        std::snprintf(buf, sizeof(buf), "%s%u,%u,%u,%u", merged->word,
                      static_cast<unsigned>(e.raw[0]), static_cast<unsigned>(e.raw[1]),
                      static_cast<unsigned>(e.raw[2]), static_cast<unsigned>(next->raw[0]));
        return buf;
      case 0xBC:
        std::snprintf(buf, sizeof(buf), "%s%u,%u,%u", merged->word,
                      static_cast<unsigned>(e.raw[0]), static_cast<unsigned>(e.raw[1]),
                      static_cast<unsigned>(next->raw[0]));
        return buf;
      case 0xC4:
        std::snprintf(buf, sizeof(buf), "%s,%u", merged->word,
                      static_cast<unsigned>(next->raw[0]));
        return buf;
      case 0xA1:
      case 0xF2:
        // `@0xNN,depth`: the program number rides in hex, the alternate key-on depth in decimal,
        // exactly as BRR890 prints it.
        std::snprintf(buf, sizeof(buf), "%s0x%02X,%u", merged->word,
                      static_cast<unsigned>(e.raw[0]), static_cast<unsigned>(next->raw[0]));
        return buf;
      default:
        break;
    }
  }

  switch (e.opcode) {
    case 0xA6: return ">";
    case 0xA7: return "<";
    case 0xC8: return "[";
    case 0xCA: return "]";
    case 0xC9: {
      // `or 256`, exactly as BRR890 prints it: a raw 0 means 256 passes, and `]0` would read as
      // "never". The parser maps 256 back to 0, so the byte is unchanged.
      const unsigned count = e.raw[0] == 0 ? 256u : static_cast<unsigned>(e.raw[0]);
      char buf[16];
      std::snprintf(buf, sizeof(buf), "]%u", count);
      return buf;
    }
    case 0xEE: return "%jump " + targetText(e.target);
    case 0xEF:
      return "%cpujump " + std::to_string(static_cast<unsigned>(e.raw[0])) + "," +
             targetText(e.target);
    case 0xF0:
      return "%branch " + std::to_string(static_cast<unsigned>(e.raw[0])) + "," +
             targetText(e.target);
    case 0xF1:
      return "%break " + std::to_string(static_cast<unsigned>(e.raw[0])) + "," +
             targetText(e.target);
    default:
      break;
  }

  if (const Form* form = formForOpcode(e.opcode)) {
    // Printed tight, as BRR890 prints them: `v100`, `%A74`, `%SL10`, `%rv0x0020`, `%ts24,4`. The
    // jump family (which reads better with a space) is handled above and never reaches this table.
    return std::string(form->word) + argumentsText(form->style, e);
  }

  // RAW. Every opcode the decoder can produce either has a word above or lands here, so the printer
  // is total: there is no input it cannot write.
  std::string out = "$";
  out += hexByte(e.opcode).substr(2);
  for (std::uint8_t i = 0; i < e.operandBytes; ++i) {
    out += ' ';
    out += std::to_string(static_cast<unsigned>(e.raw[i]));
  }
  return out;
}

// A token that can sit flush against the one before it. Notes, accidentals, brackets, the octave
// arrows and the tie make `c4d4e4` rather than `c4 d4 e4`, which is how MML is read; everything else
// takes a space so `c4%x50` cannot be misread as one word.
bool attachable(std::string_view token) noexcept {
  if (token.empty()) return false;
  const char c = token.front();
  return c == '[' || c == ']' || c == '<' || c == '>' || c == '^' || c == 'r' ||
         (c >= 'a' && c <= 'g');
}

std::string joinTokens(const std::vector<std::string>& tokens,
                       std::vector<std::pair<std::size_t, std::size_t>>* extentOut) {
  constexpr std::size_t kLineWidth = 96;
  std::string out;
  std::string line;
  if (extentOut != nullptr) extentOut->assign(tokens.size(), {0, 0});
  bool havePrev = false;
  bool prevAttachable = false;
  for (std::size_t index = 0; index < tokens.size(); ++index) {
    const std::string& token = tokens[index];
    const bool cur = attachable(token);
    const bool tight = havePrev && prevAttachable && cur;
    if (!line.empty() &&
        line.size() + token.size() + (tight ? std::size_t{0} : std::size_t{1}) > kLineWidth) {
      out += line;
      out += '\n';
      line.clear();
      havePrev = false;
    }
    if (havePrev && !tight) line += ' ';
    // WHERE THIS TOKEN LANDED. `out` holds only COMPLETE lines, so the token's offset is the
    // document so far plus its place in the line being built.
    if (extentOut != nullptr) {
      const std::size_t begin = out.size() + line.size();
      (*extentOut)[index] = {begin, begin + token.size()};
    }
    line += token;
    havePrev = true;
    prevAttachable = cur;
  }
  if (!line.empty()) {
    out += line;
    out += '\n';
  }
  return out;
}

// One track's tokens, each with the tick of the event it starts at, so the text and the timeline come
// out of one walk. `extentOut` receives each token's byte range inside the returned text.
//
// FORWARD DECLARED because it belongs beside its callers below, while `mergedPartner` and
// `mergedForFirst` are defined with the merged-pair table just above them.
std::string trackTokens(const Sequence& seq, std::size_t track,
                        std::vector<std::pair<std::size_t, std::size_t>>* extentOut,
                        std::vector<std::int32_t>* tickOut);

std::string headerComment(const Sequence& seq) {
  char buf[224];
  std::snprintf(buf, sizeof(buf),
                "{ akseq MML view: AKAO VERSION_1_0 id=%u reverb=%u size=0x%X length=0x%X "
                "trackBits=0x%06llX tracks=%zu notes=%zu timestamp=%s }",
                static_cast<unsigned>(seq.id), static_cast<unsigned>(seq.reverbType),
                static_cast<unsigned>(seq.size), seq.length,
                static_cast<unsigned long long>(seq.trackBits), seq.tracks.size(),
                seq.noteCount, codec::akao::timestampText(seq).c_str());
  return buf;
}

// The merged partner of an opcode that starts a pair, or 0 when it starts none.
std::uint8_t mergedPartner(std::uint8_t first) noexcept {
  const Merged* m = mergedForFirst(first);
  return m == nullptr ? 0 : m->second;
}

// One track's tokens, each with the tick of the event it starts at, so the text and the timeline come
// out of one walk. `extentOut` receives each token's byte range inside the returned text. Defined here
// rather than beside the other emitters because it needs `mergedPartner` above it.
std::string trackTokens(const Sequence& seq, std::size_t track,
                        std::vector<std::pair<std::size_t, std::size_t>>* extentOut,
                        std::vector<std::int32_t>* tickOut) {
  const auto& events = seq.tracks[track].events;
  std::vector<std::string> tokens;
  std::vector<std::int32_t> ticks;
  tokens.reserve(events.size());
  ticks.reserve(events.size());
  for (std::size_t i = 0; i < events.size();) {
    const std::size_t firstEvent = i;
    const std::uint8_t partner = mergedPartner(events[i].opcode);
    if (partner != 0 && i + 1 < events.size() && events[i + 1].opcode == partner) {
      tokens.push_back(eventToken(events[i], &events[i + 1], mergedForFirst(events[i].opcode)));
      i += 2;
    } else {
      tokens.push_back(eventToken(events[i], nullptr, nullptr));
      ++i;
    }
    // THE FIRST EVENT THE TOKEN COVERS, not the token's own index: a merged pair is one token over
    // two events, so indexing `events` by the token number would drift by one for every pair.
    ticks.push_back(events[firstEvent].tick);
  }
  if (tickOut != nullptr) *tickOut = std::move(ticks);
  return joinTokens(tokens, extentOut);
}

}  // namespace

std::span<const std::string_view> lengthTokens() noexcept { return kLengthTokens; }

const char* pitchToken(int pitchClass) noexcept {
  if (pitchClass < 0 || pitchClass >= static_cast<int>(kPitchTokens.size())) return "r";
  return kPitchTokens[static_cast<std::size_t>(pitchClass)];
}

std::string eventToMml(const Sequence& seq, std::size_t track, std::size_t event) {
  if (track >= seq.tracks.size()) return {};
  const auto& events = seq.tracks[track].events;
  if (event >= events.size()) return {};
  const Event& e = events[event];
  const std::uint8_t partner = mergedPartner(e.opcode);
  if (partner != 0 && event + 1 < events.size() && events[event + 1].opcode == partner) {
    return eventToken(e, &events[event + 1], mergedForFirst(e.opcode));
  }
  return eventToken(e, nullptr, nullptr);
}

std::string trackToMml(const Sequence& seq, std::size_t track) {
  if (track >= seq.tracks.size()) return {};
  return trackTokens(seq, track, nullptr, nullptr);
}

std::string toMml(const Sequence& seq, std::vector<MmlTokenSpan>* spans) {
  std::string out;
  out += kDialectTag;
  out += '\n';
  out += headerComment(seq);
  out += '\n';
  out += "#reverb ";
  out += std::to_string(static_cast<unsigned>(seq.reverbType));
  out += '\n';
  if (spans != nullptr) spans->clear();
  for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
    out += "#track ";
    out += std::to_string(i + 1);
    out += '\n';
    const std::size_t base = out.size();
    std::vector<std::pair<std::size_t, std::size_t>> extent;
    std::vector<std::int32_t> ticks;
    out += trackTokens(seq, i, spans != nullptr ? &extent : nullptr,
                       spans != nullptr ? &ticks : nullptr);
    out += '\n';
    if (spans == nullptr) continue;
    // A TOKEN IS CURRENT UNTIL THE TICK MOVES ON - not until the next token, because SEVERAL TOKENS
    // CAN SHARE A TICK. A track opens with `o4` and its first note both at tick 0, and a `%x` or a
    // `p` usually sits at the same tick as the note it colours; ending a range at "the next token"
    // would make the first of such a group zero-length and light nothing for it. So the range runs to
    // the next token whose tick is STRICTLY LATER, and every token of a simultaneous group is lit
    // together - which is also what "the MML that is playing" means at that instant.
    const std::int32_t trackEnd = seq.tracks[i].endTick;
    for (std::size_t t = 0; t < extent.size(); ++t) {
      MmlTokenSpan span;
      span.track = static_cast<int>(i);
      span.startTick = ticks[t];
      std::int32_t boundary = trackEnd;
      for (std::size_t u = t + 1; u < ticks.size(); ++u) {
        if (ticks[u] > ticks[t]) {
          boundary = ticks[u];
          break;
        }
      }
      span.endTick = boundary;
      if (span.endTick <= span.startTick) span.endTick = span.startTick + 1;
      span.begin = base + extent[t].first;
      span.end = base + extent[t].second;
      spans->push_back(span);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------
namespace {

struct Scanner {
  std::string_view text;
  std::size_t pos = 0;
  int line = 1;
  std::size_t lineStart = 0;

  [[nodiscard]] bool eof() const noexcept { return pos >= text.size(); }
  [[nodiscard]] char peek(std::size_t ahead = 0) const noexcept {
    return pos + ahead < text.size() ? text[pos + ahead] : '\0';
  }
  // Clamped: `readNumber` rewinds `pos` when a sign or `0x` turns out not to introduce a number, and
  // that rewind can land before the current line's start. A negative column in an error message is
  // worse than no column, and it happened on the first fixture the suite met.
  [[nodiscard]] int column() const noexcept {
    return pos >= lineStart ? static_cast<int>(pos - lineStart) + 1 : 1;
  }
  void advance() {
    if (pos < text.size()) {
      if (text[pos] == '\n') {
        ++line;
        lineStart = pos + 1;
      }
      ++pos;
    }
  }
  void advance(std::size_t n) {
    for (std::size_t k = 0; k < n; ++k) advance();
  }
};

[[nodiscard]] bool isSpace(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

[[nodiscard]] bool isDigit(char c) noexcept { return c >= '0' && c <= '9'; }

[[nodiscard]] int hexValue(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Nested brace comments, `//` and `;` to end of line. `!` (BRR890's compile-stop) is NOT ported; a
// document containing one fails on the `!` as an unknown token rather than silently truncating.
void skipSpaceAndComments(Scanner& sc) {
  for (;;) {
    if (sc.eof()) return;
    const char c = sc.peek();
    if (isSpace(c)) {
      sc.advance();
      continue;
    }
    if (c == '{') {
      int depth = 0;
      do {
        if (sc.peek() == '{') ++depth;
        if (sc.peek() == '}') --depth;
        sc.advance();
      } while (!sc.eof() && depth > 0);
      continue;
    }
    if (c == '/' && sc.peek(1) == '/') {
      while (!sc.eof() && sc.peek() != '\n') sc.advance();
      continue;
    }
    if (c == ';') {
      while (!sc.eof() && sc.peek() != '\n') sc.advance();
      continue;
    }
    return;
  }
}

// True when everything between the start of this line and `pos` is spaces or tabs, i.e. a `#`
// control word is where BRR890 requires it: at a line start.
[[nodiscard]] bool atLineStart(const Scanner& sc) noexcept {
  for (std::size_t i = sc.pos; i > sc.lineStart;) {
    const char c = sc.text[--i];
    if (c != ' ' && c != '\t') return false;
  }
  return true;
}

struct Fault {
  Code code = Code::UnsupportedValue;
  std::string detail;
  std::uint64_t offset = 0;
};

[[nodiscard]] Fault fault(const Scanner& sc, std::string_view what) {
  Fault f;
  f.detail = "line " + std::to_string(sc.line) + " column " + std::to_string(sc.column()) + ": " +
             std::string(what);
  f.offset = sc.pos;
  return f;
}

struct NumberRead {
  bool present = false;
  long long value = 0;
};

// Read a number: optional sign, then `0x`/`0X` hex, else decimal.
//
// `$` IS NOT A NUMBER PREFIX, deliberately. BRR890 accepts `$78` as an operand ("$F0 120 and
// $F0 $78 both emit F0 78"), but `$` also opens a raw opcode token, so a raw or word token followed
// by `$XX` becomes ambiguous: `%s1` followed by `$A2` read the whole of `$A2` as the argument 0xA2
// and then the raw token vanished. That is not hypothetical — it is what the first run of
// tests/mml_roundtrip.cpp caught on 103 Mako Reactor. `0xNN` is the hex spelling here, and the one
// form that needs `$`-style input (a raw token's operands) reads its count from the model instead.
[[nodiscard]] NumberRead readNumber(Scanner& sc, bool hexDefault = false) {
  NumberRead out;
  const std::size_t start = sc.pos;
  bool negative = false;
  if (sc.peek() == '-') {
    negative = true;
    sc.advance();
  } else if (sc.peek() == '+') {
    sc.advance();
  }
  int base = hexDefault ? 16 : 10;
  if (sc.peek() == '0' && (sc.peek(1) == 'x' || sc.peek(1) == 'X')) {
    base = 16;
    sc.advance(2);
  }
  long long value = 0;
  bool any = false;
  for (;;) {
    const int d = hexValue(sc.peek());
    if (d < 0 || d >= base) break;
    value = value * base + d;
    any = true;
    sc.advance();
  }
  if (!any) {
    sc.pos = start;  // a bare sign is not a number; do not consume it
    return out;
  }
  out.present = true;
  out.value = negative ? -value : value;
  return out;
}

// The longest table word that is a prefix at the scanner, or an empty view. Longest-match is what
// keeps `%PLD` from reading as `%PL`, `%cpujump` from reading as `%c`, and `%rv0x20` from reading the
// `0x20` as part of a word name.
[[nodiscard]] std::string_view matchWord(const Scanner& sc) noexcept {
  std::string_view best;
  const auto consider = [&](std::string_view word) {
    if (word.size() <= best.size()) return;
    if (sc.pos + word.size() > sc.text.size()) return;
    if (sc.text.compare(sc.pos, word.size(), word) != 0) return;
    best = word;
  };
  for (const Form& f : kForms) consider(f.word);
  for (std::string_view word : kJumpWords) consider(word);
  return best;
}

struct Encoded {
  std::uint8_t opcodes[2] = {0, 0};
  std::vector<std::uint8_t> bytes[2];
  int count = 1;
};

// The parser's structural contract, in one place, and the ONE rule this module refuses to break.
//
// A token must cover exactly as many bytes as the model event (or pair) it lands on. Nothing else is
// required, and that is deliberate: the byte WIDTH is what keeps the layout fixed, so a token that
// matches it can change anything inside it — a note's pitch and length (both live in the note byte),
// a volume's value, even one control opcode for another of the same width. That is the editing
// surface, and a rule that also demanded an equal opcode would have made notes read-only, which the
// first run of this test suite demonstrated by refusing `c4` -> `c8`.
//
// Width is the whole safety argument. Every byte after the token keeps its offset, so a track's
// pointer, a `0xC9` loop count, a `0xEE`/`0xF0` relative destination and a `0xEC` drum pointer all
// keep meaning what they meant. A width change would move them, and relocating them is the
// compiler's job (BRR890 `_patch_address_commands`, from a compilation base address) — not
// something to guess at here, so it is refused with a message that says exactly that.
[[nodiscard]] std::optional<Fault> claim(const Sequence& shape, std::size_t track, std::size_t event,
                                         std::size_t width, const Scanner& sc) {
  const auto& events = shape.tracks[track].events;
  if (event >= events.size()) {
    return fault(sc, "track " + std::to_string(track + 1) + " has only " +
                         std::to_string(events.size()) + " event(s); the text has more tokens");
  }
  const Event& e = events[event];
  const std::size_t expected = 1u + e.operandBytes;
  if (expected != width) {
    // 512, NOT 288: the literal is ~246 characters and the four %zu fields alone can expand to 60
    // more, so a long mnemonic ("CpuControlledJumpV2") pushed the worst case past the old buffer and
    // the refusal's tail — the sentence that says WHY — was what got cut.
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "track %zu token %zu is %zu byte(s) but the model's event at byte 0x%X (0x%02X "
                  "%s) is %zu; a length-changing MML edit moves every byte after it, and the format "
                  "addresses its loops and jumps with relative offsets, so relocation is required "
                  "and is not implemented yet",
                  track + 1, event, width, e.offset, static_cast<unsigned>(e.opcode), e.mnemonic,
                  expected);
    return fault(sc, buf);
  }
  return std::nullopt;
}

std::string place(const Sequence& shape, std::size_t track, std::size_t event,
                  const std::vector<std::uint8_t>& bytes, std::vector<std::uint8_t>& frame) {
  const std::size_t at = shape.tracks[track].events[event].offset;
  if (at + bytes.size() > frame.size()) {
    char buf[128];
    std::snprintf(buf, sizeof(buf),
                  "track %zu event %zu lies at byte 0x%zX, outside the %zu-byte sequence frame",
                  track + 1, event, at, frame.size());
    return buf;
  }
  std::memcpy(frame.data() + at, bytes.data(), bytes.size());
  return {};
}

[[nodiscard]] std::optional<Fault> byteRange(long long v, const Scanner& sc, const char* what,
                                             std::vector<std::uint8_t>& out) {
  if (v < 0 || v > 255) {
    return fault(sc, std::string(what) + " must be 0-255, got " + std::to_string(v));
  }
  out.push_back(static_cast<std::uint8_t>(v));
  return std::nullopt;
}

// Wrap a style's argument list into operand bytes.
[[nodiscard]] std::optional<Fault> encodeArgs(Style style, const std::vector<long long>& args,
                                              const Scanner& sc, std::vector<std::uint8_t>& out) {
  switch (style) {
    case Style::None:
      return std::nullopt;
    case Style::U8:
    case Style::Hex8:
      return byteRange(args[0], sc, "the operand", out);
    case Style::S8:
      if (args[0] < -128 || args[0] > 127) {
        return fault(sc, "the operand must be -128-127, got " + std::to_string(args[0]));
      }
      out.push_back(static_cast<std::uint8_t>(static_cast<std::int8_t>(args[0])));
      return std::nullopt;
    case Style::U8U8:
      if (auto f = byteRange(args[0], sc, "the first operand", out)) return f;
      return byteRange(args[1], sc, "the second operand", out);
    case Style::U8x3:
      for (std::size_t i = 0; i < 3; ++i) {
        if (auto f = byteRange(args[i], sc, "an operand", out)) return f;
      }
      return std::nullopt;
    default:
      break;
  }

  // The 16-bit styles. `%rv` is BIG-endian, and the handover says so in as many words: "Reverb WORDs
  // use the current profile's big-endian modes: %rv20 emits EA 00 20. This differs from most
  // header/tempo words and must not be silently changed."
  const auto word = [&](long long v, bool bigEndian, const char* what) -> std::optional<Fault> {
    if (v < 0 || v > 65535) {
      return fault(sc, std::string(what) + " must be 0-65535, got " + std::to_string(v));
    }
    const auto u = static_cast<std::uint16_t>(v);
    if (bigEndian) {
      out.push_back(static_cast<std::uint8_t>(u >> 8));
      out.push_back(static_cast<std::uint8_t>(u & 0xFF));
    } else {
      out.push_back(static_cast<std::uint8_t>(u & 0xFF));
      out.push_back(static_cast<std::uint8_t>(u >> 8));
    }
    return std::nullopt;
  };

  switch (style) {
    case Style::U16:
    case Style::U16Hex:
      return word(args[0], false, "the operand");
    case Style::U16BE:
      return word(args[0], true, "the reverb word");
    case Style::U8U16:
      if (auto f = byteRange(args[0], sc, "the first operand", out)) return f;
      return word(args[1], false, "the second operand");
    case Style::U8U16BE:
      if (auto f = byteRange(args[0], sc, "the first operand", out)) return f;
      return word(args[1], true, "the reverb word");
    default:
      break;
  }
  return std::nullopt;
}

}  // namespace

Result<Sequence> fromMml(std::string_view text, const Sequence& shape,
                         std::span<const std::uint8_t> image) {
  const auto fail = [](Code code, std::string detail, std::uint64_t offset = 0) {
    Result<Sequence> r{};
    r.error = Error{code, std::move(detail), offset};
    return r;
  };

  if (shape.length < kHeaderSize) {
    return fail(Code::CorruptHeader, "the frame sequence is shorter than an AKAO header");
  }
  const std::size_t frameEnd = static_cast<std::size_t>(shape.offset) + shape.length;
  if (image.size() < frameEnd) {
    return fail(Code::CorruptHeader,
                "the image is " + std::to_string(image.size()) + " byte(s), too short for the " +
                    std::to_string(shape.length) + "-byte sequence at " +
                    std::to_string(shape.offset));
  }

  // The frame the text is written into: a COPY of the sequence's own bytes, so every byte the model
  // does not determine (the ~21% of each song the decoder's single-path walk never reaches) is
  // carried through untouched and `encodePreservingSource` can still reproduce it byte for byte.
  std::vector<std::uint8_t> frame(image.begin() + static_cast<std::ptrdiff_t>(shape.offset),
                                  image.begin() + static_cast<std::ptrdiff_t>(frameEnd));

  Scanner sc{text, 0, 1, 0};
  bool sawTag = false;
  std::optional<std::size_t> trackIndex;  // 0-based, set by `#track N`
  std::size_t eventIndex = 0;
  int reverb = -1;

  // `#track N` (or `#trackN`), `#reverb N`, `#MML 1`.
  const auto handleControl = [&](std::string_view whole, int controlLine, int controlColumn,
                                 std::size_t wordStart) -> std::optional<Fault> {
    if (whole == "MML 1") {
      if (sawTag) {
        Fault f;
        f.detail = "line " + std::to_string(controlLine) + " column " +
                   std::to_string(controlColumn) + ": the #MML 1 tag may appear only once";
        f.offset = wordStart;
        return f;
      }
      sawTag = true;
      return std::nullopt;
    }
    if (whole == "track" || whole == "reverb" || whole == "MML") {
      Fault f;
      f.detail =
          "line " + std::to_string(controlLine) + ": #" + std::string(whole) + " needs a value";
      f.offset = wordStart;
      return f;
    }
    if (whole.size() > 4 && whole.substr(0, 4) == "MML ") {
      Fault f;
      f.detail = "line " + std::to_string(controlLine) + ": unsupported MML dialect \"#" +
                 std::string(whole) + "\"; this reader implements \"" + std::string(kDialectTag) +
                 "\"";
      f.offset = wordStart;
      return f;
    }
    const auto split = [&](std::string_view key, std::string_view* rest) {
      if (whole.size() <= key.size() || whole.substr(0, key.size()) != key) return false;
      *rest = whole.substr(key.size());
      while (!rest->empty() && isSpace(rest->front())) rest->remove_prefix(1);
      return true;
    };
    std::string_view valueText;
    if (split("reverb", &valueText)) {
      Scanner tmp{valueText, 0, 1, 0};
      const NumberRead n = readNumber(tmp);
      if (!n.present || !tmp.eof() || n.value < 0 || n.value > 65535) {
        Fault f;
        f.detail = "line " + std::to_string(controlLine) + ": #reverb needs one value in 0-65535";
        f.offset = wordStart;
        return f;
      }
      reverb = static_cast<int>(n.value);
      return std::nullopt;
    }
    if (split("track", &valueText)) {
      Scanner tmp{valueText, 0, 1, 0};
      const NumberRead n = readNumber(tmp);
      if (!n.present || !tmp.eof() || n.value < 1 ||
          n.value > static_cast<long long>(shape.tracks.size())) {
        Fault f;
        f.detail = "line " + std::to_string(controlLine) + ": #track needs a track number in 1-" +
                   std::to_string(shape.tracks.size());
        f.offset = wordStart;
        return f;
      }
      const std::size_t next = static_cast<std::size_t>(n.value) - 1;
      if (trackIndex.has_value()) {
        const auto& events = shape.tracks[*trackIndex].events;
        if (eventIndex != events.size()) {
          Fault f;
          f.detail = "line " + std::to_string(controlLine) + ": track " +
                     std::to_string(*trackIndex + 1) + " has " + std::to_string(events.size()) +
                     " event(s) but the text described " + std::to_string(eventIndex) +
                     "; adding or removing events needs the relative destinations relocated and "
                     "that is not implemented yet";
          f.offset = wordStart;
          return f;
        }
        if (next != *trackIndex + 1) {
          Fault f;
          f.detail = "line " + std::to_string(controlLine) + ": expected #track " +
                     std::to_string(*trackIndex + 2) + " next, got #track " +
                     std::to_string(next + 1);
          f.offset = wordStart;
          return f;
        }
      } else if (next != 0) {
        Fault f;
        f.detail =
            "line " + std::to_string(controlLine) + ": the first #track must be #track 1";
        f.offset = wordStart;
        return f;
      }
      trackIndex = next;
      eventIndex = 0;
      return std::nullopt;
    }
    Fault f;
    f.detail = "line " + std::to_string(controlLine) + " column " +
               std::to_string(controlColumn) + ": unknown control word \"#" + std::string(whole) +
               "\"";
    f.offset = wordStart;
    return f;
  };

  for (;;) {
    skipSpaceAndComments(sc);
    if (sc.eof()) break;

    // --- `#` control lines ---------------------------------------------------
    if (sc.peek() == '#' && atLineStart(sc)) {
      const int controlLine = sc.line;
      const int controlColumn = sc.column();
      sc.advance();
      const std::size_t wordStart = sc.pos;
      while (!sc.eof() && sc.peek() != '\n') sc.advance();
      std::string_view whole = sc.text.substr(wordStart, sc.pos - wordStart);
      while (!whole.empty() && isSpace(whole.back())) whole.remove_suffix(1);
      if (auto f = handleControl(whole, controlLine, controlColumn, wordStart)) {
        return fail(f->code, f->detail, f->offset);
      }
      continue;
    }

    if (!sawTag) {
      return fail(Code::UnsupportedValue,
                  "line " + std::to_string(sc.line) + " column " + std::to_string(sc.column()) +
                      ": the document must begin with \"" + std::string(kDialectTag) + "\"");
    }
    if (!trackIndex.has_value()) {
      return fail(Code::UnsupportedValue,
                  "line " + std::to_string(sc.line) + " column " + std::to_string(sc.column()) +
                      ": a token appears before the first #track line");
    }

    const std::size_t ti = *trackIndex;
    const std::size_t ei = eventIndex;
    const auto& events = shape.tracks[ti].events;
    Encoded enc;

    const char head = sc.peek();
    const bool noteHead = (head >= 'a' && head <= 'g') || head == 'r' || head == '^';

    if (noteHead) {
      // A note byte is `pitchClass * 11 + lengthIndex`, and this spelling is a bijection on all 154
      // note bytes, so the token IS the byte. 0x83 therefore prints as `b48` and decodes back as the
      // tie the model says it is — see the header.
      int pitchClass = 0;
      if (head == '^') {
        pitchClass = 12;
        sc.advance();
      } else if (head == 'r') {
        pitchClass = 13;
        sc.advance();
      } else {
        constexpr std::array<int, 7> kLetterPitch{9, 11, 0, 2, 4, 5, 7};  // a b c d e f g
        pitchClass = kLetterPitch[static_cast<std::size_t>(head - 'a')];
        sc.advance();
        if (sc.peek() == '+' || sc.peek() == '#') {
          ++pitchClass;
          sc.advance();
        } else if (sc.peek() == '-') {
          --pitchClass;
          sc.advance();
        }
        if (pitchClass < 0 || pitchClass > 11) {
          const Fault f =
              fault(sc, "a note letter with an accidental leaves the twelve pitch classes");
          return fail(f.code, f.detail, f.offset);
        }
      }
      const std::size_t digitStart = sc.pos;
      while (isDigit(sc.peek())) sc.advance();
      const std::string_view lengthText = sc.text.substr(digitStart, sc.pos - digitStart);
      int lengthIndex = -1;
      for (std::size_t i = 0; i < kLengthTokens.size(); ++i) {
        if (lengthText == kLengthTokens[i]) lengthIndex = static_cast<int>(i);
      }
      if (lengthIndex < 0) {
        return fail(Code::UnsupportedValue,
                    "line " + std::to_string(sc.line) + " column " + std::to_string(sc.column()) +
                        ": a note needs a length suffix (one of 1 2 4 8 16 32 64 6 12 24 48); got "
                        "\"" +
                        std::string(lengthText) +
                        "\". BRR890's `lN` default length is not ported, so every note carries its "
                        "own");
      }
      const auto opcode = static_cast<std::uint8_t>(pitchClass * 11 + lengthIndex);
      if (auto f = claim(shape, ti, ei, 1, sc)) return fail(f->code, f->detail, f->offset);
      enc.opcodes[0] = opcode;
      enc.bytes[0] = {opcode};
    } else if (head == '[' || head == '>' || head == '<') {
      const std::uint8_t opcode = head == '[' ? 0xC8 : (head == '>' ? 0xA6 : 0xA7);
      sc.advance();
      if (auto f = claim(shape, ti, ei, 1, sc)) return fail(f->code, f->detail, f->offset);
      enc.opcodes[0] = opcode;
      enc.bytes[0] = {opcode};
    } else if (head == ']') {
      sc.advance();
      const NumberRead n = readNumber(sc);
      std::uint8_t operand = 0;
      std::uint8_t opcode = 0xCA;
      if (n.present) {
        if (n.value < 0 || n.value > 256) {
          const Fault f = fault(sc, "a loop count must be 0-256");
          return fail(f.code, f.detail, f.offset);
        }
        operand = static_cast<std::uint8_t>(n.value == 256 ? 0 : n.value);
        opcode = 0xC9;
      }
      const std::size_t width = opcode == 0xC9 ? 2u : 1u;
      if (auto f = claim(shape, ti, ei, width, sc))
        return fail(f->code, f->detail, f->offset);
      enc.opcodes[0] = opcode;
      enc.bytes[0] = {opcode};
      if (opcode == 0xC9) enc.bytes[0].push_back(operand);
    } else if (head == '$') {
      // Raw: `$XX` then its operand bytes, decimal or 0x/$-prefixed hex.
      sc.advance();
      int opcode = 0;
      int digits = 0;
      while (digits < 2) {
        const int d = hexValue(sc.peek());
        if (d < 0) break;
        opcode = opcode * 16 + d;
        ++digits;
        sc.advance();
      }
      if (digits != 2) {
        const Fault f = fault(sc, "a raw token is `$` followed by exactly two hex digits");
        return fail(f.code, f.detail, f.offset);
      }
      const auto op = static_cast<std::uint8_t>(opcode);
      // The operand COUNT comes from the model, not from greedily eating numbers.
      //
      // Greedy reading is wrong here, and the fixture sweep is what proved it: `$F5` (NoiseOff, no
      // operands) followed by another raw token such as `$EC 12 0` has no delimiter, so the reader
      // consumed `$EC`, `12` and `0` as three operands and reported "opcode 0xF5 9 bytes" — the raw
      // form silently ate the rest of the line. Taking the count from the event this token lands on
      // makes the boundary exact and lets `$F0 $78` (BRR890's own hex-operand spelling) still work
      // for the tokens that need it, which is why the numbers here may carry a `$` prefix when the
      // word arguments may not.
      const std::size_t need =
          ei < events.size() ? static_cast<std::size_t>(events[ei].operandBytes) : 0;
      std::vector<std::uint8_t> bytes{op};
      for (std::size_t k = 0; k < need; ++k) {
        const std::size_t save = sc.pos;
        skipSpaceAndComments(sc);
        // `$78` is BRR890's hex-operand spelling and stays hex; a bare value is decimal, exactly as
        // its handover describes ("A $ prefix introduces a two-digit hex byte; following unprefixed
        // values are decimal").
        bool hexHere = false;
        if (sc.peek() == '$') {
          hexHere = true;
          sc.advance();
        }
        const NumberRead n = readNumber(sc, hexHere);
        if (!n.present) {
          sc.pos = save;
          char buf[128];
          std::snprintf(buf, sizeof(buf),
                        "raw token $%02X needs %zu operand byte(s), got %zu", op, need, k);
          const Fault f = fault(sc, buf);
          return fail(f.code, f.detail, f.offset);
        }
        if (auto f = byteRange(n.value, sc, "a raw operand byte", bytes)) {
          return fail(f->code, f->detail, f->offset);
        }
      }
      if (auto f = claim(shape, ti, ei, bytes.size(), sc))
        return fail(f->code, f->detail, f->offset);
      enc.opcodes[0] = op;
      enc.bytes[0] = std::move(bytes);
    } else if (head == '@') {
      sc.advance();
      if (sc.peek() == '-') {
        sc.advance();
        if (auto f = claim(shape, ti, ei, 1, sc)) return fail(f->code, f->detail, f->offset);
        enc.opcodes[0] = 0xF9;
        enc.bytes[0] = {0xF9};
      } else {
        const bool doubleAt = sc.peek() == '@';
        if (doubleAt) sc.advance();
        const NumberRead n = readNumber(sc);
        if (!n.present || n.value < 0 || n.value > 255) {
          const Fault f = fault(sc, "`@` needs one value in 0-255 (or `@-`)");
          return fail(f.code, f.detail, f.offset);
        }
        const std::uint8_t op = doubleAt ? 0xF2 : 0xA1;
        // An optional `,depth` is BRR890's alternate key-on, which is TWO events: the program change
        // and a following 0xF8. It is merged into one token exactly as its decompiler merges it.
        const std::size_t save = sc.pos;
        bool merged = false;
        skipSpaceAndComments(sc);
        if (sc.peek() == ',') {
          sc.advance();
          skipSpaceAndComments(sc);
          const NumberRead depth = readNumber(sc);
          if (depth.present) {
            std::vector<std::uint8_t> first{op, static_cast<std::uint8_t>(n.value)};
            std::vector<std::uint8_t> second{0xF8};
            if (auto f = byteRange(depth.value, sc, "the alternate key-on depth", second)) {
              return fail(f->code, f->detail, f->offset);
            }
            if (auto f = claim(shape, ti, ei, first.size(), sc))
              return fail(f->code, f->detail, f->offset);
            if (auto f = claim(shape, ti, ei + 1, second.size(), sc))
              return fail(f->code, f->detail, f->offset);
            enc.opcodes[0] = op;
            enc.opcodes[1] = 0xF8;
            enc.bytes[0] = std::move(first);
            enc.bytes[1] = std::move(second);
            enc.count = 2;
            merged = true;
          }
        }
        if (!merged) {
          sc.pos = save;
          if (auto f = claim(shape, ti, ei, 2, sc)) return fail(f->code, f->detail, f->offset);
          enc.opcodes[0] = op;
          enc.bytes[0] = {op, static_cast<std::uint8_t>(n.value)};
        }
      }
    } else if (head == '%' || (head >= 'a' && head <= 'z') || (head >= 'A' && head <= 'Z')) {
      const std::string_view word = matchWord(sc);
      if (word.empty()) {
        const Fault f = fault(sc, "this is not a word in the MML dialect");
        return fail(f.code, f.detail, f.offset);
      }
      sc.advance(word.size());
      // BRR890 reads reverb word values as hex without a prefix ("%rv20 emits EA 00 20"), so the
      // argument reader has to know the word before it reads the numbers.
      const bool reverbWord = word == "%rv";
      std::vector<long long> args;
      for (;;) {
        const std::size_t save = sc.pos;
        if (args.empty()) {
          skipSpaceAndComments(sc);
        } else {
          skipSpaceAndComments(sc);
          if (sc.peek() != ',') {
            sc.pos = save;
            break;
          }
          sc.advance();
          skipSpaceAndComments(sc);
        }
        const NumberRead n = readNumber(sc, reverbWord);
        if (!n.present) {
          sc.pos = save;
          break;
        }
        args.push_back(n.value);
        if (args.size() > 4) break;  // no form takes more; the extra is a syntax error below
      }
      const int count = static_cast<int>(args.size());
      const bool jumpWord = word == "%jump" || word == "%cpujump" || word == "%branch" ||
                            word == "%break";
      const Merged* merged = jumpWord ? nullptr : mergedForWord(word, count);
      const Form* form = (jumpWord || merged != nullptr) ? nullptr : formForWord(word, count);
      if (merged == nullptr && form == nullptr && !jumpWord) {
        if (word == "%d1" || word == "%d0") {
          return fail(Code::UnsupportedValue,
                      "line " + std::to_string(sc.line) + " column " +
                          std::to_string(sc.column()) +
                          ": BRR890's `%d1`/`%d0` percussion words are not ported — our decoder "
                          "reads 0xEC as a two-operand relative drum pointer that the model does not "
                          "resolve, so the byte is written raw as `$EC lo hi` instead");
        }
        return fail(Code::UnsupportedValue,
                    "line " + std::to_string(sc.line) + " column " + std::to_string(sc.column()) +
                        ": `" + std::string(word) + "` with " + std::to_string(count) +
                        " argument(s) is not a word in this MML dialect");
      }

      if (merged != nullptr) {
        // The two-event forms. Both events' widths must add up to the two pieces, checked by `claim`
        // below, so the layout is unchanged whatever the values become.
        std::vector<std::uint8_t> first{merged->first};
        std::vector<std::uint8_t> second{merged->second};
        switch (merged->first) {
          case 0xB4:
          case 0xB8:
            for (int k = 0; k < 3; ++k) {
              if (auto f = byteRange(args[static_cast<std::size_t>(k)], sc, "an operand", first)) {
                return fail(f->code, f->detail, f->offset);
              }
            }
            if (auto f = byteRange(args[3], sc, "the depth operand", second)) {
              return fail(f->code, f->detail, f->offset);
            }
            break;
          case 0xBC:
            for (int k = 0; k < 2; ++k) {
              if (auto f = byteRange(args[static_cast<std::size_t>(k)], sc, "an operand", first)) {
                return fail(f->code, f->detail, f->offset);
              }
            }
            if (auto f = byteRange(args[2], sc, "the depth operand", second)) {
              return fail(f->code, f->detail, f->offset);
            }
            break;
          default:  // 0xC4 + 0xAC
            if (auto f = byteRange(args[0], sc, "the clock operand", second)) {
              return fail(f->code, f->detail, f->offset);
            }
            break;
        }
        if (auto f = claim(shape, ti, ei, first.size(), sc))
          return fail(f->code, f->detail, f->offset);
        if (auto f = claim(shape, ti, ei + 1, second.size(), sc))
          return fail(f->code, f->detail, f->offset);
        enc.opcodes[0] = merged->first;
        enc.opcodes[1] = merged->second;
        enc.bytes[0] = std::move(first);
        enc.bytes[1] = std::move(second);
        enc.count = 2;
      } else if (jumpWord) {
        // The resolved-destination family: the relative field is computed from the instruction's own
        // offset, which is what lets the destination be readable without giving up the byte.
        const bool withCount = word != "%jump";
        const int want = withCount ? 2 : 1;
        if (count != want) {
          return fail(Code::UnsupportedValue,
                      "line " + std::to_string(sc.line) + ": `" + std::string(word) + "` takes " +
                          (withCount ? "two" : "one") + " argument(s), got " +
                          std::to_string(count));
        }
        const long long target = args[withCount ? 1 : 0];
        if (target < 0 || target > static_cast<long long>(shape.length)) {
          return fail(Code::UnsupportedValue,
                      "line " + std::to_string(sc.line) +
                          ": a branch destination must be inside the sequence (0-" +
                          std::to_string(shape.length) + ")");
        }
        const std::uint8_t opcode = word == "%jump"      ? 0xEE
                                    : word == "%cpujump" ? 0xEF
                                    : word == "%branch"  ? 0xF0
                                                         : 0xF1;
        const std::size_t width = withCount ? 4u : 3u;
        if (auto f = claim(shape, ti, ei, width, sc))
          return fail(f->code, f->detail, f->offset);
        const std::size_t at = events[ei].offset;
        const long long relative =
            target - static_cast<long long>(at) - static_cast<long long>(width);
        if (relative < -32768 || relative > 32767) {
          return fail(Code::UnsupportedValue,
                      "line " + std::to_string(sc.line) + ": destination 0x" +
                          std::to_string(target) + " is out of 16-bit relative range from byte 0x" +
                          std::to_string(at));
        }
        const auto rel = static_cast<std::uint16_t>(static_cast<std::int16_t>(relative));
        std::vector<std::uint8_t> bytes{opcode};
        if (withCount) {
          if (auto f = byteRange(args[0], sc, "the branch count", bytes)) {
            return fail(f->code, f->detail, f->offset);
          }
        }
        bytes.push_back(static_cast<std::uint8_t>(rel & 0xFF));
        bytes.push_back(static_cast<std::uint8_t>(rel >> 8));
        enc.opcodes[0] = opcode;
        enc.bytes[0] = std::move(bytes);
      } else {
        std::vector<std::uint8_t> bytes{form->opcode};
        if (auto f = encodeArgs(form->style, args, sc, bytes))
          return fail(f->code, f->detail, f->offset);
        if (auto f = claim(shape, ti, ei, bytes.size(), sc))
          return fail(f->code, f->detail, f->offset);
        enc.opcodes[0] = form->opcode;
        enc.bytes[0] = std::move(bytes);
      }
    } else {
      const Fault f = fault(sc, std::string("unexpected character `") + head + "`");
      return fail(f.code, f.detail, f.offset);
    }

    // --- place the bytes exactly where the model says the events are ----------
    {
      std::string problem = place(shape, ti, ei, enc.bytes[0], frame);
      if (problem.empty() && enc.count == 2) place(shape, ti, ei + 1, enc.bytes[1], frame);
      if (!problem.empty()) {
        return fail(Code::UnsupportedValue, "line " + std::to_string(sc.line) + ": " + problem);
      }
    }
    eventIndex = ei + static_cast<std::size_t>(enc.count);
    if (eventIndex > events.size()) {
      return fail(Code::UnsupportedValue,
                  "line " + std::to_string(sc.line) + ": track " + std::to_string(ti + 1) +
                      " has " + std::to_string(events.size()) + " event(s) and the text more");
    }
  }

  if (!sawTag) {
    return fail(Code::UnsupportedValue,
                "the document is empty; it must begin with \"" + std::string(kDialectTag) + "\"");
  }
  if (!trackIndex.has_value()) {
    return fail(Code::UnsupportedValue, "the document describes no tracks");
  }
  if (eventIndex != shape.tracks[*trackIndex].events.size()) {
    return fail(Code::UnsupportedValue,
                "track " + std::to_string(*trackIndex + 1) + " has " +
                    std::to_string(shape.tracks[*trackIndex].events.size()) +
                    " event(s) but the text described " + std::to_string(eventIndex) +
                    "; adding or removing events needs the relative destinations relocated and that "
                    "is not implemented yet");
  }
  if (*trackIndex + 1 != shape.tracks.size()) {
    return fail(Code::UnsupportedValue,
                "the text describes " + std::to_string(*trackIndex + 1) + " of " +
                    std::to_string(shape.tracks.size()) +
                    " track(s); every track must appear, because a track's start byte is what the "
                    "next track's pointer is measured from");
  }

  if (reverb >= 0) {
    frame[0x08] = static_cast<std::uint8_t>(reverb & 0xFF);
    frame[0x09] = static_cast<std::uint8_t>((reverb >> 8) & 0xFF);
  }

  auto decoded = codec::akao::decodeAt(frame, shape.vma, 0);
  if (!decoded.ok()) {
    Error e = decoded.error;
    // The decoder reported a frame-relative offset; the caller thinks in the image it passed.
    e.offset += shape.offset;
    Result<Sequence> r{};
    r.error = std::move(e);
    return r;
  }
  // `decodeAt` ran on the slice, so it reports offset 0. The slice is a byte-identical copy of the
  // caller's image one screen down, so keeping `offset`/`vma` means the result can go straight to
  // `encodePreservingSource` or to the exporter without a translation step.
  decoded.value.offset = shape.offset;
  return decoded;
}

}  // namespace akseq::mml
