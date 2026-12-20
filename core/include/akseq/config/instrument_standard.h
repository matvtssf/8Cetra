// THE INSTRUMENT STANDARD: what an FF8/FF9 instrument actually carries, and how each driver can carry it.
//
// =============================================================================
// Why this file exists
// =============================================================================
//
// The application's instrument model used to know one thing about an instrument's sound: which SAMPLE it
// selects. That is FF4/FF5/FF6/FF7's standard - one sample per articulation, pan and echo live in the
// SEQUENCE, never in the instrument data (docs/79 section 79.12) - and it is why the instrument tab could
// not describe an FF8/FF9 instrument at all.
//
// FF8 (VERSION_3_1) and FF9 (VERSION_3_2) instruments carry more, and docs/79 measured every field against
// the real driver:
//
//   * A MELODIC instrument is up to sixteen key-split slots; each slot is a list of 8-byte REGIONS
//     (art id, low key, high key, four envelope bytes, volume). The driver picks the first region whose
//     key range contains the note (docs/62 section 4.2, docs/72 section 3).
//   * A DRUM KIT is a key-indexed table of 8-byte RECORDS (art id, relative unity key, the same four
//     envelope bytes, attenuation, pan + reverb-on). The written key indexes the table and the record is
//     the whole per-key instrument: it names the sound, the played pitch, the envelope and three defaults
//     - attenuation, pan and reverb-on (docs/79 sections 79.2, 79.3).
//   * The defaults are per RECORD, not per SAMPLE: 15 corpus cases name one articulation from records with
//     different attenuation/pan/pitch (docs/79 section 79.4), so they cannot live on the articulation.
//
// FF7's drum kit is the same SHAPE of data - a per-key record carrying articulation, relative unity,
// attenuation and pan - with two differences: it is twelve records indexed by `note % 12` (keys 24..35),
// and it lives in the SEQUENCE (the `0xEC DrumOn` operand points at it, docs/12 section 8) rather than in
// the sample bank. It carries no reverb bit. The user's own note is the reason this is modelled as a member
// of the same family rather than as an FF8/FF9 special case: "FF7 drums ARE treated like instruments".
//
// EVERY DRIVER EXCEPT FF8/FF9 HAS NO INSTRUMENT-LEVEL HOME FOR THESE FIELDS. Their sequences do have
// commands that can imitate them - `0xAA Pan`, `0xA3 Volume`, `0xC2`/`0xC3` on the PS1 line; `$D4`, `$D2`,
// `$E2`/`$E3` on FF5; and so on - so the values have to be BAKED INTO THE STREAM at the notes they apply
// to. That is the second half of the user's request: "In output drivers other than FF8/FF9 we should have a
// function for most of these per-sample-effects to bake into the sequence stream as their output drivers
// don't support the settings since they're 1-sample instrument based."
//
// =============================================================================
// The selection tool: `DriverInstrumentProfile`
// =============================================================================
//
// So every effect has two facts, and they are different questions:
//
//   1. WHERE THE VALUE LIVES - `storage`/`carrier`: the driver's own record/field (NATIVE), FF7's
//      sequence-resident 0xEC kit (SEQUENCE KIT), a sequence command (BAKED - the driver's own opcode, or
//      for a source-only format with no writer the canonical-model command its import bakes), or
//      UNSUPPORTED when the format cannot carry it. AFTER THE OUTPUT-WRITER ROUND (audit 2026-12-20)
//      THESE ARE THE TARGET FORMAT'S OWN FACTS: FF8/FF9 regions, the N64 soundfont bank, the JAS/IT/FFX/
//      DS instrument records and each driver's own sequence commands - not FF7 opcodes copied into every
//      row. The modal's capability summary and its table therefore agree (see
//      `driverSupportsNativeMultisample` for the key-split check).
//   2. WHERE THE FORMAT'S INSTRUMENT RECORD COULD STORE IT INSTEAD - `nativeStorage`/`nativeCarrier`,
//      when that differs from the build's storage (FF7's drum attenuation/pan in its 0xEC kit). Equal for
//      an ordinary row, both UNSUPPORTED for a purely sequence-baked row.
//
// `streamWritable` is now a NARROW fact: only AKAO VERSION_1_0 (FF7) can receive the FF7-model
// instrument-bake command bytes (`canBakeFor`). It is NOT "does this build have an encoder" - that is
// answered live from the output-writer registry by `instrumentEffectApplication()` below.
//
// The profile is DATA, not a switch statement, for the same reason `config/driver.h` is a table: the
// claim and its justification sit beside each other, a test can iterate every driver, and a driver cannot
// silently answer differently in two places. Every entry in the driver registry must have a profile
// (asserted at compile time in the .cpp), so a new music system cannot be added without answering.

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace akseq::config {

// The driver registry's row type (`config/driver.h`). Only a reference is taken here, so a forward
// declaration is enough and this header does not pull the whole registry in.
struct MusicSystemDriver;

// WHAT A THING IS, as a classification the user owns. Not inferred at play time: the sequence's own
// 0xEC/0xED is a per-track RUNTIME state and is deliberately not folded in here, because an instrument
// one track plays as a kit and another plays melodically has no correct static value. See docs/12 7.2.
//
// IT LIVES IN THIS HEADER so the driver profiles below can key a method by context (a melodic region and
// a drum record answer differently even on the same driver) without the standard layer depending on the
// larger model header.
enum class InstrumentKind : std::uint8_t {
  Melodic = 0,
  Drum = 1,
};

// =============================================================================
// 1. The values an FF8/FF9 instrument carries
// =============================================================================

// THE FOUR ENVELOPE FIELDS a region and a drum record both carry (+3..+6). Encoding is the driver's own
// composition input (docs/62 section 9.3): the driver shifts `attack` into ADSR1's high byte, packs
// `sustainRate`/`sustainMode`/`releaseRate` into ADSR2, and keeps the articulation's own mode bits.
//
//   attack        0..127; bit 7 is the exponential-attack flag (ADSR1 bit 15)
//   sustainRate   0..127
//   sustainMode   0, 3, 5 or 7 - the driver maps these onto ADSR2 bits 15/14 (sustainModeBits)
//   releaseRate   0..31
struct InstrumentEnvelope {
  int attack = 0;
  int sustainRate = 0;
  int sustainMode = 3;
  int releaseRate = 0;

  [[nodiscard]] bool operator==(const InstrumentEnvelope& other) const noexcept {
    return attack == other.attack && sustainRate == other.sustainRate &&
           sustainMode == other.sustainMode && releaseRate == other.releaseRate;
  }
  [[nodiscard]] bool operator!=(const InstrumentEnvelope& other) const noexcept {
    return !(*this == other);
  }
};

// THE VOLUME SCALE'S UNIT. The driver multiplies a voice's composed volume by this byte:
//
//     SPU VOL = ((cachedVol * raw) >> 7) & 0x7FFF        (docs/79 section 79.3.1)
//
// with ONE special case: raw == 0 means "no scaling" (x1.0), because that is the branch the driver takes
// before a record has set anything. So the useful range is 0..127 where 0 and 127 are both close to unity
// and the middle values really are quieter. `instrumentVolumeGain` is the ONE conversion from the byte to
// a linear gain, so the bake, the UI readout and the tests cannot disagree about what a value means.
inline constexpr int kInstrumentVolumeUnity = 0;
inline constexpr int kInstrumentVolumeMax = 127;

// The linear gain of a volume/attenuation byte. raw 0 => 1.0 (the driver's no-scaling branch); otherwise
// raw/128. Values outside 0..127 are clamped rather than wrapped - a malformed record must not become a
// louder one.
[[nodiscard]] double instrumentVolumeGain(int raw) noexcept;

// ONE KEY-SPLIT REGION of a multisample instrument. The first region whose [lowKey, highKey] contains the
// note wins, which is the driver's own first-match rule (docs/68 section 6; docs/72 section 3).
//
// `pan` and `reverb` are PRODUCT EXTENSIONS, and they are -1 ("inherit the track's state") by default
// because FF8/FF9 melodic regions do not carry them: only drum records do (docs/79 section 79.5). Keeping
// them on the region rather than only on the kit is what lets a user give a melodic instrument default
// pan/reverb on an output driver that bakes, without pretending FF8's regional record has a field it does
// not. A value of -1 is the honest default and the bake leaves the track alone for it.
struct InstrumentRegion {
  int lowKey = 0;        // 0..127 inclusive
  int highKey = 127;     // 0..127 inclusive; >= lowKey
  int sample = -1;       // a SAMPLE id in InstrumentModel::samples, -1 = unassigned
  int volume = 127;      // see the volume scale above
  InstrumentEnvelope envelope{};
  int pan = -1;          // 0..127, 64 = centre, -1 = inherit the track's pan
  int reverb = -1;       // 0 = off, 1 = on, -1 = inherit the track's send
  int coarseTune = 0;    // -60..+60 semitones offset
  int fineTune = 0;      // -99..+99 cents offset
};

// ONE PER-KEY DRUM RECORD. FF8/FF9: the record table is keyed by the WRITTEN key (the kit index); FF7:
// records index keys 24..35 and the player reads record `note % 12`. Both are the same model here - the
// key field says which - and the driver profile says where the driver stores the record.
struct InstrumentDrumRecord {
  int key = 24;          // the kit index: absolute written key for FF8/FF9, 24..35 for FF7's 12 records
  int sample = -1;       // a SAMPLE id in InstrumentModel::samples, -1 = unassigned
  int relUnityKey = 60;  // the driver's played pitch for this record (the key played does not transpose it)
  int volume = 127;      // attenuation, same 0..127 scale as a region's volume
  int pan = 64;          // 0..127, 64 = centre (FF7: `0xEC` record +4)
  int reverb = 1;        // 0/1: this voice's EON send (FF8/FF9 only; FF7's kit has no bit for it)
  InstrumentEnvelope envelope{};
  int coarseTune = 0;    // -60..+60 semitones offset
  int fineTune = 0;      // -99..+99 cents offset
};

// ONE NOTE'S RESOLVED DEFAULTS, after the model (region or drum record) is consulted. `pan`/`reverb` of
// -1 mean "inherit", which is a real answer and never zero. `hasEnvelope` says whether the four envelope
// bytes are this instrument's own - a neutral record (an FF4-FF7 instrument with no map) must NOT have its
// envelope baked, because the articulation's own envelope is the right one and writing zeroes over it
// would silence a note's attack. This is what the bake consumes and what the UI previews, so a display can
// never disagree with what the stream will receive.
struct InstrumentEffectValues {
  int volume = kInstrumentVolumeUnity;
  int pan = -1;
  int reverb = -1;
  InstrumentEnvelope envelope{};
  bool hasEnvelope = false;
  [[nodiscard]] bool operator==(const InstrumentEffectValues& other) const noexcept {
    return volume == other.volume && pan == other.pan && reverb == other.reverb &&
           envelope == other.envelope && hasEnvelope == other.hasEnvelope;
  }
};

[[nodiscard]] InstrumentEffectValues effectValuesFromRegion(const InstrumentRegion& region) noexcept;
[[nodiscard]] InstrumentEffectValues effectValuesFromDrumRecord(const InstrumentDrumRecord& record) noexcept;

// THE EIGHT AKAO ADSR FIELDS a region/record's four envelope bytes select, composed over the articulation's
// own fields exactly as the driver composes ADSR1/ADSR2 (docs/62 section 9.3, docs/72 section 7):
//
//     ADSR1 = (attack << 8) | (art.ADSR1 & 0x80FF)          -> attack rate + attack mode from the region,
//                                                              decay rate and sustain level from the art
//     ADSR2 = (sustainRate << 6) | sustainModeBits(mode) | releaseRate | (art.ADSR2 & 0x2020)
//                                                              -> sustain/release rates and the sustain
//                                                                 mode from the region, release mode from
//                                                                 the art
//
// It exists so the UI's preview and any future bank writer compose the register the SAME way; the importers
// already contain this arithmetic (`composeMelodicAdsr`/`composeDrumAdsr`), and this is the shared statement
// of it rather than a second implementation that can drift.
//
// `articulation` is the eight-field form `AkaoArticulation::adsrFields` carries (attack, decay, sustain
// level, sustain rate, release rate, attack mode, sustain mode, release mode); the returned array uses the
// same layout and the same encoding `adsrFromFields` reads.
[[nodiscard]] std::array<std::uint8_t, 8> composeInstrumentEnvelope(
    const std::array<std::uint8_t, 8>& articulation, const InstrumentEnvelope& envelope) noexcept;

// THE SUSTAIN MODE, both directions, beside the composition above so the two cannot drift: the model stores
// the driver's mode NUMBER (0/3/5/7) and ADSR2 carries it in bits 15/14. These are the same table the
// importers' `sustainModeBits` and the driver's voice setup implement (docs/62 section 9.3).
[[nodiscard]] inline std::uint16_t sustainModeBitsFor(int mode) noexcept {
  switch (mode) {
    case 3: return 0x4000;
    case 5: return 0x8000;
    case 7: return 0xC000;
    default: return 0;
  }
}

// The model's sustain-mode number for a composed ADSR2.
[[nodiscard]] inline int sustainModeFromBits(std::uint16_t adsr2) noexcept {
  switch (adsr2 & 0xC000u) {
    case 0x4000u: return 3;
    case 0x8000u: return 5;
    case 0xC000u: return 7;
    default: return 0;
  }
}

// THE INVERSE OF THE COMPOSED REGISTER: the four envelope fields a COMPOSED ADSR1/ADSR2 pair carries, in the
// model's own units (`attack` bit 7 = the exponential-attack flag, `sustainMode` 0/3/5/7, `releaseRate`
// 0..31).
//
// WHY IT EXISTS. A converter that has already composed the source registers - or a direct-articulation note,
// where the driver plays the art's ADSR1/ADSR2 unchanged - has registers, not record bytes, and the bake's
// only envelope inputs are those four fields. Splitting the register back into them is exact for the five
// sequence-expressible digits (docs/62 section 9.3):
//
//     attack       = ADSR1 bits 8..14 (rate), bit 15 -> the model's bit 7
//     sustainRate  = ADSR2 bits 6..12
//     sustainMode  = ADSR2 bits 15/14 through `sustainModeFromBits`
//     releaseRate  = ADSR2 bits 0..4
//
// THE OTHER THREE DIGITS ARE DELIBERATELY NOT HERE: the DECAY rate (ADSR1 bits 4..7), the SUSTAIN LEVEL
// (ADSR1 bits 0..3) and the RELEASE MODE (ADSR2 bit 5) have no model field - they stay the articulation's
// (docs/81 section 81.3.7). So this is lossless with respect to every field the bake can write, and silent
// about the ones it cannot.
[[nodiscard]] inline InstrumentEnvelope envelopeFromComposedRegisters(std::uint16_t adsr1,
                                                                    std::uint16_t adsr2) noexcept {
  InstrumentEnvelope envelope;
  envelope.attack = (static_cast<int>(adsr1 >> 8) & 0x7F) | ((adsr1 & 0x8000u) != 0 ? 0x80 : 0);
  envelope.sustainRate = static_cast<int>((adsr2 >> 6) & 0x7F);
  envelope.sustainMode = sustainModeFromBits(adsr2);
  envelope.releaseRate = static_cast<int>(adsr2 & 0x1F);
  return envelope;
}

// =============================================================================
// 2. The selection tool: per driver, per effect, per context
// =============================================================================

// THE EFFECTS this standard knows. A region/record carries Volume (region volume / drum attenuation), Pan,
// Reverb and the four envelope fields; KeySplit is the region map itself - "which sample does this key
// play" - which is listed among the effects because a driver with no multisample support must bake it as
// program changes instead (that is exactly what the FF8/FF9 importers already do, docs/68 section 6).
enum class InstrumentEffect : std::uint8_t {
  Volume = 0,
  Pan = 1,
  Reverb = 2,
  AttackRate = 3,
  SustainRate = 4,
  SustainMode = 5,
  ReleaseRate = 6,
  KeySplit = 7,
};
inline constexpr int kInstrumentEffectCount = 8;

// WHERE ONE EFFECT CAN LIVE.
enum class EffectStorage : std::uint8_t {
  // The driver has no way to express the effect at all. Pan and reverb on the 2A03 are the real cases:
  // the chip has two square channels and no pan register, and no echo unit, so a NES tune's pan is not
  // "missing", it does not exist.
  Unsupported = 0,
  // The driver's own instrument/sample data carries it: an FF8/FF9 region's volume, a drum record's
  // attenuation/pan/reverb, an articulation's envelope. No sequence bytes are needed.
  NativeInstrumentData = 1,
  // The driver stores a per-key instrument RECORD in the SEQUENCE rather than the bank: FF7's `0xEC
  // DrumOn` kit, whose 5-byte records carry articulation, relative unity, attenuation and pan. It is
  // still instrument data - the user is right that FF7 drums are treated like instruments - it just
  // lives in the stream, and it is why an FF7 drum kit is in this family at all.
  SequenceInstrument = 2,
  // No instrument-level field exists, so the effect must be written into the stream as control events at
  // the notes it applies to. This is the bake: docs/79 section 79.7.2 option A.
  SequenceEvent = 3,
};

struct EffectMethod {
  // WHERE THE SELECTED DRIVER STORES THE EFFECT: its own instrument data, FF7's sequence-resident kit, a
  // sequence command, or nowhere. NATIVE means the driver's own record/field carries it (FF8/FF9 region,
  // N64 soundfont, JAS/IT/FFX/DS instrument record, N-SPC/Suzuki slot); BAKED means the driver's own
  // stream command (or, for a source-only format with no writer, the canonical-model command its import
  // bakes). See the header's 2b block for what THIS BUILD can do with the target (the output writer).
  EffectStorage storage = EffectStorage::Unsupported;
  // The driver's own field or command, UNTRANSLATED because it is a format fact ("0xAA Pan",
  // "region +7 volume"). Empty for Unsupported.
  std::string_view carrier;

  // THE INSTRUMENT-RECORD ALTERNATIVE, when it differs from `storage`. For FF7 drums: the format stores
  // attenuation and pan in the `0xEC` kit, while the build bakes them as `0xA3`/`0xAA` until the kit
  // writer exists; the modal's tooltip shows this native alternative. FF8/FF9 melodic pan/reverb are
  // SequenceEvent with nativeStorage Unsupported (the melodic region has no such field). Equal to
  // `storage` when they agree, which is the ordinary case after the 2026-12-20 audit.
  EffectStorage nativeStorage = EffectStorage::Unsupported;
  std::string_view nativeCarrier;

  [[nodiscard]] bool native() const noexcept {
    return storage == EffectStorage::NativeInstrumentData ||
           storage == EffectStorage::SequenceInstrument;
  }
};

// ONE DRIVER'S ANSWER FOR EVERY EFFECT, in both a melodic and a drum context. The two contexts genuinely
// differ on the same driver - FF7's kit carries drum attenuation and pan natively but its melodic bank
// carries neither - which is why this is not one flat array.
struct DriverInstrumentProfile {
  std::string_view driverId;  // matches MusicSystemDriver::id
  std::array<EffectMethod, kInstrumentEffectCount> melodic{};
  std::array<EffectMethod, kInstrumentEffectCount> drum{};
  // WHETHER THIS STREAM CAN RECEIVE THE FF7-MODEL INSTRUMENT-BAKE COMMAND BYTES (`canBakeFor`): true for
  // AKAO VERSION_1_0 only. That is a narrower question than "does this build have an output writer for
  // this driver" - since the output-writer round FF8/FF9, the SNES families, N64, IT and FFX all have
  // their own writers and are NOT "no encoder". Use `instrumentEffectApplication()` for that verdict.
  bool streamWritable = false;

  [[nodiscard]] const EffectMethod& method(InstrumentEffect effect,
                                           InstrumentKind kind) const noexcept {
    const auto index = static_cast<std::size_t>(effect);
    return kind == InstrumentKind::Drum ? drum[index] : melodic[index];
  }
};

// The profile for a driver, or nullptr for an id the registry does not have. nullptr is a real answer (a
// settings file naming a removed driver) and is never silently turned into the default here.
[[nodiscard]] const DriverInstrumentProfile* instrumentProfileForDriver(std::string_view driverId) noexcept;

// The profile for a registry row. Never null: the registry's ids and the profiles' ids are checked against
// each other at compile time.
[[nodiscard]] const DriverInstrumentProfile& instrumentProfileFor(const MusicSystemDriver& driver) noexcept;

// The default profile (AKAO VERSION_1_0, FF7's) - the one the FF7-model bake writes. The bake is unchanged
// by the other writers: it only ever inserts AKAO VERSION_1_0 opcodes (canBakeFor).
[[nodiscard]] const DriverInstrumentProfile& defaultInstrumentProfile() noexcept;

// True when `driverId` supports per-instrument / per-region sample tuning (coarse semitones + fine cents)
// rather than keeping tuning strictly on the raw sample articulation (FF8/FF9) or having no samples (2A03).
[[nodiscard]] bool supportsPerInstrumentSampleTuning(std::string_view driverId) noexcept;

// ONE ROW OF THE DESTINATION TABLE the instrument tab shows: which storage will be used, in the driver's
// own words, and which the format could use instead. Built from the profile, so the table cannot disagree
// with what the bake does.
struct InstrumentEffectPlan {
  InstrumentEffect effect = InstrumentEffect::Volume;
  InstrumentKind kind = InstrumentKind::Melodic;
  EffectMethod method{};
};
[[nodiscard]] std::array<InstrumentEffectPlan, kInstrumentEffectCount> planInstrumentEffects(
    const DriverInstrumentProfile& profile, InstrumentKind kind) noexcept;

// The catalogue key for an effect name ("VOLUME", "PAN", ...), so the pane's words come from locales and
// the profiles only carry format facts.
[[nodiscard]] const char* instrumentEffectNameKey(InstrumentEffect effect) noexcept;

// The catalogue key for a short storage word ("NATIVE", "SEQUENCE KIT", "BAKED", "UNSUPPORTED").
[[nodiscard]] const char* effectStorageNameKey(EffectStorage storage) noexcept;

// =============================================================================
// 2b. WHAT THIS BUILD CAN ACTUALLY DO WITH THE SELECTED TARGET
// =============================================================================
//
// THE THREE-WAY RULE WAS WRITTEN WHEN FF7 WAS THE ONLY WRITER. It asked `canBakeFor()` - "can this
// build insert AKAO VERSION_1_0 control events into that stream?" - and called a "no" an "no output
// encoder". After the output-writer round that is false for every other driver with its own encoder
// (FF8/FF9, the SNES families, N64, IT, FFX, ...): they have a writer, just not FF7's opcodes. The
// destination modal said "this build has no NINTENDO 64 output encoder - imported songs play through
// the FF7 stream" for a driver whose own N64 MML writer is registered.
//
// The verdict is therefore computed from the OUTPUT WRITER REGISTRY, the actual capability:
//   * Native       - every effect row is stored in the driver's own instrument data (no stream bake).
//   * Encoded      - a writable output writer exists for this id; what the instrument data cannot hold
//                    is written by that writer's own stream encoder (the old "importBake" sentence).
//   * PlaybackOnly - a registered output driver exists under this id, but it is read-only: this build
//                    plays it and refuses native export (GC, XG, Capcom V3 today).
//   * NoEncoder    - no output writer exists for this id. The sentence names the target the registry
//                    actually converts a song of this driver to (FF7 for the 2A03 rows, FF9 for the PSX
//                    source-only systems, ...), never a hard-coded "FF7 stream".
enum class InstrumentEffectApplication : std::uint8_t {
  Native = 0,
  Encoded = 1,
  PlaybackOnly = 2,
  NoEncoder = 3,
};
[[nodiscard]] InstrumentEffectApplication instrumentEffectApplication(
    std::string_view driverId, const DriverInstrumentProfile& profile, InstrumentKind kind) noexcept;

// The stable word the readback prints ("native", "encoded", "playbackOnly", "noEncoder").
[[nodiscard]] const char* instrumentEffectApplicationWord(InstrumentEffectApplication application) noexcept;

// =============================================================================
// 3. The value-level rules shared by the model, the bake and the UI
// =============================================================================

// A region's key range contains `key` (inclusive both ends, and a low/high pair that arrived reversed is
// read the way it was written rather than silently swapped - the caller can validate).
[[nodiscard]] bool regionCoversKey(const InstrumentRegion& region, int key) noexcept;

// The first region whose range contains `key`, or nullptr. The driver's own rule, used by the model-level
// bake so it cannot pick a different region than the UI highlighted.
[[nodiscard]] const InstrumentRegion* firstRegionForKey(const InstrumentRegion* regions, std::size_t count,
                                                        int key) noexcept;

// The kit record for a key: exact key first, then - when the table is an FF7 12-record kit keyed 24..35 -
// the `24 + key % 12` record the driver would read. nullptr when the table has no answer.
[[nodiscard]] const InstrumentDrumRecord* drumRecordForKey(const InstrumentDrumRecord* records,
                                                           std::size_t count, int key) noexcept;

}  // namespace akseq::config
