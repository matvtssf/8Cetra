// Akao Sequencer - Chrono Trigger SNAPSHOT GAME STATE (docs/175 WP-J). See the header for the
// measurements this module answers to; this file is only the reading and the effect decode.
//
// THE EFFECT DECODE IS A SYNTHESISED MACHINE STATE, the same shape docs/130 section 5 established
// for the cartridge route, but built from THIS snapshot instead of the ROM: the snapshot's own
// driver image (ARAM $0200..$1E00), its own resident effect bank ($2F00..$4700), each of the
// effect's streams flattened into a pool at $4A00, and a V4 header at $2000 whose pointers name
// the flattened streams. `decodeFf6AramSongToFf7` then probes the image as its V4-CT variant and
// converts with CT's own command meanings and tempo law - the same shared reader a music song
// takes, which is why this route cannot drift from it.
#include "akseq/codec/snes/ct_snapshot_capture.h"

#include "akseq/codec/snes/akao_snes_v4_convert.h"     // Ff6ConvertOptions (initialProgram, ctEffectPlayer)
#include "akseq/codec/snes/ct_sfx_names_generated.h"  // the pack's name, for the diagnostic only
#include "akseq/codec/snes/ff6_spc_encode.h"          // probeFf6SpcAram / decodeFf6AramSongToFf7

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace akseq::codec::snes {
namespace {

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> result;
  result.error.code = code;
  result.error.detail = std::move(detail);
  return result;
}

[[nodiscard]] std::uint16_t u16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

void putU16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

[[nodiscard]] std::string hex16(std::uint32_t value) {
  char buffer[8];
  std::snprintf(buffer, sizeof buffer, "%04X", value & 0xFFFFu);
  return std::string(buffer);
}

// THE S-DSP REGISTER FILE, at its .spc home. The container's 0x80-byte block IS the register file
// (the same map ninspc_spc.cpp documents): per-voice block 0x10*v, globals in the high nibbles.
constexpr std::uint8_t kVoiceBlock = 0x10;
constexpr std::uint8_t kRegKon = 0x4C;
constexpr std::uint8_t kRegKoff = 0x5C;
constexpr std::uint8_t kRegEndx = 0x7C;
constexpr std::uint8_t kRegNon = 0x2D;
constexpr std::uint8_t kRegMvolLeft = 0x0C;
constexpr std::uint8_t kRegMvolRight = 0x1C;

// THE DRIVER'S ZERO PAGE (CT's V4). dp $00/$01 is the ROM -> ARAM delta the driver adds to a
// header pointer (`ADDW YA,$00` in the $FA handler at ARAM $1CFB); dp $02..$11 are the eight
// per-track stream cursors (`MOV A,[$02+X]` in the fetch routine at ARAM $0753); dp $1E/$20 are
// the EFFECT PLAYER's two voice cursors (docs/130 section 3; confirmed on this tree's captures:
// 999 Ozzie Scream's $412F lands inside effect $BD's first stream $4111/$4134), and dp $8E is the
// effect id a live effect capture holds.
constexpr std::uint16_t kDpDelta = 0x0000;
constexpr std::uint16_t kDpTrackCursors = 0x0002;
constexpr std::uint16_t kDpSfxCursor0 = 0x1E;
constexpr std::uint16_t kDpSfxCursor1 = 0x20;
// Active SFX voice bitmask (`tset1/tclr1 !$005b` at ARAM $0634/$063F/$0648/$0DBF); bits 6..7 = voices 7-8.
constexpr std::uint16_t kDpSfxActiveMask = 0x5B;
constexpr std::uint16_t kDpEffectId = 0x8E;

// THE RESIDENT CT EFFECT BANK (docs/130 section 1): 256 x two LE u16 at $2F00, streams
// $3300..$46FF. Byte-identical in every capture and in the cartridge, which is why a snapshot can
// decode its own effects.
constexpr std::uint16_t kEffectBankAram = 0x2F00;
constexpr std::size_t kEffectBankBytes = 0x1800;
constexpr std::uint16_t kEffectStreamsAram = 0x3300;
constexpr std::uint16_t kEffectStreamsEnd = 0x4700;
constexpr int kEffectCount = 256;
constexpr int kEffectMinRows = 150;
constexpr std::uint8_t kFirstCommand = 0xC4;
// The synthetic song: CT's driver loads its header at $2000 and its track region at $2024, so the
// header sits 0x24 bytes before the region exactly as the V4 format requires.
constexpr std::uint16_t kSfxHeaderAram = 0x2000;
constexpr std::uint16_t kSfxPoolAram = 0x4A00;
constexpr std::uint16_t kSfxRegionEndAram = 0x5C24;
constexpr std::size_t kSfxFlatMaxBytes = 0x800;
constexpr int kSfxInitialProgram = 2;  // the driver's SFX start leaves a voice on sample slot 2

[[nodiscard]] bool endsStream(std::uint8_t op) {
  return op == 0xEB || op == 0xEC || op == 0xED || op == 0xEE || op == 0xEF || op == 0xFE ||
         op == 0xFF;
}

[[nodiscard]] bool inStreams(std::uint16_t address) {
  return address >= kEffectStreamsAram && address < kEffectStreamsEnd;
}

[[nodiscard]] bool streamRowPlayable(std::span<const std::uint8_t> block, int effectId,
                                     std::uint16_t* first, std::uint16_t* second) {
  const std::uint16_t a = u16(block, static_cast<std::size_t>(4 * effectId));
  const std::uint16_t b = u16(block, static_cast<std::size_t>(4 * effectId + 2));
  if (first != nullptr) *first = a;
  if (second != nullptr) *second = b;
  return (a != 0 && inStreams(a)) || (b != 0 && inStreams(b));
}

// Flatten one effect stream through the effect table's $E9/$EA jumps. Byte-for-byte the rule
// docs/130 section 2 measured (5 distinct destinations, no cycles, every row ends at depth <= 8);
// the bounds turn a future cycle into a refusal instead of a hang.
[[nodiscard]] bool flattenStream(std::span<const std::uint8_t> block, std::uint16_t startAram,
                                 std::span<const std::uint8_t> widths,
                                 std::vector<std::uint8_t>* out, int depth) {
  if (depth > 8 || out->size() > kSfxFlatMaxBytes) return false;
  if (startAram < kEffectBankAram) return false;
  std::size_t off = static_cast<std::size_t>(startAram) - kEffectBankAram;
  for (int guard = 0; guard < 4096; ++guard) {
    if (off >= block.size()) return false;
    const std::uint8_t op = block[off];
    if (op < kFirstCommand) {
      out->push_back(op);
      ++off;
      continue;
    }
    if (endsStream(op)) {
      out->push_back(0xEB);  // one-byte CT End: the flattened stream stops here
      return true;
    }
    if (op == 0xE9 || op == 0xEA) {
      if (off + 1 >= block.size()) return false;
      const std::size_t operand = block[off + 1];
      const std::size_t at = 4 * operand + (op == 0xE9 ? 0u : 2u);
      if (at + 2 > block.size()) return false;
      const std::uint16_t destination = u16(block, at);
      if (destination == 0) {  // the driver treats a null destination as End
        out->push_back(0xEB);
        return true;
      }
      if (!inStreams(destination)) return false;
      return flattenStream(block, destination, widths, out, depth + 1);
    }
    const std::size_t index = static_cast<std::size_t>(op) - kFirstCommand;
    if (index >= widths.size()) return false;
    const std::size_t length = 1u + widths[index];
    if (off + length > block.size()) return false;
    out->insert(out->end(), block.begin() + static_cast<std::ptrdiff_t>(off),
                block.begin() + static_cast<std::ptrdiff_t>(off + length));
    off += length;
  }
  return false;
}

// WHICH EFFECT ROW THE DRIVER IS ACTUALLY PLAYING, from the effect player's two cursors. This is
// the correction the WP-K section of this sweep measured independently on `999 Ozzie Laugh.spc`
// (`tests/ct_snes.cpp` section V): the driver's dp $8E is the STALE last-effect cell there ($A4
// "Enemy scream 4") while the playing effect is $6B "Evil laugh", which the live cursors $3817/$3835
// name. So the cursors decide: a row matches when a cursor lies inside one of its (flattened)
// streams. MEASURED: 999 Ozzie Scream's cursors $411C/$412F are inside row $BD ("Ozzie falling")
// streams $4111/$4124; 999 Ozzie Laugh's $3817/$3835 inside row $6B ("Evil laugh"). Returns -1 when
// no row owns a cursor.
[[nodiscard]] int activeEffectRow(std::span<const std::uint8_t> block,
                                  const std::uint16_t cursors[2],
                                  std::span<const std::uint8_t> widths) {
  for (int id = 0; id < kEffectCount; ++id) {
    std::uint16_t first = 0;
    std::uint16_t second = 0;
    if (!streamRowPlayable(block, id, &first, &second)) continue;
    const std::uint16_t streams[2] = {first, second};
    for (const std::uint16_t start : streams) {
      if (start == 0 || !inStreams(start)) continue;
      std::vector<std::uint8_t> flat;
      if (!flattenStream(block, start, widths, &flat, 0)) continue;
      for (int ci = 0; ci < 2; ++ci) {
        const std::uint16_t cursor = cursors[ci];
        if (cursor >= start && static_cast<std::size_t>(cursor - start) < flat.size()) {
          return id;
        }
      }
    }
  }
  return -1;
}

// THE V4-CT DRIVER IS PRESENT. `probe.isFf6` is false when the driver was located but its
// sequence-init immediate does not lead to a VALID V4 song header -- and that is exactly the state
// of a pure sound-effect dump (999 Ozzie Laugh carries an EMPTY song region: D = E), which still
// has a readable game state and a resident effect bank. So the driver is accepted from the probe's
// located base + identified variant; the absence of a decodable MUSIC song is recorded in the
// capture instead of refusing the state.
[[nodiscard]] bool ctDriverLocated(const Ff6AramProbe& probe) {
  return probe.variant == Ff6Variant::ChronoTrigger &&
         probe.driverAramBase >= kFf6DriverAramBase;
}

}  // namespace

// --- the resident effect bank ---------------------------------------------------------------------

bool ctSnapshotEffectBankOk(std::span<const std::uint8_t> aram) noexcept {
  if (aram.size() < 0x10000) return false;
  const std::span<const std::uint8_t> block = aram.subspan(kEffectBankAram, kEffectBankBytes);
  int rows = 0;
  for (int id = 0; id < kEffectCount; ++id) {
    const std::uint16_t first = u16(block, static_cast<std::size_t>(4 * id));
    const std::uint16_t second = u16(block, static_cast<std::size_t>(4 * id + 2));
    if (first != 0) {
      ++rows;
      if (!inStreams(first)) return false;
    }
    if (second != 0 && !inStreams(second)) return false;
  }
  return rows >= kEffectMinRows;
}

bool ctSnapshotEffectRow(std::span<const std::uint8_t> aram, int effectId,
                         std::uint16_t* firstStream, std::uint16_t* secondStream) noexcept {
  if (aram.size() < 0x10000) return false;
  if (effectId < 0 || effectId >= kEffectCount) return false;
  if (!ctSnapshotEffectBankOk(aram)) return false;
  const std::span<const std::uint8_t> block = aram.subspan(kEffectBankAram, kEffectBankBytes);
  return streamRowPlayable(block, effectId, firstStream, secondStream);
}

// --- the captured state ---------------------------------------------------------------------------

base::Result<CtSnapshotCapture> readCtSnapshotCapture(const SpcSnapshot& snapshot) {
  const std::span<const std::uint8_t> aram = snapshot.aram();
  const Ff6AramProbe probe = probeFf6SpcAram(aram);
  if (!ctDriverLocated(probe)) {
    return failed<CtSnapshotCapture>(
        base::Code::BadSignature,
        "not a Chrono Trigger AKAO SNES V4 snapshot: " + probe.reason);
  }

  CtSnapshotCapture capture;
  capture.valid = true;
  capture.delta = u16(aram, kDpDelta);
  for (std::size_t track = 0; track < capture.trackCursors.size(); ++track) {
    capture.trackCursors[track] = u16(aram, kDpTrackCursors + 2 * track);
  }
  capture.songHeaderAram = probe.headerAram;
  capture.songRegionAram = probe.trackRegionAram;
  capture.songEndAram = probe.endAddr;
  capture.songSpan = probe.span;

  // THE VOICES. Every field is a register byte; `silent()` is the driver's own suppression and
  // `keyed`/`ended` are KON/ENDX's bits.
  const std::span<const std::uint8_t> dsp = snapshot.dsp();
  capture.keyOnMask = dsp[kRegKon];
  capture.keyOffMask = dsp[kRegKoff];
  capture.endMask = dsp[kRegEndx];
  capture.noiseMask = dsp[kRegNon];
  capture.masterVolumeLeft = dsp[kRegMvolLeft];
  capture.masterVolumeRight = dsp[kRegMvolRight];
  for (std::size_t voice = 0; voice < capture.voices.size(); ++voice) {
    CtCapturedVoice& state = capture.voices[voice];
    const std::size_t base = kVoiceBlock * voice;
    state.volumeLeft = dsp[base + 0x00];
    state.volumeRight = dsp[base + 0x01];
    state.pitch = u16(dsp, base + 0x02);
    state.sourceNumber = dsp[base + 0x04];
    state.adsr1 = dsp[base + 0x05];
    state.adsr2 = dsp[base + 0x06];
    state.gain = dsp[base + 0x07];
    state.keyed = (capture.keyOnMask & (1u << voice)) != 0;
    state.ended = (capture.endMask & (1u << voice)) != 0;
    if (state.silent()) ++capture.silentVoiceCount;
    if (state.keyed) ++capture.keyedVoiceCount;
  }

  // THE EFFECT PLAYER'S STATE. The resident bank is accepted only by content (every non-zero word
  // inside the stream area), and the snapshot is an EFFECT CAPTURE only when the measured evidence
  // lines up:
  //   * the resident effect bank validates;                       (docs/130 section 1)
  //   * a live effect-player cursor names a row: the cursors are what identify the PLAYING effect,
  //     not dp $8E (WP-K measured dp $8E stale on 999 Ozzie Laugh: $A4 "Enemy scream 4" while the
  //     cursors $3817/$3835 name $6B "Evil laugh");
  //   * NO MUSIC VOICE IS KEYED: the effect player owns voices 7 and 8, so its captures run with
  //     `keyOnMask & 0x3F == 0`; and
  //   * at least one voice is silenced, which is how the takeover leaves a music voice.
  // The cursor-must-name-a-row half alone is NOT enough, and the measurement is why: a music
  // capture's two cursor cells can land inside some row's stream by coincidence (204 base
  // $3F64/$3F77 -> rows $AE/$AF; 102 -> $4E/$4F; Voice of Lavos $46EF -> $F4/$FE; Tyran Castle ->
  // $01/$B5), so the keyed-voice half is what rules those out. MEASURED: 999 Ozzie Scream (KON $C0,
  // 7 silent, cursors inside row $BD "Ozzie falling"), 999 Ozzie Laugh (KON $C0, 1 silent, cursors
  // inside row $6B "Evil laugh"), and the music fixtures fail on `keyOnMask & 0x3F` or on the row
  // hit (999 Leene's Bell has no row hit at all).
  capture.effectBankPresent = ctSnapshotEffectBankOk(aram);
  capture.sfxCursor[0] = u16(aram, kDpSfxCursor0);
  capture.sfxCursor[1] = u16(aram, kDpSfxCursor1);
  const std::span<const std::uint8_t> effectBlock = aram.subspan(kEffectBankAram, kEffectBankBytes);
  const std::span<const std::uint8_t> widths =
      ff6DocumentedCommandLengthsForVariant(Ff6Variant::ChronoTrigger);
  const int activeId =
      capture.effectBankPresent ? activeEffectRow(effectBlock, capture.sfxCursor, widths) : -1;
  const bool sfxVoicesActive = (aram[kDpSfxActiveMask] & 0xC0u) != 0;
  const bool musicVoicesIdle = (capture.keyOnMask & 0x3F) == 0;
  capture.effectCapture = activeId >= 0 && sfxVoicesActive && musicVoicesIdle &&
                          capture.silentVoiceCount >= 1;
  capture.effectId = capture.effectCapture ? activeId : -1;

  capture.detail =
      "CT snapshot state: song header $" + hex16(capture.songHeaderAram) + " region $" +
      hex16(capture.songRegionAram) + " span " + std::to_string(capture.songSpan) + " bytes; " +
      "delta $" + hex16(capture.delta) + "; track cursors " +
      std::to_string(capture.trackCursors[0]) + ".. are dp $02..$11; DSP KON $" +
      hex16(capture.keyOnMask) + " KOF $" + hex16(capture.keyOffMask) + " ENDX $" +
      hex16(capture.endMask) + " NON $" + hex16(capture.noiseMask) + ", " +
      std::to_string(capture.keyedVoiceCount) + " keyed / " +
      std::to_string(capture.silentVoiceCount) + " silenced voice(s); resident effect bank " +
      (capture.effectBankPresent ? "present" : "absent") + ", dp $8E=$" +
      hex16(static_cast<std::uint32_t>(aram[kDpEffectId])) +
      (capture.effectId >= 0 ? " (stale cell; the playing row is $" + hex16(
                                   static_cast<std::uint32_t>(capture.effectId)) + ")"
                             : " (no row owns a live cursor)") +
      ", cursors $" + hex16(capture.sfxCursor[0]) + "/$" + hex16(capture.sfxCursor[1]) +
      (capture.effectCapture
           ? " -> EFFECT CAPTURE (the driver is playing an SFX and the music voices are silenced)"
           : " -> music capture (the voices are not suppressed)");
  return {std::move(capture), {}};
}

// --- the snapshot's own sound effect --------------------------------------------------------------

base::Result<akao::Sequence> decodeCtSnapshotSoundEffect(const SpcSnapshot& snapshot, int effectId) {
  const std::span<const std::uint8_t> aram = snapshot.aram();
  const Ff6AramProbe probe = probeFf6SpcAram(aram);
  if (!ctDriverLocated(probe)) {
    return failed<akao::Sequence>(base::Code::BadSignature,
                                  "the snapshot's own sound-effect bank is a Chrono Trigger fact; "
                                  "this image does not hold the V4-CT driver: " +
                                      probe.reason);
  }
  if (!ctSnapshotEffectBankOk(aram)) {
    return failed<akao::Sequence>(
        base::Code::NoSequence,
        "this snapshot's ARAM holds no resident Chrono Trigger effect bank: the table at $2F00 "
        "does not validate (docs/130 section 1 accepts it only when at least 150 rows are non-zero "
        "and every non-zero word lands inside the stream area $3300..$46FF)");
  }
  if (effectId < 0) {
    const CtSnapshotCapture capture = readCtSnapshotCapture(snapshot).value;
    if (!capture.effectCapture) {
      return failed<akao::Sequence>(
          base::Code::UnsupportedValue,
          "the snapshot was not captured while the driver played a sound effect, so there is no "
          "effect id to decode (state: " + capture.detail + ")");
    }
    effectId = capture.effectId;
  }
  if (effectId < 0 || effectId >= kEffectCount) {
    return failed<akao::Sequence>(base::Code::UnsupportedValue,
                                  "sound effect id " + std::to_string(effectId) + " is outside 0..255");
  }
  const std::span<const std::uint8_t> block = aram.subspan(kEffectBankAram, kEffectBankBytes);
  std::uint16_t firstStream = 0;
  std::uint16_t secondStream = 0;
  if (!streamRowPlayable(block, effectId, &firstStream, &secondStream)) {
    return failed<akao::Sequence>(
        base::Code::NoSequence,
        "Chrono Trigger: effect row $" + hex16(static_cast<std::uint32_t>(effectId)) +
            " has no stream in this snapshot's resident effect bank");
  }
  const std::span<const std::uint8_t> widths =
      ff6DocumentedCommandLengthsForVariant(Ff6Variant::ChronoTrigger);

  // 1. THE MACHINE STATE: the snapshot's own driver image and effect bank.
  std::vector<std::uint8_t> image(0x10000, 0);
  const std::span<std::uint8_t> synthetic(image);
  std::memcpy(synthetic.data() + kFf6DriverAramBase, aram.data() + probe.driverAramBase,
              kCtDriverImageBytes);
  std::memcpy(synthetic.data() + kEffectBankAram, block.data(), kEffectBankBytes);

  // 2. FLATTEN EACH VOICE into the synthetic song's own region, and remember where each went.
  std::vector<std::uint16_t> sources;
  if (firstStream != 0 && inStreams(firstStream)) sources.push_back(firstStream);
  if (secondStream != 0 && inStreams(secondStream) && secondStream != firstStream) {
    sources.push_back(secondStream);
  }
  std::size_t pool = kSfxPoolAram;
  std::vector<std::uint16_t> flatAddresses;
  for (const std::uint16_t source : sources) {
    std::vector<std::uint8_t> flat;
    if (!flattenStream(block, source, widths, &flat, 0)) {
      return failed<akao::Sequence>(
          base::Code::NoSequence,
          "Chrono Trigger: the sound effect's stream at ARAM $" + hex16(source) +
              " contains a jump this build cannot follow");
    }
    if (pool + flat.size() > kSfxRegionEndAram) {
      return failed<akao::Sequence>(
          base::Code::TooSmall,
          "Chrono Trigger: the flattened effect does not fit in the synthetic song region");
    }
    std::memcpy(synthetic.data() + pool, flat.data(), flat.size());
    flatAddresses.push_back(static_cast<std::uint16_t>(pool));
    pool += flat.size();
  }
  if (flatAddresses.empty()) {
    return failed<akao::Sequence>(base::Code::NoSequence,
                                  "Chrono Trigger: the effect has no usable stream");
  }

  // 3. THE V4 HEADER the shared decoder validates: D = CT's track region, E = the region's end,
  // eight track pointers (E = NULL for an unused voice), and the second pointer set mirrored.
  putU16(synthetic, kSfxHeaderAram, kCtSongAramBase);
  putU16(synthetic, kSfxHeaderAram + 2, kSfxRegionEndAram);
  for (int track = 0; track < kFf6TrackCount; ++track) {
    const std::uint16_t pointer = static_cast<std::size_t>(track) < flatAddresses.size()
                                      ? flatAddresses[static_cast<std::size_t>(track)]
                                      : kSfxRegionEndAram;
    putU16(synthetic, kSfxHeaderAram + 4 + 2 * static_cast<std::size_t>(track), pointer);
    putU16(synthetic, kSfxHeaderAram + 20 + 2 * static_cast<std::size_t>(track), pointer);
  }

  // 4. THE SHARED V4-CT READER. `initialProgram` is the driver's SFX start slot (2); for every
  // music decode it stays 0, so this is the only path that changes. The captured DSP state is used
  // for the echo (the effect player's measured constant, docs/130 section 5) and the main volume.
  Ff6ConvertOptions convertOptions;
  convertOptions.initialProgram = kSfxInitialProgram;
  convertOptions.ctEffectPlayer = true;
  auto decoded = decodeFf6AramSongToFf7(synthetic, convertOptions);
  if (!decoded.ok()) return decoded;

  const CtSnapshotCapture capture = readCtSnapshotCapture(snapshot).value;
  akseq::codec::akao::SnesEchoState& echo = decoded.value.snesEcho;
  echo.present = true;
  echo.enabled = true;
  echo.delay = 5;
  echo.feedback = 0x41;
  echo.volume = 0x14;
  echo.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};
  echo.mainVolume = capture.masterVolumeLeft;
  echo.routingMask = static_cast<std::uint8_t>(capture.noiseMask ? 0 : 0);
  echo.source =
      "Chrono Trigger effect player: EDL 5, EFB $41, EVOL $14, FIR $7F (docs/130 section 5: "
      "constant in all 183 sound-effect oracle captures); main volume from this snapshot's MVOL";
  const char* name = ctSfxOracleNameFor(effectId);
  decoded.value.diagnostics.push_back(
      std::string("sound effect $") + hex16(static_cast<std::uint32_t>(effectId)) +
      (name != nullptr ? std::string(" (") + name + ")" : std::string()) +
      ": decoded from THIS snapshot's own resident Chrono Trigger effect bank (ARAM $2F00, " +
      std::to_string(sources.size()) + " voice(s), $E9/$EA jumps flattened); the snapshot's stale "
      "music sequence region was NOT decoded -- the driver had silenced the music voices when the "
      "dump was taken");
  return decoded;
}

// --- the captured-pitch law -----------------------------------------------------------------------

double ctCapturedPitchKey(std::uint16_t capturedPitch, int unityKey, int fineCents) noexcept {
  // pitch/$1000 is the rate ratio to the sample's recorded rate; the bank row's unity key is the
  // key that plays at that rate and `fineCents` is how far the row is detuned from it. So the key
  // that reproduces the captured register is unity + 12*log2(pitch/$1000) - fine/100.
  const double ratio = static_cast<double>(capturedPitch) / 4096.0;
  if (ratio <= 0.0) return -1.0;
  return static_cast<double>(unityKey) + 12.0 * std::log2(ratio) -
         static_cast<double>(fineCents) / 100.0;
}

}  // namespace akseq::codec::snes
