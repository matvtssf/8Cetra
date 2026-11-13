# 155 — `.8CT` project file v1: format and acceptance (design)

Date: 2026-11-03. Status: **design for the user-ordered v1; implementation starts after the MIDI phase's packaging
step.** Follows [docs/120](120-universal-hub-project-and-batch-plan.md) §120.4 (pillar C) and
[docs/154](154-neutral-hub-h1-spike.md) (the hub spike that precedes it). The user's decision of 2026-11-03:
**a SoundFont's full bank goes into the project file.**

## 155.1 Scope of v1

A single self-contained file that reopens the editable song exactly as it was, plus everything needed to play and
re-export it without the original container, in this order of fidelity:

1. the **native anchor** — the flattened source image bytes when the document has one (FF7 PSF, SNES image,
   SF2-derived document), so the existing byte-faithful export path keeps working;
2. the **editable model** — `codec::akao::Sequence` (events, per-track end, markers, loop flags), `play::AkaoBank`
   (PSX ADPCM samples + articulations), `config::InstrumentModel` (GM mapping, key-split regions, drum records,
   sample metadata), `edit::NoteVelocities`, and the sequence side tables (`snesEcho`, reverb type, per-document
   driver id, target driver id);
3. the **sound library** — the full embedded SF2 file (all presets, instruments and PCM) when one was imported, so
   the MIDI import's patch matching works on reopen without the original `.sf2`.

Not in v1: undo history, selection/zoom state, batch-queue state, multiple songs per project, audio.

## 155.2 Container

RIFF-shaped, little-endian, 4-byte ASCII chunk ids, 2-byte alignment (SF2's own rule, already implemented in
`sf2_export.cpp`), a JSON manifest first so a reader can be dumb about the rest:

```
RIFF <size> 8CT  (form type: 8CT )
  MANF  JSON manifest, UTF-8, NUL-terminated (id version, chunk table, provenance)
  NIMG  native image bytes + provenance header (0 = none)
  SEQ0  editable sequence (binary event records)
  BANK  AkaoBank (samples + articulations; raw ADPCM bytes)
  IMOD  InstrumentModel (JSON: samples/instruments/regions/drum records)
  NVEL  NoteVelocities entries
  SIDE  side tables (JSON: snesEcho, reverb type, driver ids, marker list if not in SEQ0)
  SF2F  embedded SoundFont bytes, when present (the user's full-bank decision)
  HUB0  neutral hub score JSON (docs/156 H4; written FROM the project's hub document since docs/189 E)
  SPC0  the S-DSP session's source snapshot bytes (docs/189 E: re-derives ARAM/DIR/DSP material on load)
  END  0 bytes (lets a truncation check see a complete file)
```

`HUB0` and `SPC0` were added after this design was written (2026-11-14): both are OPTIONAL chunks, an older reader
ignores an unknown chunk id and a file without them still loads. `HUB0` lets a project's hub document be authoritative
(docs/189 E) and `SPC0` lets a saved S-DSP session re-open with its native engine material and its same-driver SPC
export base instead of refusing "no SPC material" (`project_roundtrip` covers both round trips).

`MANF` carries `chunk_table: [{id, offset, size, crc32}]` (offsets relative to the file start) so a load can
validate a file without trusting chunk order, and a CRC32 mismatch fails the load rather than half-reading. The
manifest also records `native_anchor: true/false` and `source: {driver, container_name, song_index}` — never
invented when unknown.

**Crash safety:** write to `<path>.tmp-<pid>`, fsync/close, then `std::filesystem::rename` over the target. A failed
write never truncates an existing project.

## 155.3 Model serialisation

Two serialisers, both deterministic byte-for-byte for the same model (needed by the round-trip test):

* **SEQ0 (binary)**: `ppqn u16`, `noteCount u32`, `length u32`, `reverbType u8`, `trackCount u16`, then per track
  `endTick u32`, `reachedEnd u8`, `loops u8`, `loopPoint u32`, `loopEndWord u32`, `eventCount u32`, then fixed
  12-byte event records: `tick u32`, `duration u32`, `opcode u8`, `category u8`, `operandBytes u8`, `raw[3]`,
  `operand i32`, `key u8`, `offset u32`. Mnemonics are NOT stored: they are display labels derived from the
  opcode table; an unknown opcode keeps `Category::Unknown` and its raw bytes, which is all the editor needs.
* **IMOD/SIDE/NVEL**: hand-written JSON with a small writer/reader (no third-party JSON in the core), values
  quoted/escaped by one helper. JSON is chosen for the *human-auditable* metadata only; the event stream and the
  PCM stay binary.

`BANK` stores `spuDest`, `sampleOffsetInImage`, `sampleSize`, the sample bytes, per-collection identity, each
articulation's fields (`spuStart/spuLoop/adsr/adsrFields/unityKey/fineTuneCents/drumUnityKey/percussionPan/...`,
the fields the model actually consumes) and `programMap`. The `AkaoBank` API (`collectionForArticulation`,
`articulationCount`) is the round-trip test's oracle, not a second implementation.

## 155.4 Public API

```cpp
namespace akseq::project {

struct Project {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;                       // may be empty (image-less edits keep the source bank id)
  config::InstrumentModel instrumentModel;
  edit::NoteVelocities velocities;            // IT-imported accents survive save/reopen
  std::vector<std::uint8_t> nativeImage;      // empty = image-less document
  std::vector<std::uint8_t> soundFont;        // the full embedded SF2, empty when none
  std::string soundFontName;
  config::SnesEcho snesEcho{};                // side table
  std::string sourceDriver;                   // "" when unknown
  std::string targetDriver;                   // the writer the session was using
  std::string sourceName;                     // display name only
  std::string sourceContainer;                // for the "source container must still exist" warning (docs/120 C3)
  bool nativeAnchor = false;
};

struct SaveReport { std::string path; std::size_t bytes = 0; std::uint32_t chunks = 0; };

[[nodiscard]] std::optional<SaveReport> saveProject(const std::string& path, const Project& project,
                                                    std::string* error = nullptr);
[[nodiscard]] std::optional<Project> loadProject(const std::string& path, std::string* error = nullptr);
}
```

The shell's `Open`/`Save` menu adds the `.8ct` filter; opening a project replaces the session exactly like a decode
does (velocities, instrument model, bank override), and saving is offered even for an unsaved/imported song (that
is the point of the file). `--selftest-project` exercises save→load→save and asserts byte equality; ctest
`tests/project_roundtrip.cpp` does the same on a hand-built model (no fixtures committed).

## 155.5 Acceptance for v1 (before any packaging)

1. Round-trip determinism: `save(P)` → `load` → `save(P')` and `P'` bytes == `P` bytes, with a non-empty bank, a
   non-empty native image, an SF2 payload, velocities and every instrument-model map populated.
2. Every sequence field the editor edits survives (tick/duration/opcode/raw/key/offset, per-track end and loop
   words, markers, reverb type, note count, length).
3. Corrupt/truncated files fail with one sentence and never crash; a CRC mismatch and a missing `END` are both
   rejected; an older/newer `hub_version`-style project `version` is refused rather than guessed.
4. A native-anchor document loads and re-exports byte-identically to the pre-save state through the existing
   export path (the docs/120 C3 promise).
5. The embedded SF2 reloads into the sound-repository path (`sf2::parseSf2Bytes` on the stored bytes) and the MIDI
   modal still shows its library line after reopening.

## 155.6 Follow-ons after v1

Collections (multiple songs per file), the neutral-hub score as a second projection inside the same container
(docs/154), deduplication of shared sample libraries, and the bulk open/export queue (docs/120 H5). Those are
explicitly out of v1; the manifest's chunk table leaves room for them without a file-format break.

## 155.7 Implementation status (2026-11-03)

Core landed: `core/include/akseq/project/project_file.h` + `core/src/project/project_file.cpp`,
`tests/project_roundtrip.cpp` (registered as ctest `project_roundtrip`), with the chunk ids
`MANF/NIMG/SEQ0/BANK/IMOD/NVEL/SIDE/SF2F/END`.

Two implementation decisions that differ from the sketch above, recorded rather than silently changed:

* **All chunks are binary, including the manifest.** The design proposed JSON for MANF/IMOD/SIDE. The core has no
  JSON reader, and a hand-written parser would add a failure surface to the one file that must never corrupt a
  save. v1 therefore writes a fixed binary manifest (version, provenance strings, chunk table with size + CRC32)
  and binary metadata chunks; the chunk table is size-addressed, so a later version can add a JSON chunk beside
  them without a format break. Human audit is served by a future dump tool, not by v1's bytes.
* **The velocity table is reconstructed, not dumped.** `edit::NoteVelocities` has a private entry list and no
  iteration API; the file is written by walking the sequence's note events and asking `get(track, offset)` (only
  non-default velocities are stored), and read back through `set()`. This also validates on load: an entry that
  names a track or offset with no note is a malformed project, not a silent no-op.

The bank's measured animations (PWM pulse, streamed-sample frames, capture summary), the instrument layout, the
program map/names, the drum records and every Sequence side field (SnesEcho, driver pitch slides, expression
decays, diagnostics, markers, timestamp, track bits) are stored. Saving writes `<path>.tmp-0` and renames, so a
failed write cannot truncate an existing file. The round-trip test proves: full-model field survival, byte-
identical re-encode, file save/reopen equality, an image-less project round-trip, and the corrupt cases
(unsupported version, CRC mismatch, truncation, wrong RIFF form).

Still to do for v1: the shell's Open/Save menu wiring and `--selftest-project`, plus the packaging verification;
those need the shared `build-ui` tree's executable, which is currently held by another agent's running dev app.
## 155.8 Shell wiring (2026-11-03, compile-verified; runtime verification pending)

`File > Open Project (.8ct)…` and `File > Save Project As…` are wired in `ui/shell.cpp`:

* **Save** builds `project::Project` from the live session — sequence, the bank override only when a bank was
  replaced (an unmodified image-backed bank is re-found from the native image on reopen, so the file does not
  duplicate it), the editable instrument model, the velocity side table, the native image only when
  `hexSequenceMatchesImage_` is true, and the **full embedded SF2 bytes** kept by `Sf2ImportResult::sourceBytes`.
  Provenance: `sourceDriver`, the session's playback target, display title and source container.
* **Open** adopts a loaded project through the same discipline as the import paths: velocities first (they are
  keyed by event offsets), the sequence, the document state (`hexSequenceMatchesImage_`, `setLoadedDocument`/
  `clearLoadedDocument`), the instrument model, a bank override or a bank found in the native image, a reparsed
  sound library from the embedded SF2, then Playback load/velocity table/undo/views and a status line.
* Eight en+ja keys (`menu.file.openProject`, `menu.file.saveProject`, `io.title.*`, `io.filter.project`,
  `io.project.opened/saved/openFailed/saveFailed`) and their `--ui-strings` list entries.

**Update 2026-11-04 (docs/157):** the `File > Open Project (.8ct)…` entry and its key are gone — opening a
project is the File card's `.8ct` dispatch route (`openProjectAt`), under the consolidated "Open…" menu
entry; `menu.file.saveProject` and the `io.project.*` / `io.filter.project` keys stay. The §155.8 wiring
description above records the shape at the time it landed.

The code compiles clean (`shell.cpp` object built; the only failing build step is the executable link) and the
core round-trip is ctest-green. The link, the runtime open/save check, `--ui-strings` resolution in the shipped
binary and the packaged `dist\8Cetra\8Cetra.exe` verification are outstanding because the shared `build-ui`
executable is held by another agent's running dev app (PID 47328, open since 13:35), which AGENTS §7/§11 forbid
killing. They are the first action of the next round that can reach the tree; the shell write claim is released
in `AGENT_CHECKIN.md` so the other agent can finish its own deferred shell wiring meanwhile.
## 155.9 Additive chunk: HUB0 (2026-11-03, docs/156 H4)

`Project::hubJson` is an OPTIONAL chunk `HUB0` holding the neutral hub score JSON (docs/154 schema v0). The chunk
table is size-addressed, so this is a v1-compatible addition: a file without HUB0 loads unchanged, and a file
with it round-trips byte-for-byte. `hub/project_hub.{h,cpp}` regenerates the payload deterministically from the
project's own model through the PSX/SNES source adapters (no clock in the payload); a source whose adapter needs
import-time analysis a project does not store (MIDI `.mid` analysis, IT module stats) is refused with a one-
sentence reason rather than emitting an incomplete hub score.

**Update:** the shell's Save Project now calls `regenerateProjectHub` and stores the payload (`ui/shell.cpp`,
`onSaveProjectAs`); a source with no adapter leaves the chunk absent rather than faking one. The UI half was
runtime-checked against `akseq-verify.exe` (same objects, second link name) while the canonical exe is held:
`--ui-strings` en+ja 332/332 resolved PASS and all 16 selftests PASS.

**Update 2 (round 28): the whole `.8CT` round-trip now has a headless runtime check.** `--selftest-project`
drives the SAME `sessionProject` / `saveSessionProject` / `loadSessionProject` helpers the File menu uses:
save the loaded song to `scratch/selftest-project.8ct`, reload it, adopt it, compare. Measured against
`akseq-verify.exe`: the session project carried a HUB0 payload of 363,528 bytes, the file was 2,613,060 bytes,
the HUB0 payload and the native anchor image round-tripped byte-for-byte, the source/target drivers and the
track count round-tripped, and the adopted session kept the driver, the tracks and the project path — PASS.
The selftests gate now runs **17** flags (17/17 PASS) and ui-strings remains 332/332 in both locales.
**Update 3 (2026-11-03, packaging verified):** with the blocking dev app closed, the canonical
`build-ui\ui\akseq-qt.exe` linked at 19:11, `tools/package_dist.ps1 -BuildDir build-ui` completed (42 files,
44.0 MB, zip `8Cetra-92ffe15-win64.zip` SHA256 `37859ED2…C21BF`), and the SHIPPED `dist\8Cetra\8Cetra.exe`
(11,820,544 bytes) was verified directly: `--ui-strings` 332/332 resolved PASS in en and ja, all **17**
selftests 17/17 PASS, and the shipped Japanese MIDI-import modal screenshot was inspected. Full ctest was
211/211 on the canonical tree.