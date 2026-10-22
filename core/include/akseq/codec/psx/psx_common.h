// Akao Sequencer — shared pieces of the PlayStation non-AKAO input drivers.
//
// WHY THIS MODULE EXISTS. Two unrelated PlayStation music systems are being imported in the same
// round: Sony's official PSY-Q `libsnd` SEQ+VAB (FF5 PSX, FF Origins FF1) and the undocumented TOSE
// "SNTp" engine (FF6 PSX, Chrono Trigger PSX). Their containers, banks and sequence languages are
// different — but everything after the decode is the same job:
//
//   * walk a bounded view of the flattened PSF image by VMA (the same `Program::image` /
//     `Program::loadVma` the FF7/FF8/FF9 importers receive);
//   * synthesise ONE `play::AkaoBank` from the song's own sample bodies (raw PSX ADPCM copied
//     verbatim, PSX ADSR1/ADSR2 words composed into the bank's envelope register);
//   * emit canonical AKAO VERSION_1_0 events into `codec::akao::Sequence` — the FF7-shaped model the
//     Player already plays and the FF9 output driver already writes — counting everything that does
//     not map instead of dropping it silently.
//
// The research behind this module is docs/100-105; the format references are docs/100 (Sony SEQ+VAB),
// docs/102 (TOSE SNTp), docs/103 (the FF6/CT corpus census) and docs/104 (the conversion laws).
// Nothing here reads files or touches the UI: a driver is a pure function of its bytes (docs/83 §2).
//
// DESIGN NOTE ON SAMPLE ADDRESSING. Both source families address samples as a byte offset into a
// bank; the synth bank lays every copied sample out from `kPsxBankSpuBase`, so a source offset maps
// to `bankStart = kPsxBankSpuBase + bufferOffset`. The `PsxSampleOrigin` rows keep BOTH identities
// (the source's offset/length and the bank's SPU start/loop), which is what the oracle audit and a
// later FF9 export compare against.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_source_instruments.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::psx {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// Where a synthesised PlayStation bank's samples land in SPU RAM. The real drivers upload their
// banks at 0x1010 (FF5's VAB SPU base, docs/100 §1.2) / at a libsnd allocation (SNTp, docs/102 §3.3);
// one fixed base is enough because the model is self-contained: the Player uploads this bank at this
// address and every articulation is expressed against it. 0x2000 matches the FF8/FF9 importers'
// choice, which the PSX reverb/tests already pin.
inline constexpr std::uint32_t kPsxBankSpuBase = 0x2000;

// A bounded, VMA-addressed view of a flattened PSF image.
//
// The FF8/FF9 importers each carry their own private reader; this one is shared by the two new
// importers so a bounds bug cannot differ between them. Reads outside the image return 0/empty and
// `contains()` is the predicate a parser is expected to check.
class Image {
 public:
  Image() = default;
  Image(std::span<const std::uint8_t> image, std::uint32_t imageVma)
      : image_(image), baseVma_(imageVma) {}

  [[nodiscard]] std::size_t size() const noexcept { return image_.size(); }
  [[nodiscard]] bool empty() const noexcept { return image_.empty(); }
  [[nodiscard]] std::uint32_t baseVma() const noexcept { return baseVma_; }
  [[nodiscard]] std::uint32_t endVma() const noexcept {
    return baseVma_ + static_cast<std::uint32_t>(image_.size());
  }
  [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept { return image_; }

  [[nodiscard]] bool contains(std::uint32_t vma, std::size_t bytes = 1) const noexcept {
    if (vma < baseVma_ || bytes == 0) return false;
    const std::uint64_t offset = static_cast<std::uint64_t>(vma - baseVma_);
    return offset + bytes <= image_.size();
  }

  [[nodiscard]] std::uint32_t offsetOf(std::uint32_t vma) const noexcept {
    return vma >= baseVma_ ? vma - baseVma_ : 0;
  }

  [[nodiscard]] std::uint8_t u8(std::uint32_t vma) const noexcept {
    return contains(vma) ? image_[vma - baseVma_] : 0;
  }
  [[nodiscard]] std::uint16_t u16(std::uint32_t vma) const noexcept {
    if (!contains(vma, 2)) return 0;
    const std::size_t o = vma - baseVma_;
    return static_cast<std::uint16_t>(image_[o] | (image_[o + 1] << 8));
  }
  [[nodiscard]] std::uint32_t u32(std::uint32_t vma) const noexcept {
    if (!contains(vma, 4)) return 0;
    const std::size_t o = vma - baseVma_;
    return static_cast<std::uint32_t>(image_[o]) |
           (static_cast<std::uint32_t>(image_[o + 1]) << 8) |
           (static_cast<std::uint32_t>(image_[o + 2]) << 16) |
           (static_cast<std::uint32_t>(image_[o + 3]) << 24);
  }

  [[nodiscard]] std::span<const std::uint8_t> spanAt(std::uint32_t vma,
                                                     std::size_t bytes) const noexcept {
    if (!contains(vma, bytes)) return {};
    const std::size_t o = vma - baseVma_;
    return image_.subspan(o, bytes);
  }

 private:
  std::span<const std::uint8_t> image_{};
  std::uint32_t baseVma_ = 0;
};

// WHERE A SAMPLE'S LOOP STARTS, from the sample's own ADPCM blocks.
//
// Neither source bank format stores a loop offset in its table: VAB's VAG bodies and the SNTp sample
// payload are raw PSX ADPCM whose 16-byte blocks carry the flags in BYTE 1 (byte 0 is the shift/filter
// header): bit 0 END, bit 1 REPEAT, bit 2 LOOP START — the project's own decoder convention in
// `chip/spu_adpcm.h`, confirmed against the SPU oracle on the SNTp payloads (docs/102 §3.3/§5.2).
// The FF8/FF9 importers read loop offsets from an articulation; these two families cannot, so the loop
// is found the same way the hardware finds it. Returns the byte offset of the loop-start block, or 0
// when the sample never loops (a caller that KNOWS the loop address, as the SNTp path does, passes
// `PsxSampleSpec::loopOffset` and this helper is not consulted).
[[nodiscard]] std::uint32_t findPsxLoopOffset(std::span<const std::uint8_t> sampleBytes) noexcept;

// DOES THE SAMPLE'S OWN FLAG STREAM DECLARE A LOOP? `findPsxLoopOffset` returns 0 both for "the loop
// starts at byte 0" (a whole-sample loop) and for "this sample is one-shot", so a caller that must tell
// them apart asks this question too. Separated because the two source families disagree about which
// flag block is the loop point: Sony's VAG bodies mark the FIRST loop block with LOOP START (bit 2),
// while the TOSE SNTp payloads mark every looping block and the audible loop is the LAST bit-2 block
// before END (docs/102 §5.2, measured on the SPU oracle) — the SNTp importer passes that address
// explicitly as `PsxSampleSpec::loopOffset`, so only the VAG path relies on the first-bit-2 reading.
[[nodiscard]] bool psxSampleLoops(std::span<const std::uint8_t> sampleBytes) noexcept;

// ---------------------------------------------------------------------------------------------
// THE AKAO DEFAULT REVERB TEMPLATES (2026-10-20, the user: "I'm also confused why we're not parsing
// the reverb settings for any of them? they all need to use the Akao default reverb templates.")
// ---------------------------------------------------------------------------------------------
//
// The model's reverb is ONE AKAO preset index (`Sequence::reverbType`; the templates live in
// `chip/spu_reverb.h` `kReverbPresets`). Index 0 means "none", so the usable templates are 1..6:
// 1 Studio Small, 2 Studio Medium, 3 Studio Large, 4 Hall, 5 Space Echo, 6 Half Echo. Hall (4) is the
// AKAO default: every FF2 Origins AKAO document and the FF9 corpus use 4, and the FF9 writer maps a
// model 0 onto 4 for the same reason (`builtin_outputs.cpp`).
//
// A Sony SEQ header carries no reverb field; FF5's rip host supplies a sony libsnd `rtype`
// (Off/Room/Studio A/B/C/Hall/Space/Echo/Delay/Pipe, docs/105 §2) and FF1 has no host at all. A TOSE
// SNTp song may set its own `0xA3` reverb type (0..35, the driver's own 36-entry table). Neither table
// IS the AKAO template set, so the conversion maps what it can onto the AKAO templates and otherwise
// uses the AKAO default — the sources are not left dry, and the export/playback reverb agrees.
inline constexpr std::uint16_t kPsxAkaoDefaultReverbType = 4;  // Hall

// A Sony libsnd host `rtype` onto the AKAO template indices above. This is a NAME-level mapping (the
// two preset sets are different): Off -> none, Room/Studio A -> Studio Small, Studio B -> Studio
// Medium, Studio C -> Studio Large, Hall -> Hall, Space -> Space Echo, Echo/Delay -> Half Echo,
// Pipe -> Hall. Values outside the Sony list use the AKAO default.
[[nodiscard]] std::uint16_t reverbTypeForSonyHost(std::uint8_t rtype) noexcept;

// A TOSE SNTp `0xA3` argument onto the AKAO templates. The driver's 36-entry table is not the AKAO set
// (docs/102 §6): its 0 is the first room preset ("off/room0" in the driver code — a song that wants no
// reverb sends no 0xA3), so 0 maps onto Studio Small; values that name an AKAO template (1..6) carry
// as-is; anything else becomes the AKAO default. The raw value is reported in the import diagnostics,
// never silently lost.
[[nodiscard]] std::uint16_t reverbTypeForSntpType(int type) noexcept;

// The template's name for a report ("Hall", "none", ...). A helper here so both importers and the
// `psfinfo` report say the same thing without each carrying the preset table.
[[nodiscard]] const char* psxReverbTypeName(std::uint16_t type) noexcept;

// One sample the synth bank must carry. `imageOffset` is the offset in the flattened image
// (`vma - image.baseVma()`), `bytes` the exact span to copy. The bytes are never decoded or
// re-encoded: both sides are PSX ADPCM, so the copy is verbatim (docs/104 §4.5).
struct PsxSampleSpec {
  std::uint32_t imageOffset = 0;
  std::uint32_t bytes = 0;
  std::uint32_t loopOffset = 0;  // relative to imageOffset; ignored unless `loops`
  bool loops = false;
  int sourceIndex = -1;  // the source's own VAG/sample id, for the report
};

// One articulation the synth bank must expose. ADSR1/ADSR2 are the source's raw PSX register words
// (the hardware layout `chip::spu::EnvelopeRegister::fromRegister` already reads); `unityKey` and
// `fineTuneCents` are the pitch law of that source tone/record (docs/100 §3, docs/102 §3.2).
struct PsxArtSpec {
  int sampleIndex = 0;
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  int unityKey = 60;
  double fineTuneCents = 0.0;
  std::string label;
};

// Identity of one copied sample: what the source says, and where the synth bank put it.
struct PsxSampleOrigin {
  int sourceIndex = -1;
  std::uint32_t sourceOffset = 0;       // relative to the bank's own sample origin
  std::uint32_t sourceLength = 0;
  std::uint32_t sourceLoopOffset = 0;
  std::uint32_t bankStart = 0;          // absolute SPU byte address in the synth bank
  std::uint32_t bankLoop = 0;
  int art = -1;                         // first articulation naming this sample
  std::vector<int> arts;
  int unityKey = 60;
  double fineTuneCents = 0.0;
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  bool loops = false;
};

struct PsxBankBuild {
  play::AkaoBank bank;
  std::vector<PsxSampleOrigin> origins;
};

// Build the FF7-shaped sample bank from a source's own sample bodies. Articulation i is program i
// (`programMap[i] = i`, `programMapIsPerSong = true`), so the converted sequence's baked `0xA1`
// program numbers select it explicitly and no modulo fallback can land on the wrong sample.
[[nodiscard]] PsxBankBuild buildPsxBank(const Image& image, std::span<const PsxSampleSpec> samples,
                                        std::span<const PsxArtSpec> arts);

// The tally of an import: every class of event the conversion saw, and what happened to it. A test
// asserts these counts (docs/103 §4 gives the corpus figures they are checked against).
struct PsxImportStats {
  int sourceTracks = 0;
  int keptTracks = 0;
  int droppedTracks = 0;

  int sourceEvents = 0;    // events walked (notes + controls), before conversion
  int notes = 0;           // note events emitted into the model
  int ties = 0;
  int rests = 0;
  int emittedEvents = 0;   // total model events written across tracks

  int programs = 0;        // synth-bank articulations (one per used source tone/record)
  int samples = 0;         // distinct sample bodies copied
  int sampleBytes = 0;

  int programSwitches = 0;  // baked 0xA1 program-change events
  int tempoEvents = 0;
  int loops = 0;            // loop starts emitted
  int volumeEvents = 0;
  int panEvents = 0;
  int expressionEvents = 0;
  int reverbEvents = 0;
  // THE MODULATION CLASSES (2026-10-20 round: "measure the LFOs, pitch shift/pitch slides/etc."). Each
  // counts source commands CARRIED into the model, not dropped ones; a command that is recognised but still
  // cannot be represented increments `droppedEvents` and is named in the diagnostics instead.
  int autoPanCommands = 0;     // 0xD0/0xD1 auto-pan depth + limits (TOSE SNTp)
  int vibratoCommands = 0;     // 0xD2/0xD3 vibrato depth + limits (TOSE SNTp)
  int tremoloCommands = 0;     // 0xD4/0xD5 tremolo rate + depth (TOSE SNTp)
  int pitchSlideCommands = 0;  // 0xD6..0xDA pitch-slide start/target/speed (TOSE SNTp)
  // 0x88 (and 0xC0) writes that land while a note is SOUNDING retune that voice: the driver's
  // per-frame engine writes `note pitch + track coarse/fine` to every owned voice, so such a write
  // is a pitch bend / LFO, not per-note tuning. Baked into `A4` steps (bends) or `B4/B5/B6`
  // (periodic runs); a sub-semitone residual the model cannot express is counted, not dropped.
  int pitchBendCommands = 0;          // A4 steps carrying mid-note 0x88/0xC0 movement
  int pitchVibratoCommands = 0;       // notes whose periodic 0x88 run became B4/B5/B6
  int pitchAutomationQuantisations = 0;  // sub-semitone movement not representable by A4
  // The TOSE noise layer: an explicit-voice 0x8C trigger on a note-less setup track keys the chip's
  // noise generator (measured: Slam Shuffle voice 0, NON=1, ADSR1 0xBE0F, VOLL/VOLR 128) and 0xA0 sets
  // the chip-wide noise clock (SPUCNT bits 8..13). Carried as a synthetic model track using the
  // Player's own 0xAC NoiseClock / 0xC4 NoiseOn vocabulary.
  int noiseClockCommands = 0;    // 0xA0 noise-clock operands carried as model 0xAC
  int noiseTriggerCommands = 0;  // 0x8C explicit-voice triggers carried as a noise note track
  int noiseNotes = 0;            // synthetic noise notes added to the model (not source notes)
  int droppedEvents = 0;     // recognised but unrepresentable in the FF7 model
  int unknownCommands = 0;   // bytes the decoder could not classify (a hard error in tests)

  int mergedTracks = 0;
  int mergedLanes = 0;
  bool mergeFailed = false;

  double sequenceSeconds = 0.0;  // converted length at the song's own tempo map

  std::vector<std::string> diagnostics;
  void note(std::string text);
};

// One row the instrument pane / mapping modal lists (the FF8/FF9 importers' row shape).
struct PsxInstrumentRow {
  int id = 0;
  int program = -1;
  std::string label;
};

struct PsxImport {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;
  PsxImportStats stats;

  std::vector<PsxSampleOrigin> samples;
  std::vector<PsxInstrumentRow> instrumentRows;
  std::vector<int> programRow;    // parallel to bank.articulations
  std::vector<int> programArtIds; // parallel to bank.articulations (source art id)
  codec::akao::SourceInstrumentSet sourceInstruments;

  // Stable driver ids: "ff5psx", "ff1psx", "ff6psx", "ctpsx". The decode sets it; the adapter
  // asserts the game its `canRead` claimed rather than inventing a label.
  std::string game;
  std::string family;     // "sony-seq" or "tose-sntp"
  std::string bankLabel;  // English diagnostic text, like the FF8/FF9 drivers'
  bool hasBank = false;
};

// Shared options. `maxModelTracks` is the target's ceiling (docs/86): a dynamic FF9 target keeps
// every part (up to the V3.x WRITER's 32-track cap — kV3MaxTracks, not the model-wide 64: since
// kMaxModelTracks became 64 for PS2/FFX (docs/122/123), passing it here would import more parts
// than the FF9 writer can encode and fail at export instead of merging at import); a static target
// merges non-overlapping parts rather than dropping them. PS2/FFX (P2) passes its own ceiling —
// its ff9 export downsizes with a loss ledger in P4.
struct PsxImportOptions {
  bool mergeEmptyTracks = true;
  int maxModelTracks = codec::akao::kV3MaxTracks;
  double maxSeconds = 0.0;
};

}  // namespace akseq::codec::psx
