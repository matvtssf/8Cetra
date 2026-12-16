// Akao Sequencer — Nintendo 64 sound-effect enumeration (N7a): the catalogue half of SFX import.
//
// WHAT THIS IS. A user-visible SFX tab needs rows before any decode happens. This module turns an
// `N64SetImage` (n64_set.h) into the catalogue of sound effects that can be enumerated honestly from the
// set's own bytes:
//
//   (a) FontSfxList   — Zelda64/MM only: each soundfont's SFX list entry (`SoundEffect` = one `TunedSample`,
//                       8 bytes; docs/166 §7.2, docs/167 §167.7 shape (a)). The record counts come from the
//                       `gSoundFontTable` descriptor rows (`shortData3 = numSfx`, docs/166 §3.2), which the
//                       set carries in its AudioTables descriptor payload (n64_set.h's `.8CT` tables).
//   (b) EngineScript  — the game's own dispatch tables, both engines:
//                       SM64: sequence 0 (`00_sound_player`) is the SFX program, and its eight `soundref`
//                       dynamic tables hold 624 u16 sequence offsets indexed by sound id
//                       (112+56+64+128+40+128+32+64; docs/165 §3.2/§12).
//                       OoT/MM: sequence 0's per-bank CHAN dyntables hold the u16 script offsets of the
//                       non-voice SFX banks. OoT (decomp `oot/tools/extract_audio.py`): 1,259 offsets over
//                       seven banks (player 224, item 80, environment 248, enemy 499, system 72, ocarina 8,
//                       voice 128). MM (`mm/tools/extract_audio.py`): 2,275 offsets (player 464, item 112,
//                       environment 464, enemy 733, system 96, ocarina 16, voice 390). Each table entry is one
//                       row; the row carries the table/bank, the entry index and the raw script offset so N7b
//                       can decode the entry through the ordinary importer.
//   (c) EngineIoUnenumerable — the honest class: sounds triggered only through engine I/O slots, `runseq`
//                       or game-state branches are not statically enumerable, and the games' sound-ID
//                       *name* tables (SM64 `SOUND_*`, Zelda64 `NA_SE_*`) live in the game's headers, not in
//                       an extracted set. This class contributes **zero fabricated rows** and exactly one
//                       explanatory summary row + the catalogue's one-line report (docs/167 §167.7 shape
//                       (c), docs/124 D3: a row must decode to a real document, never a placeholder).
//
// WHAT IT IS NOT. No decode (N7b), no bank transcode, no UI, no file I/O: pure bytes in, rows out. The
// row's payload fields are exactly what a later one-document decode needs (`fontId` + `sfxListIndex` +
// resolved `sampleIndex`, or `soundrefBlock`/`soundrefEntry`/`scriptOffset`). Every offered SFX row is
// expected to decode to the same `N64Import` result type as a song (docs/167 §167.7 rule 2), so the shell
// needs no special case.
//
// MEASURED CATALOGUE SIZE (docs/170 §8.2/§9 and the 2026-11-10 SFX-tab measurements, [M]): retail OoT
// carries 177 font SFX entries (fonts 0 and 1, 136 + 41) PLUS 1,259 engine-script rows from sequence 0's
// seven per-bank CHAN dyntables (the non-voice effects; docs/166 §9.4/§10.4). Retail MM carries 541 font SFX
// entries PLUS 2,275 engine-script rows (the `mm/tools/extract_audio.py` layout, added 2026-11-30: its
// handlers dispatch through 2-3 channels per bank and select a sub-block from the id's high bits, but the
// CHAN tables are contiguous, so one bank is one table). The `NA_SE_*` id NAMES (1,263 ids in 7 banks on
// OoT) stay game-header data and are never invented; 4 OoT inventory ids have no seq-0 table entry in the
// decomp spec. Retail SM64 carries 624 seq-0 soundref script entries and 483 `SOUND_*` engine ids (no
// per-font list).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/collection/song_catalog.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The three enumerable shapes of docs/167 §167.7. EngineIoUnenumerable is a class marker: it appears in the
// catalogue exactly once (when the caller keeps the summary row), never once per fabricated effect.
enum class N64SfxKind : std::uint8_t {
  FontSfxList = 0,         // (a) one soundfont SFX-list entry (TunedSample)
  EngineScript = 1,        // (b) one dispatch-table script entry: SM64 seq-0 soundref block, OoT seq-0 bank
  EngineIoUnenumerable = 2, // (c) the non-enumerable class: one summary row, no invented ids
  // (d) A RECORD OF A B1 BANK's instrument 0, which IS the game's sound-effect list: Conker's 1,762 records
  // and GoldenEye 007's 261 (2026-11-28; `goldeneye.h` says how the second bank rides in the set image).
  // sfxListIndex is the sound record's index in the bank's flat sound list and sampleIndex its wave record;
  // `blobIndex` is WHICH ConkerControl/SampleBank blob pair the bank is (0 for Conker's single bank, 1 for
  // GoldenEye's effects bank), and fontId is 0. NOT named for a record type: `ConkerSound` is conker.h's
  // parsed record, while these rows exist so both games' sound banks reach the SFX tab the same way.
  BankSfxRecord = 3,
};

[[nodiscard]] const char* n64SfxKindName(N64SfxKind kind) noexcept;

// The Zelda64/OoT per-bank seq-0 dyntable names, in bank-index order (decomp table specs,
// `oot/tools/extract_audio.py:158-186`; docs/166 §9.4/§10.4): player, item, environment, enemy, system,
// ocarina, voice. An index outside 0..6 returns "unknown".
[[nodiscard]] const char* n64SfxEngineBankName(int bank) noexcept;
inline constexpr int kN64SfxZeldaEngineBankCount = 7;
// The number of CHAN dyntable entries the decomp records for bank 0..6 (player 224 = 128 + 96); 0 when the
// bank index is outside 0..6.
[[nodiscard]] int n64SfxZeldaEngineBankEntries(int bank) noexcept;

// One catalogue row. `id` is a stable, honest catalogue key, not a fabricated game name: `FONT_SFX_<font>_<n>`
// for shape (a) and `SOUNDREF_<block>_<n>` for shape (b); `displayName` is empty because an extracted set
// carries no sound-ID name table (the games' `NA_SE_*`/`SOUND_*` names live in their headers). `note` carries
// the source sentence (or the diagnostic for the summary row). `sourceKind`/`blobIndex` identify the set blob
// the row's bytes live in; the remaining fields are the decode handle for N7b.
struct N64SfxRow {
  N64SfxKind kind = N64SfxKind::FontSfxList;
  N64BlobKind sourceKind = N64BlobKind::Soundfont;
  int blobIndex = -1;
  std::string id;
  std::string displayName;
  std::string note;

  // Shape (a): gSoundFontTable row + index into the parsed Soundfont::soundEffects vector, and the
  // resolved sample index (into Soundfont::samples; -1 = none).
  int fontId = -1;
  int sfxListIndex = -1;
  int sampleIndex = -1;

  // Shape (b): the table index + entry inside it + the u16 script offset stored there. SM64: the sequence-0
  // soundref block 0..7; Zelda64/OoT: the seq-0 per-bank CHAN dyntable 0..6 (see `engineBank`).
  int soundrefBlock = -1;
  int soundrefEntry = -1;
  std::uint32_t scriptOffset = 0;
  // Shape (b) Zelda64/OoT only: which per-bank seq-0 CHAN dyntable the row came from (0 player, 1 item,
  // 2 environment, 3 enemy, 4 system, 5 ocarina, 6 voice; -1 for SM64 rows) and the table's byte offset
  // inside sequence 0. `soundrefBlock`/`soundrefEntry` carry the table index/entry for both models.
  int engineBank = -1;
  std::uint32_t scriptTableOffset = 0;

  // Shape (d) EXTRA FIELDS, when the family's EFFECT ENGINE states its own pitch/mix law rather than reading the
  // record as a sequence player would. GoldenEye 007's `snd.c` is that case (measured 2026-11-28), and
  // Conker's `n_sndplayer.c` uses the same law (`KEYMAP_PITCHCENTS_EXACT` / `KEYMAP_FXMIX`): its instrument
  // 0 reuses the `ALKeyMap` bytes as SOUND PARAMETERS - `keyMin & 0x3F` is a slot GROUP, `keyMax & 0x0F` an FX
  // MIX and `keyMax & 0x20` a pitch flag - and it starts every voice at
  // `alCents2Ratio(keyBase*100 + detune - 6000)` (`DEFAULT_SETUP_PITCH_SHIFT`), i.e. **keyBase 60 is the recorded
  // rate**. A sequence-player reading of the same bytes plays 259 of the 261 effects at the wrong rate (measured
  // -2400..+707 cents), which is the playback defect the user reported. So the enumeration carries the note key
  // that reproduces the engine's rate, and the effect's own wet fraction:
  //   * `pitchKey`   the document's note key (-1 = the family has no such law: use the sound's keyBase);
  //   * `reverbSend` the engine's fxmix as the AL wet fraction 0..127 (-1 = the family states none).
  int pitchKey = -1;
  int reverbSend = -1;
};

// The catalogue and its report. `reportLine` is the ONE explanatory line for the non-enumerable class and the
// per-model counts (docs/167 §167.7 acceptance: a tab with fabricated rows is a defect; zero rows + one line
// is a pass). `diagnostics` carries per-blob parse failures / pairing mismatches, never invented rows.
struct N64SfxCatalogue {
  std::vector<N64SfxRow> rows;
  std::string reportLine;
  std::vector<std::string> diagnostics;
};

struct N64SfxOptions {
  // Keep the single EngineIoUnenumerable summary row + the report line (default true; the row is not an SFX).
  bool includeEngineIoRow = true;

  // Optional pre-parsed AudioTables payload tables (n64_set.h's `.8CT` descriptor blob). When null the
  // module parses the set's AudioTables blob itself; when supplied it must describe the same set.
  const std::vector<N64DescriptorTable>* descriptorTables = nullptr;

  // SM64: which Sequence blob is sequence 0 (the SFX program). Extracted sets are built in canonical order,
  // so 0 is the documented default (docs/165 §3.2); a caller with a reordered set can name another.
  int sm64SoundPlayerBlobIndex = 0;

  // Zelda64 (OoT/MM): enumerate the game's own SFX dispatch rows from sequence 0's per-bank CHAN dyntables
  // (the non-voice effects live here: environment/enemy/system/...). The tables are each title's decomp
  // layout: OoT (`oot/tools/extract_audio.py:158-186`; docs/166 §9.4/§10.4) player 224 (128+96), item 80,
  // environment 248, enemy 499, system 72, ocarina 8, voice 128 = 1259 offsets; MM (`mm/tools/extract_audio.py`)
  // player 464, item 112, environment 464, enemy 733, system 96, ocarina 16, voice 390 = 2275 offsets. The
  // NA_SE_* id NAMES are still game-header data (never fabricated); 4 of OoT's 1263 inventory ids have no
  // table entry in the decomp spec.
  bool enumerateZeldaEngineScripts = true;
  // Which Sequence blob is Zelda64's sequence 0. -1 = detect it: the extracted blob named `seq_0...`, else
  // the first Sequence blob whose layout for the set's ABI validates (every table in the blob, every entry a
  // plausible script offset). Out of range is a named refusal.
  int zeldaSfxSequenceBlobIndex = -1;

  // GoldenEye 007: which ConkerControl/SampleBank blob PAIR is the game's effects bank (`goldeneye.h`: the set
  // carries the music bank as pair 0 and the effect engine's own 261-record bank as pair 1). The pair is read
  // with `ConkerBankPointers::PlainOffsets`, because it is the SDK's bank file untouched. Out of range is a
  // named refusal rather than an empty catalogue.
  int goldenEyeSfxBankIndex = 1;

  // Banjo-Kazooie: the same shape (`banjo.h`) - the set's pair 1 is `sfxInstruments_init`'s one-instrument
  // sound list, read with `ConkerBankPointers::PlainOffsets`.
  int banjoSfxBankIndex = 1;

  // Donkey Kong 64 (`dk64.h`): pair 1 is the LZB-inflated `B1` SFX bank (1,126 sounds), read with
  // `ConkerBankPointers::PlainOffsetsDirect` (+0 ADPCM frame stream, seeded loop states).
  int dk64SfxBankIndex = 1;

  // Banjo-Tooie (`banjo_tooie.h`): pair 0 is the flat sound bank whose instrument 0 lists the 695 SFX.
  int banjoTooieSfxBankIndex = 0;
};

// Enumerate the set's sound effects. Total, pure, deterministic. Refusals by name:
//   TooSmall          the set image has no bytes/blobs
//   UnsupportedValue  the set's abiHint is MmlAbiId::Unknown (no SFX model can be chosen)
//   CorruptHeader     SM64 without a Sequence blob (or a bad sound-player blob index); Zelda64 without an
//                     AudioTables blob, without a SoundfontTable descriptor, or without a Soundfont blob;
//                     an AudioTables payload that does not parse (its detail is propagated)
// Degenerate-but-readable cases are not refusals: a seq-0 blob shorter than the documented US soundref
// layout yields zero EngineScript rows + the one honest unenumerable row + a diagnostic (never fabricated
// offsets), and a soundfont that fails to parse is skipped with a diagnostic.
[[nodiscard]] Result<N64SfxCatalogue> enumerateN64SoundEffects(const N64SetImage& set,
                                                               const N64SfxOptions& options = {});

// Convenience wrapper for callers that only need the rows: the same enumeration, returning an empty vector
// on a refusal (use enumerateN64SoundEffects when the named refusal matters).
[[nodiscard]] std::vector<N64SfxRow> listN64SoundEffects(const N64SetImage& set,
                                                         const N64SfxOptions& options = {});

// The row's user-facing label: `displayName` when the source carries one, else the honest `id`.
[[nodiscard]] std::string n64SfxRowLabel(const N64SfxRow& row);

// ============================================================================================================
// N7b — THE ONE-DOCUMENT DECODE AND THE CATALOGUE-ROW CONVERSION (docs/167 §167.7 rule 2, docs/168 §168.10)
// ============================================================================================================
//
// Every offered SFX row decodes to an `N64Import` — the SAME result type a song import returns — so the shell
// has no SFX special case: the open path, the track view, the bank/Instrument pane and the report all read the
// row exactly as they read a song (docs/167 §167.7 rule 2). A row never becomes a placeholder document: a row
// that cannot be decoded is a NAMED `base::Result` refusal, never an empty model offered as an effect.
//
// SHAPE (a) FontSfxList. The row's one `SoundEffect` (a `TunedSample`: a sample index + a frequency factor,
// docs/166 §7.2) becomes a minimal neutral `MmlSequence`: one channel whose `program` is the ABI's SFX-list
// operand (0x7E on OoT/MM) and whose `soundfont` is the row's font id, one layer, one note. The note's model
// key is 60 (the target bank's unity key: `buildN64Bank` encodes the sample at its own rate with unity key 60,
// so the one-shot plays at its recorded pitch). The `SoundEffect` record carries NO timing and NO velocity, so
// `N64SfxDecodeOptions` states the document's defaults (default-tempo 120 BPM — the ABI's own default,
// docs/166 §4.3 — one beat = 48 ticks of gate, and velocity 127); the report line says they are stated
// defaults, not source facts. The neutral document then goes through the ordinary
// `importN64SequenceOnly` mapper.
//
// The BANK path for shape (a) builds the set's Zelda64 bank model for exactly one `N64ProgramUse`
// (`kind = SfxList`, `operand = 0x7E`, `key = the row's SFX-list index`) through `buildN64Bank`, so the result
// has `hasBank == true` and one articulation: `bank.articulations.size() == 1`, `samples.size() == 1`,
// `programArtIds.size() == 1`. When the set cannot supply the sample (no SampleBank blob, no sample-bank
// descriptor, the font blob does not parse, the `TunedSample` selects no sample, the transcode refuses) the
// result is an EMPTY bank with a NAMED `bank:` report line naming the reason — never a silent empty bank.
//
// SHAPE (b) EngineScript. The row is one entry of the game's dispatch tables: SM64's sequence-0 eight
// `soundref` tables (docs/165 §3.2/§12) or OoT/MM's sequence-0 seven per-bank CHAN dyntables (docs/166
// §9.4/§10.4) — a u16 offset to a CHANNEL script.
//
// SM64 DECODE CONTEXT. The row script is a CHANNEL-SCRIPT offset the engine reaches with `chan_dyncall` from
// the channel's MAIN LOOP, and the channel reached that loop from its PROLOGUE, which is what executes
// `chan_largenoteson` (a channel starts in SHORT-note mode, docs/165 §4.7). Starting the walker at the row
// script therefore reads every large-note layer command with the short-note operand layout: measured on
// SOUND_ACTION_TERRAIN_JUMP the direct decode produced 4 notes (keys 41,12,46,24) where the engine plays 2
// (layer_note1 41, 0x0c, 117; layer_note1 46, 0x18, 117; confirmed against the decomp's own
// `seq_decoder.py` on a patched copy). The decode therefore runs the channel PROLOGUE first: it finds the
// channel's prologue offset from the sequence header's `startchannel` commands, wraps
// `seq_startchannel <channel>, <prologue>` into the blob's first four bytes, patches the prologue's own
// terminating `chan_jump` (or the first poll-loop instruction for the one channel that falls through) to the
// row's script, and decodes the patched copy. All real script bytes except that one control-transfer operand
// are untouched, so the document is the set's own code, not a re-encoding. The prologue's own commands are
// stripped from the resulting document (they are channel init, not the effect). If the context cannot be
// established the decode falls back to the direct wrapper and says so in a `decode:` report line; it never
// guesses silently.
//
// ZELDA64 DECODE CONTEXT (2026-11-30). A Zelda row is what the bank's HANDLER dispatches: the handler owns
// the channel, waits for a request in the sequence IO ports, runs its per-request setup and then `dyncall`s
// the row. That setup is where the channel's stereo weight is stated, and the two games state it on opposite
// sides of the wait loop: OoT's system handler has `panweight 0` BEFORE the loop (0x56FE), MM's AFTER it
// (A4A9). Redirecting the loop's first instruction at the row (the previous behaviour) therefore skipped
// MM's `panweight 0` and left the channel at the mapper's default weight, where the channel's centre pan
// overrides every layer `notepan`: measured on MM `NA_SE_SY_WIN_SCROLL_RIGHT` (layer `notepan 104`, rendered
// as pan 64) and the whole OoT system bank (all pans 64). The Zelda decode now runs the handler TO ITS
// DISPATCH: decode the handler, point its wait-loop back edge past the loop, decode again to find the
// one-byte `dyncall`, overwrite that byte with a channel `jump` to the row (its two overwritten bytes are the
// handler's unreachable post-dispatch loop), and decode. The document keeps the handler's inherited STATE
// commands (`pan`, `panweight`, volume/gain, instrument/font, reverb, `effects`) and drops its flow and
// table/IO plumbing, which describe the handler rather than the effect. If any step cannot be established the
// old prologue redirect is used and the report names why.
//
// The resulting neutral channel is mapped through the same `importN64SequenceOnly`. Because that sequence-only
// mapper has no bank and bakes no program changes (docs/167 §167.5.3), the engine-script decoders then bake
// their own `0xA1 ProgramChange` events from the collected `N64ProgramUseList::sites` +
// `N64BankBuild::modelProgram`, exactly as the full-set import does. 25 of the real 624 SM64 rows select two
// instruments; without the bake every note of those rows would sound the first instrument.
// The bank path uses the set's SM64 `.ctl`/`.tbl` path (plus the AudioTables payload's `gBankSetsData` aux,
// which resolves the channel's `setbank` operand) or, for OoT/MM, the set's Zelda64 soundfont bank model with
// the sequence's own font list; otherwise the result is an empty bank with a NAMED `bank:` report line saying
// which ingredient is absent.
//
// FULL LENGTH. A font SFX row's one-shot gate is derived from the sample's own length (see
// `N64SfxDecodeOptions::gateFontSfxToSampleLength`); an engine-script row's length is the decoded script's own
// end tick, and the decode reports it (`sfx:` lines). A decode never truncates a real sample at the old 48-tick
// default when the sample's length is known.
//
// THE REPORT. Decoding appends its own lines to `N64Import::stats.diagnostics` after the mapper's report:
// `sfx:` lines name the row id, the source handle (font/SFX-list/sample/tuning or soundref block/entry/script
// offset) and the document's timing/velocity defaults; an SM64 engine-script row also reports that it decoded
// in the channel prologue context (or names why the fallback was used); `bank:` lines state whether the bank
// was built (and from what) or why it is empty. The shared sequence-only mapper's two mode lines —
// `bank: EMPTY (sequence-only; ...)` and `program: ... the N64 bank is not built in this increment ...` —
// describe the MAPPER's mode, not this result's, so the decode removes them: with a bank attached the
// `program:` line reports the number of `0xA1 ProgramChange` events baked from the resolved uses
// (docs/167 §167.5.3; the same law the full-set import applies) and, when any, the notes that had no resolved
// program; with an empty bank it becomes the "bank path could not be built (see the bank lines below)"
// sentence. No report line therefore contradicts `hasBank`.
//
// REFUSALS (a named `base::Result` error; nothing half-imported):
//   * the row is the EngineIoUnenumerable class marker        -> UnsupportedValue (it has no document at all)
//   * the set/image is empty                                  -> TooSmall
//   * the set's ABI hint is Unknown                           -> UnsupportedValue (no walker/sample model)
//   * a FontSfxList row whose font/list index/tuning handle does not resolve in this set (no AudioTables, no
//     SoundfontTable, the font blob does not parse, the SFX-list index is past the parsed list) -> CorruptHeader
//     / UnsupportedValue, each naming the handle
//   * an EngineScript row whose ABI/table shape does not match (an SM64 soundref row on a Zelda64 set, an
//     OoT/MM engine-bank row on an SM64 set, a bad sequence-blob index), an offset outside the blob, or a
//     channel script the walker refuses (a branch target outside the stream) ->
//     UnsupportedValue/CorruptHeader/the walker's own code, with the row id and offset in the detail
//   * an EngineScript row whose channel script carries no note (an IO/envelope-only effect: the engine plays
//     silence without a document) -> UnsupportedValue naming the offset
//   * the row decodes but the mapper's model has no note event (e.g. every key suppressed) -> UnsupportedValue
//     (an offered row must decode to a real, non-empty document)
// A shape-(a) bank refusal is NOT a decode refusal (`hasBank == false` + named line) unless
// `N64SfxDecodeOptions::requireBank` asks for it, in which case the row is refused by name instead of degraded.
struct N64SfxDecodeOptions {
  // The options handed to the SAME canonical mapper a song import uses (docs/167 §167.7 rule 2). A one-shot
  // effect states no loop, so its loop fields are left at their defaults and no loop pair is emitted.
  N64ImportOptions import{};
  // The bank builder's options (`N64BankOptions`, n64_bank.h).
  N64BankOptions bank{};
  // Build the row's one-articulation bank. False gives a sequence-only document (`hasBank == false`) with a
  // named report line saying the caller asked for no bank.
  bool buildBank = true;
  // Turn a bank-path failure into a named refusal instead of a degraded value.
  bool requireBank = false;
  // SHAPE (a) DOCUMENT DEFAULTS (the SoundEffect record states neither): the tempo the neutral document
  // states (the ABI's documented default is 120 BPM, docs/166 §4.3), the note velocity (127 = the identity; no
  // per-note velocity exists in a SoundEffect record) and the FALLBACK gate in ticks (48 ticks = one beat on the
  // model's 48-PPQN grid) used when the row's sample length cannot be resolved.
  int defaultTempoBpm = 120;
  int defaultGateTicks = 48;
  int defaultVelocity = 127;
  // SHAPE (a) FULL LENGTH — the user-report fix (2026-11-10). A `SoundEffect` states no timing, so the
  // one-shot's gate is derived from the row sample's own length when the bank path resolves it:
  //     gate = max(defaultGateTicks, ceil(pcmSamples / sourceRateHz * ticksPerSecond) + gateMarginTicks)
  // capped at `maxGateTicks`. The old stated 48-tick default cut 108 of retail OoT's 177 font effects before
  // their sample ended (measured: 48 ticks = 0.5 s at 120 BPM, while 108 samples are longer; the longest is
  // 5.48 s => 529 ticks). False reproduces the old truncating behaviour, which the falsifier test uses.
  bool gateFontSfxToSampleLength = true;
  int gateMarginTicks = 2;   // covers the tick-grid ceiling and the round-off at the sample end
  int maxGateTicks = 32767;
  // SHAPE (b): which Sequence blob is sequence 0 (the SFX program), the same meaning as
  // `N64SfxOptions::sm64SoundPlayerBlobIndex` for SM64 and `N64SfxOptions::zeldaSfxSequenceBlobIndex` for OoT.
  int sm64SoundPlayerBlobIndex = 0;
  int zeldaSfxSequenceBlobIndex = -1;
  // Zelda64 engine-script rows: the channel context the synthetic wrapper starts the row's CHAN script in.
  // The tables hold CHAN-script offsets; the channel index changes only the wrapper's `startchannel` operand,
  // not what the script itself says.
  int zeldaEngineScriptChannel = 0;
};

// DECODE ONE OFFERED SOUND EFFECT INTO THE SAME DOCUMENT TYPE AS A SONG. See the block comment above for the
// per-shape design, the report lines and the complete refusal list. `row` is a row from
// `enumerateN64SoundEffects`/`listN64SoundEffects` for THIS set; a row whose handles do not resolve in the set
// is refused by name rather than decoded against guessed bytes.
[[nodiscard]] Result<N64Import> decodeN64SoundEffect(const N64SetImage& set, const N64SfxRow& row,
                                                     const N64SfxDecodeOptions& options = {});

// THE SFX TAB'S ROWS, from an enumerated catalogue (or straight from a set). The conversion keeps the honest
// row identity: `title = n64SfxRowLabel(row)`, `sourceIndex` = the row's index in `N64SfxCatalogue::rows`
// (what `decodeN64SoundEffect` takes back), `kind = SongKind::SoundEffect` for every row, and the
// EngineIoUnenumerable summary row marked `verified = false` because it does not decode to a document. No id
// is invented here: the rows ARE the enumeration (docs/167 §167.7's zero-fabrication rule).
//
// BY CONTRACT THE MUSIC VECTOR IS EMPTY. The music tab's rows come from the set's Sequence blobs, which is the
// Song List code's job (each blob is one song, docs/167 §167.2.8); duplicating that here would give two
// sources of truth for the same rows. A caller that wants both tabs converts the SFX rows and appends its own
// music rows.
//
// `driverId` is the project's N64 driver id ("n64"); `sourceName` is the set's own provenance name
// (`N64SetImage::sourceName`) when it carries one, else the honest "N64 set" (never an invented game title).
[[nodiscard]] collection::SongCatalog catalogueFromN64SoundEffects(const N64SfxCatalogue& catalogue,
                                                                  std::string sourceName,
                                                                  std::string driverId = "n64");

// The same conversion over a set: enumerate (`N64SfxOptions` as given), then convert. The enumeration's named
// refusal is propagated unchanged; the catalogue itself carries no fabricated rows.
[[nodiscard]] Result<collection::SongCatalog> catalogueN64SoundEffects(const N64SetImage& set,
                                                                      const N64SfxOptions& options = {});

}  // namespace akseq::codec::n64
