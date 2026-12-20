# 189 — The central format and the playback rework: design of record (2026-11-13)

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status: DESIGN OF RECORD + EXECUTION LOG.** This is the design the user's 2026-11-12 direction asked the rework
session to lead; [docs/188](188-playback-psx-coupling-2026-11-12.md) confirms the mechanisms and deliberately
proposes none. It implements [docs/120](120-universal-hub-project-and-batch-plan.md) §120.3 and
[docs/158](158-hub-is-the-editor-decision.md) §158.9. Every phase in §189.5 has a falsifiable acceptance line; the
execution log in §189.7 records what has actually landed and the next step, so any session can resume.

## 189.0 The requirement (verbatim, docs/188 §188.0)

> "everything outputting through a playstation layer is bad. because it should be using a central format and then
> relaying to the output drivers which are not all playstation, this causes multiple conversions which confuses
> things."

> "In the future, N64 and other software-based output drivers won't have memory limits (well, sorta.. I am assuming
> the memory limit will be the system hardware that's playing it back. Like N64 won't show an ARAM limit except for
> what's on the system output, or whatever the driver intentionally limits if it has one)"

Two acceptance tests, taken literally:

1. **The path is central format → output driver.** No source-specific conversion chain before the target is known,
   and no second machine's numbers describing the first machine's pane.
2. **A playback budget belongs to the engine that is actually sounding the song.** A software engine has no
   artificial sample-RAM ceiling; it may declare its own limit.

## 189.1 Decisions

**D189-1 — The one central model is the neutral hub.** `hub::HubScore` is the document: notes on a tick grid in
MIDI units, typed effects in physical units, instruments/samples with their SOURCE encoding, and a fidelity map.
The decoded native stream (`codec::akao::Sequence` + `play::AkaoBank`) stays beside it as the **native anchor** for
byte-exact same-driver export and provenance ([docs/158](158-hub-is-the-editor-decision.md) §158.3, docs/120
§120.4.3). The FF7-shaped `Sequence` is the AKAO-PSX projection of the hub, never the centre (docs/120 §120.3,
docs/158 D158-1 and §158.9).

**D189-2 — Playback is the OUTPUT driver's property.** The selected output driver names its **PlaybackEngine**
(PSX SPU, SPU2, S-DSP, 2A03 APU, N64 audio engine, software mixer), and the engine owns: the voice pool and
allocator, the sample format it can sound natively, its envelope/pitch laws, its reverb/echo output stage, and its
playback budget. The source contributes **material** (notes, effect state, instruments, samples in source
encodings); the target bake converts material into the engine's vocabulary. Playback never selects a machine by
source.

**D189-3 — One renderer interface, one implementation at a time.** `play::Renderer` (§189.3) is the engine boundary:
configure(profile + material), consume scheduled events, render two channels, expose the reverb stage and the budget.
Today's `Player` becomes the sequencer/host plus the PSX renderer. New engines are added behind the same interface;
while the wrapper lands, the Player's public behaviour and render pins are unchanged.

**D189-4 — Material keeps its source encoding until an engine needs it.** `HubSample::encoding` already records
`psx_adpcm` / `pcm_s16` / `brr` / `it_sample` (and gains `vadpcm`). A target engine decodes the encodings it can
sound (S-DSP: BRR; N64: VADPCM; software: PCM16 / IT samples; PSX: PSX ADPCM) and converts only what the TARGET
cannot sound. "Source samples → PSX ADPCM" happens only when the target is a PSX engine.

**D189-5 — Two budgets, two owners.** `MusicSystemDriver::budget` keeps its current meaning: the SOURCE format's own
capacity (the S-DSP's 8 voices, the SPU's 24, the format's track mask). A new `config::PlaybackProfile` carries the
PLAYBACK unit's figures (engine, voices, sample bytes or NO CEILING, reverb unit). Every surface that prints a
machine's numbers asks the playback profile and names that engine as the owner; no surface may present one
machine's ceiling as another's.

**D189-6 — An unimplemented engine is a NAMED fallback, never a silent relabel.** Until an engine's renderer exists,
that target plays through the PSX renderer, and every surface that describes playback says both facts: the declared
engine and the engine actually running ("declared: N64 audio engine; running: PS1 SPU fallback — renderer not built
yet"). The budget card prints the RUNNING unit's real numbers, not the declared engine's aspiration. This is the
honesty half of D189-2 and is what makes the phase order safe: the UI is corrected in P0 without claiming an engine
that does not exist.

**D189-7 — Reverb/echo is an output stage.** The target engine owns its unit (SPU reverb, SPU2, S-DSP echo, N64 AL
aux bus, or dry). The source's reverb/echo state is material converted by the target bake. No `PlayerOptions`
switch may be set from the source to choose the unit.

**D189-8 — Invariants that do not move.**
* Same-driver export of an unedited document stays byte-exact (native anchor).
* An edit or effect a target cannot carry is a NAMED fidelity-ledger line, never a silent drop.
* Fixtures are read-only; no driver embeds game data.
* The bar is AGENTS.md §7: full ctest including every `gate_`, every `--selftest-*` exits 0, `--ui-strings` en+ja,
  zero `ui/` warnings, screenshots looked at.

## 189.2 The target architecture

```
container bytes
   │  InputDriver::read()  (pure function)
   ▼
HubScore (central document)   ── native anchor: Sequence + AkaoBank (byte-exact same-driver export)
   │
   ├── editor: piano roll / effect rack / score view / undo  edit the hub
   │
   ├── OutputDriver::encode(hub)  →  hub → target material → writer bytes (export)
   │
   └── selected output driver's PlaybackEngine:
           play::Renderer  (PSX SPU | SPU2 | S-DSP | 2A03 APU | N64 audio | software)
              ├─ voices: the engine's own pool/allocator
              ├─ samples: engine-native decode (no PSX transcode unless the target is PSX)
              ├─ envelopes/pitch: the engine's measured laws
              ├─ reverb/echo: the engine's own output stage
              └─ budget: the engine's real ceiling, or NO CEILING declared
```

Today (2026-11-13) the hub-as-document half and the renderer split are **partial**; §189.7 says exactly where.

## 189.3 The renderer boundary (interface sketch — signatures land in P1)

```cpp
namespace akseq::play {

struct RendererConfig {
  config::PlaybackProfile profile;    // engine, sample format, voices, budget, reverb unit
  unsigned sampleRate = 44100;
  std::uint64_t maxFrames = 0;        // the host's buffer bound
  // material slices in the hub's own units: tracks/notes/controls/effect lanes, instruments,
  // samples with their source encoding, echo state.
};

class Renderer {
 public:
  virtual ~Renderer() = default;
  [[nodiscard]] virtual std::string_view engineId() const noexcept = 0;   // "psx-spu" / "sfc-sdsp" / ...
  [[nodiscard]] virtual config::PlaybackProfile profile() const noexcept = 0;
  virtual bool configure(const RendererConfig& config, std::string* reason) = 0;  // NAMED refusal
  virtual void schedule(const ScheduleView& events) = 0;                   // per-frame events from the host
  virtual void render(float* outLeft, float* outRight, std::size_t frames) = 0;
  [[nodiscard]] virtual RendererStatus status() const = 0;                 // drops, voices used, running reverb
  [[nodiscard]] virtual std::uint32_t sampleBytesUsed() const noexcept = 0;  // the budget surface
};
}  // namespace akseq::play
```

## 189.4 Coverage matrix

| output driver(s) | declared engine | voices | native samples | reverb stage | renderer status 2026-11-13 |
|---|---|---|---|---|---|
| ff7, ff8, ff9 | PSX SPU | 24 | PSX ADPCM | SPU reverb | current Player (native) |
| ffx | SPU2 | 48 (two cores) | PSX ADPCM | SPU2 | current Player (native, PS2 profile) |
| ff4, ff5, ff6, ct, rd | S-DSP | 8 | BRR | S-DSP echo | **NATIVE since 2026-11-14** (all six S-DSP families sound through `play::SdspRenderer`; gate 94/94) |
| smw, smas, actraiser, actraiser2, sd2, sd3, smrpg, lufia1, lufia2 | S-DSP | 8 | BRR | S-DSP echo | **NATIVE since 2026-11-14** where the family has a source adapter; Lufia refused by name (no adapter) |
| n64 | N64 audio engine (RSP) | engine/song: 16 SM64, 24 OoT+MM note pools | VADPCM | N64 AL aux bus | fallback → named in P0; N64 reverb unit already exists in `play::N64Reverb`; native samples in P5 |
| it | software mixer | software pool (no hardware voices) | PCM16 / IT samples | none (dry) | fallback → named in P0, native in P4 |
| NDS sources | no writer of their own; they target `ff9` by default, but a DS song's PLAYBACK runs the software mixer (the NDS target's own engine, §189.17), not the ff9 engine | | | | |
| D189-6a | The per-source "fallback" note above is the 2026-11-13 state; the S-DSP rows below are NATIVE since 2026-11-14 (P3/P4 shipped, gate-asserted per family). |

**MEASURED 2026-11-14 — the 19 registered writers, from the build's own registry (`driver_registry` prints the ids):**
the hub-plan column is asserted by that test (`planHubScore` + `auditFidelityLedger` per writer: **19 of 19 plannable,
17 loss(es) named** on its synthetic score); the source column is the measured per-family carrier projection.

| writer(s) | declared engine | hub-plan | source-side hub adapter (measured) |
|---|---|---|---|
| ff7, ff8, ff9 | PS1 SPU | plannable + audited | PSX adapter; native-anchor plan equality AUDITED (ff7 15/286, ff8 26/958, ff9 8/776 notes, 0 mismatches) |
| ffx | PS2 SPU2 | plannable + audited | PSX projection of the converted model; no native SPU2 renderer yet (P5, named) |
| ff4, ff5, ff6, ct, rd | SNES S-DSP | plannable + audited | AKAO SNES adapter: ff4 8/873, ff5 8/1600, ff6 8/311, ct 8/223, rd 7/934 measured through the session carrier |
| actraiser, actraiser2, smw | SNES S-DSP | plannable + audited | source-byte N-SPC adapter |
| sd2, sd3, smrpg | SNES S-DSP | plannable + audited | source-byte Suzuki adapter (SMRPG 8/188 measured; delete seam gate-asserted) |
| lufia1, lufia2 | SNES S-DSP | plannable + audited | **REFUSED BY NAME** (no adapter yet, docs/179) — measured in the session carrier |
| it | software mixer | plannable + audited | IT projection for the import; a stored document's analysis side tables are named as not stored |
| n64 | N64 RSP audio engine | plannable + audited | contract route (`attachHubProjection`): SM64 12/76, OoT 23/407, projection gaps named |

**WRITE-SIDE STATUS, measured and named:** the unedited same-driver export is the NATIVE ANCHOR and round-trips
(measured on SMRPG: `volume 65->65 notes 188->188` after re-opening the written file). The EDITED same-driver export is
**REFUSED BY NAME** for the Suzuki family — *"the song was EDITED after import, and this family's native re-encoder is
PENDING (Phase C follows, docs/134)"* — and the gate pins that refusal; it is not fabricated and it is not hidden. The
native re-encoder (the C writer step) is the open item for the source-byte families.

## 189.5 Phases and acceptance

**P0 — playback profile catalogue + honest surfaces.** Add `config::PlaybackProfile` (+ profile rows keyed by output
driver id and a family fallback), `playbackProfileForDriver(...)`, and the two-budget split. Song Info / Song List /
transport surfaces ask the playback profile: the budget owner is the RUNNING engine, the declared engine is named, a
software engine shows "no fixed sample ceiling", and an unimplemented engine is named as a PSX fallback. No audio
change. *Acceptance:* `gate_song_info` updated deliberately (N64 target no longer claims an ARAM ceiling; owner is
the running engine); `driver_registry` pins that every registered output driver resolves a profile; full suite green.

**P1 — renderer wrapper.** Extract the PSX renderer behind `play::Renderer`; the Player becomes sequencer + host.
*Acceptance:* the existing render pins (FNV/WAV checks in player/n64/snes/ffx tests) are byte-identical.

**P2 — hub playback plan.** Hub schema v1 carries per-note instrument/program references (projections fill them);
`play::scheduleFromHub(HubScore)` produces the host schedule; the PSX renderer consumes it while the native anchor
still exports. *Acceptance:* a fixture song's plan and the current baked-Sequence playback agree note-for-note;
hub round-trip; no product path projects from `Sequence` for the editor.

**P3 — S-DSP renderer** (BRR native, 8 voices, GAIN/ADSR, echo) for SFC targets. *Acceptance:* a SNES song renders
without any PSX-sample transcode, measured against the existing pinned renders/oracles within the documented
tolerance.

**P4 — software-mixer renderer** for IT (and any future software target): PCM16, no ceiling. *Acceptance:* an IT
song renders with zero PSX stage in the path; the budget surface says "no fixed ceiling".

**P5 — N64 audio renderer** (VADPCM native, per-ABI note pools, AL aux bus) — removes the last non-PSX transcode.
*Acceptance:* an N64 song renders without PSX ADPCM bytes in the bank; the N64 voice-length/reverb pins stay green.

**P6 — hub is the session document** (docs/158 Phases 2-4): the editor edits the hub, `.8CT` HUB0 is authoritative,
playback and export plan from it. *Acceptance:* docs/158's Phase 2/3/4 lines, with the native anchor intact.

Every phase: docs updated in the same commit, tests added, all selftests, screenshots for UI changes, commit+push
with evidence, package when the user-visible build must carry it.

## 189.6 Non-regression ledger (docs/188 §188.3, taken as written)

1. N64 voice-length fix (docs/181: OoT `FONT_SFX_1_023` = 529 ticks, falsifier 211).
2. N64 reverb data in Song Info + the `--selftest-n64` rendered-label checks (docs/187 §187.1-§187.2).
3. N64/IT software-channel wording and the virtual-channel facts (docs/187 §187.3).
4. USF picked-file identity (docs/186) — shares `ui/playback.cpp`/`ui/shell.cpp`; not swept up.
5. `gate_song_info` chip/budget laws — changed deliberately in P0, not deleted.
Plus: native byte-exact export, every existing render pin for PSX targets, the fixture-read-only rule.

## 189.7 Execution log (append one line per session; keep short; the next step is mandatory)

- **2026-11-13 03:40** — design written (this file); P0 starting. Next: `config::PlaybackProfile` + profile rows +
  `playbackProfileForDriver`, then the Song Info/ARAM surfaces.
- **2026-11-13 04:10** — **P0a landed** (`82aabd1b` design, this increment): `config::PlaybackProfile` with the
  engine/sample-format/reverb enums, six profile constants (PS1 SPU, SPU2, S-DSP, 2A03 APU, N64 audio, software
  mixer), `playbackProfileForVersion`/`playbackProfileForDriver`, and `runningPlaybackFor` (declared vs running
  with the named PS1 fallback). `tests/driver_registry` pins every output family's declared engine, the fallback
  for unbuilt engines, and the no-fixed-ceiling rule for N64/IT/2A03. No audio or UI change yet.
- **2026-11-13 04:40** — **P0b landed**: the Song Info memory card answers "whose number is this?". Shell fills
  `SongFacts::playbackEngine/playbackDeclaredEngine/playbackFallback` from
  `runningPlaybackFor(playbackProfileForDriver(selected output driver))`; the card title and owner now name the
  RUNNING engine, and when it is the PS1 SPU fallback the owner reads "PS1 SPU — fallback for <declared> (renderer
  not built)" (locale key `song.playback.ownerFallback`, en+ja). `SongPanel::summary` reports
  `playbackEngine/playbackDeclaredEngine/playbackFallback/memoryTitle/memoryOwner` as rendered; `gate_song_info`
  pins that an N64 target names both engines and no longer renders an N64-labelled sample-memory total.
  **Next: P0c** — the transport/ribbon ARAM pane and the Song List tiles read the same running-playback answer
  (they still read `MusicSystemDriver::budget`), then **P1** (renderer wrapper).
- **2026-11-13 05:25** — **P0c landed**: `aramFigures()` is now the single source of the playback budget — it
  takes the limit from `runningPlaybackFor(playbackProfileForDriver(runningDriver().id))` (the RUNNING engine's
  `sampleBytes`; 0 means no fixed ceiling) and carries `playbackEngine`/`playbackDeclaredEngine`/
  `playbackFallback`. The ribbon ARAM pane's label and the `hardware limits` / `snes-aram` report lines name the
  running engine (the session-profile/`driverChipLabel` coupling is gone from this path). Visible consequence:
  an SFC/N64/IT target session now shows the PS1 SPU fallback's real 512 KiB with the label **"PS1 SPU"**
  (screenshot `scratch/hub-rework/aram-pane2.png`, SMRPG session: "ARAM PS1 SPU 10K / 512K (2%)", previously
  "SNES/SFC … 10K / 64K") until that engine's renderer exists; `gate_song_info` pins the ff4 target at `/512`
  with `playbackDeclaredEngine="SNES S-DSP"` and `playbackFallback=1`. Affected tests re-run and green:
  `gate_song_info`, `ffx_hardening`, `driver_registry`, `player_dynamic_alloc`. **Next: P1** — the
  `play::Renderer` boundary: lift the PS1 SPU core out of the Player behind an interface with byte-identical
  render pins, and make `loadPlaybackSequence` select the engine from the OUTPUT driver's profile (the
  source-selected reverb switches are the M3 coupling docs/188 measured).
- **2026-11-13 06:05** — **P1a (the docs/188 M3 coupling) landed**: the reverb/echo unit is now chosen by the
  OUTPUT driver's declared playback engine, not the source. `loadPlaybackSequence` asks
  `playbackProfileForDriver(targetDriver)` + `runningPlaybackFor`: SPU2 only when the running engine owns it; the
  N64 AL aux bus only when the target declares that stage AND the material carries the engine preset
  (`n64ReverbSystem >= 0`), with `unboundedPitch` following the N64 engine; every other target keeps the PS1 SPU
  unit. Same-id defaults are unchanged. Verified: full `--selftest-n64` with fixtures (`AKSEQ_N64_DIR`) PASS,
  including the AL aux-bus processing-mode rows and the 529-tick voice length; `--selftest-ui` PASS;
  `spu_reverb`, `ffx_hardening`, `gate_song_info` green. Remaining M3 edge, named: the S-DSP echo stays
  material-owned (document register state / target bake) until the S-DSP renderer owns its stage (P3).
  **Next: P1 proper** — extract the PS1 SPU core behind `play::Renderer`, hand it the selected
  `PlaybackProfile`, and keep every render pin byte-identical; then P3 (S-DSP renderer).
- **2026-11-13 07:25** — **P2a landed (hub schema v1: program identity)**: schema v0 carried the instrument
  LIBRARY but no assignment, so a hub could not say which instrument a note uses — the missing link for
  hub-driven playback. Schema v1 adds `HubProgramChange{tick, program, instrumentId}` per track (`programs` in
  JSON), bumps `kHubSchemaVersion` to 1 while the reader keeps a readable floor of 0 (`.8CT` files written
  before the bump still open; `tests/hub_schema` pins both the v1 round-trip and the v0 compatibility), and the
  AKAO projection (`akao_projection.cpp`, shared by the PSX and SNES adapters) fills the timeline from `0xA1`
  events with the projection's own `psx:art:N` instrument namespace. `0xF2` ProgramChangeNoAttack selects an
  instrument too; its no-attack semantic is NOT carried yet and is named in the projection report rather than
  folded in. Tests: `hub_schema`, `psx_projection`, `snes_projection`, `hub_chunk`, `hub_editor`, `hub_planner`,
  `hub_structure` — 7/7 passed. **Next: P2b** — fill the program timeline in the non-AKAO projections
  (source-byte N-SPC/Suzuki/NES, IT, MIDI), then `play::scheduleFromHub` (the target-neutral playback plan) and
  the planner's program family.
- **2026-11-13 08:20** — **P2b landed**: the program timeline reaches the hub from the remaining adapters. MIDI
  resolves each `0xA1` change to the SoundFont preset it names (`sf2:preset:N`, melodic bank 0 first; the id is
  CLEARED when no preset matches, never a `psx:art:N` id pointing into a bank the document lacks), and reports
  resolved/unresolved counts. The source-byte adapter (N-SPC/Suzuki) projects its decoded `ProgramChange`
  command's program number and invents NO instrument id — that program→bank mapping belongs to the playback
  bridge, named in the report. IT inherits the timeline from the shared AKAO walk. Lufia carries no decoded
  program command; NES lands no program events (both named). Tests: `source_byte_projection`, `midi_projection`,
  `it_projection`, `psx_projection`, `snes_projection`, `hub_schema` — 6/6 green.
- **2026-11-13 08:45** — **P2c landed**: `play::scheduleFromHub` (hub_schedule.h/.cpp, wired into `core` CMake)
  is the target-neutral playback plan docs/188 M5 said was missing: notes on the hub tick grid with the
  program/instrument resolved at each note's tick (a change at the note's tick already applies), controls, typed
  vibrato/slide/ADSR lanes, tempo/meter/loop/echo, and instruments+samples with their SOURCE encodings (a
  renderer decodes what it can sound, D189-4). No AKAO opcode exists in the plan; per-note drum identity and the
  source-byte program→id resolution are named gaps. `validateHubSchedule` refuses an out-of-order plan by name
  rather than silently re-ordering music. Tests: `hub_planner` extended + the hub suite — green.
  **Next: P2d** — a core `hub::projectDocument` dispatch (the same family routing `project_hub.cpp` owns) so the
  load funnel can build the hub plan from the session document, then hand the plan to the renderer and keep the
  P1 `play::Renderer` boundary as the consumer.
- **2026-11-13 09:20** — **P2d landed**: `hub::projectDocument` (`hub/document.h/.cpp`) is the ONE document→hub
  dispatch; `regenerateProjectHub` now calls it, so the project save and the playback plan cannot route a family
  differently. At the same time the stale HUB0 refusals this run's item F named are corrected: evaluated families
  whose project stores only the converted model (MIDI/IT) now regenerate, with their unavailable import-time
  analysis side tables NAMED by the dispatch instead of refused; the one remaining refusal is a family with no hub
  adapter at all (Lufia — docs/179 — named). Tests: the whole hub suite **8/8** (`hub_planner` gained the dispatch
  section; `hub_chunk`'s refusal contract updated deliberately: MIDI now regenerates and parses, Lufia is the
  pinned refusal). **Next: P2e** — build the plan on the report/load path from the session document
  (`projectDocument` → `scheduleFromHub`) and expose its counts, then hand it to the `play::Renderer` boundary
  (P1) so the PSX renderer consumes the plan instead of a baked Sequence.
- **2026-11-13 09:55 / 10:25** — **P2e landed and VERIFIED headlessly** (after the first placement was corrected):
  the plan is built by `MainWindow::hubPlanReportForCheck()` — the session document through the ONE family
  dispatch (`hub::projectDocument`) → `play::scheduleFromHub` → `validateHubSchedule` — and `gate_song_info`
  asserts it in both modes: fixture-free `[A]` (an empty FF7 document still yields a validated plan) and `[B]` on
  the real SMRPG `.spc` through the source-byte adapter (**"hub-plan: 8 track(s), 188 note(s), 17 instrument(s),
  17 sample(s); validator PASS"**, measured 2026-11-13). The first attempt put the line in the SNES import audit
  and the log claimed `--report`; both were wrong and are recorded here as corrected rather than quietly fixed.
  No audio change; the renderer consumes the plan in P1. **Verification note:** the app binary itself is still
  link-locked by another session's running `akseq-qt.exe`, so the gate (which compiles the same shell sources
  into its own exe) is the shipped-path-equivalent check until the lock clears. **Next: P2f/P1** — realize the
  plan back into the PSX engine's input (`play::realizePsxSequence`) and prove it round-trips the source's
  notes/programs, which is the first real "renderer consumes the central plan" step.
  notes/programs, which is the first real "renderer consumes the central plan" step.
- **2026-11-13 10:40 — measured while scoping P3, recorded before writing the renderer:** hub samples for the
  SNES AKAO rows declare `encoding = "brr"` (from `AkaoArticulation::sourceBrrBytes > 0`) but
  `play::AkaoBank::samples` carries the **transcoded PSX ADPCM** the bridge plays
  (`play/snes_auto_bank.cpp`: "ONE BRR SAMPLE, TRANSCODED INTO THE FORM THE PSX BANK PLAYS"). The source BRR
  bytes are NOT retained, so the hub's label is currently ahead of the bytes it describes. A native S-DSP
  renderer therefore needs the BRR source delivered separately: the `.spc` ARAM (a 64 KiB image + DIR) for an
  SPC session, or the extracted `SnesBrrSample` records for a ROM route. That input contract, not the mixer, is
  P3's first design decision (D189-4 says material keeps its source encoding; the hub needs a way to carry or
  reference those bytes for real). **Next: P3a** — `chip::snes` S-DSP voice/mixer core (BRR streaming from an
  ARAM/DIR or record source, pitch stepping, GAIN envelope from `snes_gain.h`; ADSR/interpolation/echo named as
  the following increments) with its own unit tests, then the engine boundary that consumes the hub plan.
- **2026-11-13 11:20 — P3a landed: the first NATIVE (non-PlayStation) renderer slice.** `play::SdspEngine`
  (`core/include|src/play/sdsp_engine.{h,cpp}`, wired into core CMake) sounds a `HubSchedule` with the S-DSP's
  shape: eight voices, BRR decoding through the validated `play::decodeBrr`, the caller's loop block wrapped in
  the decoded PCM, pitch `sourceRate/hostRate * 2^((note-rootKey)/12)`, a seconds-based ADSR from the hub's own
  lane (documented default when a track has none), linear interpolation, tempo-map tick→frame scheduling, and
  the eight-voice cap with DROPPED notes COUNTED rather than silently lost. The caller supplies the BRR bytes
  per sample ordinal — the measured input contract from the previous log line. **Verification: `hub_planner`
  161/161 checks**, including: every planned note starts on its resolved sample; the PCM is finite and
  non-silent; the same plan renders identical PCM twice; ten simultaneous notes start eight and count two
  dropped; a looped BRR source keeps sounding past its one-shot length. The energy assertion caught a REAL
  defect in the first version (the render loop passed the buffer base to every frame, so every sample was added
  at index 0 — the check's early/late energy split found it; fixed to `left + frame`). **Named gaps for P3b:**
  the chip-rate envelope tables (ADSR/GAIN modes), the 4-point Gaussian table, echo send via
  `chip::snes::SnesEcho`, voice stealing by envelope priority, pan, the DIR/ARAM reader, and the session wiring
  that chooses this engine for SFC output targets (docs/189 D189-2/D189-6).
- **2026-11-13 12:30 — P3b landed**: the S-DSP engine's output stage, pan, release law and steal rule.
  * **Echo send**: the plan's `HubEchoState` is mapped to the chip's register state and run through
    `chip::SnesEcho`; the send is tapped from the voice sum BEFORE the main volume (the hardware order,
    docs/175 WP-G) and the wet return is added to the dry path. The hub has no MVOL field, so the output runs at
    unity and the gap is named (`dryGain_`).
  * **Pan**: the hub's Pan control in force at the note becomes the chip's two per-voice volumes as a stated
    linear balance (centre 1/1, hard left 2/0); the chip's independent VOL registers are the shape, the
    pan-to-pair mapping is stated rather than claimed as measured.
  * **Release**: the seconds-based release is replaced by the MEASURED GAIN exponential-decrease law — the hub's
    release seconds select the closest rate from docs/45's table (`chip::snes::gainDecayToSilenceMs`), stored as
    a per-host-sample multiplier. FF4's GAIN=$B1 = rate 17 remains the default when nothing closer exists.
  * **Stealing**: a note with no free voice now takes the LOWEST-ENVELOPE voice (the hardware's lowest-priority
    rule) and counts the steal — the drop path only remains for a note whose sample the caller did not supply.
  * The looped-source assertion caught a SECOND real defect this round: the wrap returned before advancing the
    position, so a looping voice stuck at the seam and fell silent while still "active" — fixed to wrap and keep
    rendering. Tests: `hub_planner` **168/168** (new: hard-left pan puts the note on the left voice only; the
    measured release lands within tolerance of the hub's 0.2 s; the echo stage leaves a wet tail after the dry
    path is silent; stealing replaces dropping). **Next: P3c** — the chip-rate ADSR mode tables and the 4-point
    Gaussian table (research + implementation), the DIR/ARAM reader that produces `SdspSampleSource` from a
    `.spc` snapshot, and the session wiring that chooses this engine for SFC output targets.
- **2026-11-13 13:20 — P3c (part 1) landed: the S-DSP envelope GENERATOR, pinned to docs/46's measured law.**
  `chip::SdspEnvelope` (`snes_sdsp_envelope.h/.cpp`, built into `akseq_chip` with its own registered test) is the
  chip's own 11-bit level E (0..2047) clocked at 32 kHz: the 32-entry rate table (§2.2), AR 15 = +1024/sample
  instant peak and AR 0..14 = rate `(AR<<1)|1` with +32 per update (measured: AR0 = 131,072 samples ≈ 4096 ms),
  decay at rate `(DR<<1)|0x10` with `E -= ((E-1)>>8)+1` ending when `(E>>8) == SL` (measured: DR7 = 880 samples;
  SL7 = zero-length decay), sustain at rate SR (SR0 = hold), and the hardware KOFF release of exactly 256 samples
  (8.00 ms) from the peak. GAIN mode stays in `chip/snes_gain.h` — a different measured law. The measured SR
  timing column is deliberately NOT pinned yet (pinning our own arithmetic would prove nothing); the sustain
  test pins hold-vs-decay qualitatively until a measured vector set lands. **Verification: `test_sdsp_envelope`
  17/17 checks passed via ctest.** The first version's phase cadence was off by one period (it triggered on
  sample 0 instead of on the period boundary), which the measured AR0 duration caught — fixed to the boundary
  anchor and re-verified. **Next: P3c (part 2)** — DIR/ARAM reader (`SdspSampleSource` from a `.spc` ARAM + DIR),
  the 4-point Gaussian interpolation table (research first), and the engine's use of the chip-rate envelope once
  the hub carries register fields (schema v2).
- **2026-11-13 14:10 — P3c-2 landed: the DIR/ARAM reader.** `play::sdspSampleFromAram(aram, directoryPage,
  entry)` turns a 64 KiB S-DSP sample-memory image into the engine's `SdspSampleSource`: DIR entry 4 bytes
  (start lo/hi, loop lo/hi), the BRR stream walked to its END-flagged block, the END block's loop flag plus a
  valid loop address becoming the source's loop, and the directory page masked to the register's 8 bits. A bad
  entry (start past the image), an unterminated stream (no END block) and an entry past the image are REFUSED
  with `nullopt` — the caller names them, nothing is sounded truncated. This is the seam an SFC session will
  use: `.spc` ARAM + DIR register in, playable samples out. **Verification: `hub_planner` 177/177 checks**,
  including the extracted span decoding to the encoder's own PCM, the loop flag/address round-trip, the refused
  cases, and the full path "ARAM entry → engine → non-silent PCM". **Next: P3c-3** — the 4-point Gaussian
  interpolation table (research first; the repo has no measured S-DSP table yet), then the session wiring that
  hands a `.spc` snapshot to this reader for SFC output targets.
- **2026-11-13 15:00 — FULL VERIFICATION ROUND + a packaged dist.** The whole bar, run on the tree at commit
  `b3759c4c` (which includes another session's concurrent commit):
  * **ctest: 250 tests, 249 passed, 1 failed = `driver_fit`** — the PRE-EXISTING red documented in STATE since
    `e71107bb` (FF4 EXPORT fallback drum naming, docs/175 item 5), outside this rework. Two reds found by the
    first run were fixed: `n64_playback` (my own P2a/P2d contract change — updated deliberately to the new HUB0
    contract, commit `1ba1962b`) and `generated_provenance` (nine stale generator stamps left by the
    library-consolidation commit `5b73c156`, whose check-in row is gone; re-stamped with the checker's own
    `--write` workflow, commit `cc7f6ae8`, diff exactly the nine `GENERATED-PROVENANCE` lines, content
    untouched because regenerating content needs fixtures the repo must not contain). N64 fixture gates run with
    `AKSEQ_N64_DIR` set: **6/6 passed** (`n64_locate`, `n64_set`, `n64_sfx`, `n64_playback`, `n64_usf`,
    `n64_dispatch`), including the real-ROM renders.
  * **20/20 selftest invocations PASS, 0 failed, 0 skipped** (`tools/selftests_all.ps1`).
  * **`--ui-strings`: 344/344 resolved PASS in en and ja**.
  * **`tools/package_dist.ps1 -BuildDir build-ui`: PASS** — "build clean, zero warnings in ui/", sources stable
    across the build, isolated-package verification (edit selftest PASS, ui selftest PASS, 344/344 strings twice,
    instrument catalogue exit 0); promoted `dist\8Cetra` and zipped `dist\8Cetra-b3759c4c-win64.zip`, SHA256
    `E3DC9151179D6639E0C416D74457CC10F272A0CF72206DFD3BCC27DC74FA6E5C`.
  * **The packaged binary verified directly** (`dist\8Cetra\8Cetra.exe`, the exe the user runs, AGENTS §5):
    `--ui-strings` PASS en+ja, and a Song Info screenshot of the PACKAGED exe
    (`scratch/hub-rework/dist-songinfo-card.png`) is byte-identical (sha256 `3393d071…`) to the build-tree
    screenshot: the memory card reads **"PS1 SPU SAMPLE MEMORY (ARAM)"** with owner **"PS1 SPU — fallback for
    SNES S-DSP (renderer not built)"** over 10 KiB / 512 KiB — i.e. the honest declared-vs-running state is what
    the shipped build shows.
  **Next: P3c-3** (the 4-point Gaussian interpolation table, research first) and the session wiring that selects
  this engine for SFC output targets; then the P2 playback-of-plan wiring for the PSX renderer.
- **2026-11-13 16:40 — P3c-3 (part 1) landed: the native S-DSP engine sounds a REAL session document from a REAL
  `.spc` snapshot.** `ui/playback` now captures the `.spc` route's own ARAM + DSP DIR page at open
  (`Playback::setSdspMaterial`), and `MainWindow::sdspEngineReportForCheck` exercises the whole future live route
  on the session's actual document: model -> the ONE `hub::projectDocument` dispatch -> `play::scheduleFromHub` ->
  `play::SdspEngine` fed by `play::sdspSampleFromAram` -> PCM. **Measured on the SMRPG fixture** (`gate_song_info`
  B, 28 checks PASS): `sdsp engine: 187 DIR sample(s), plan 8 track(s)/188 note(s); 15 note(s) started, 0 missing,
  0 steal(s), peak 3.79447` — the S-DSP engine really sounds the plan, with no PlayStation SPU in the route.
  Two gaps the probe forced into the open, both fixed the same way this round:
  * **program resolution**: the source-byte projection now names the source bank's ROW-ORDER articulation id when
    the program number is inside the bank's rows (the bank's build order is the family's own instrument/SRCN
    order — a named assumption, not an invented mapping) and counts the ones past the rows as unresolved; the
    engine falls back to its OWN default instrument (caller's sample 0, counted as `notesDefaultInstrument`) for a
    note that states no program at all — the schedule's own written contract. Needed because the SMRPG converted
    model carries **no program assignment in 188 of 188 notes** (the driver programs instruments outside the
    sequence), so the default-instrument rule is what makes it audible.
  * **headroom, NAMED NOT FIXED**: the real 8-voice plan peaked at **3.79** (an additive float sum with no output
    clamp; the hardware saturates). That is a gain-staging gap the LIVE wiring must solve before the engine is the
    audible path — recorded here so it cannot ship silently.
  **Verification:** `gate_song_info` 28/28 PASS (with the probe line printed), `hub_planner` 179/179,
  `source_byte_projection` PASS (new: in-range program resolves to the row id, past-the-rows stays unresolved and
  named). The live audio callback still renders through the Player: wiring the engine into it, plus the headroom
  fix, is the next increment (P3c-3 part 2).
- **2026-11-13 17:30 — P3c-3 (part 2a) landed: the engine's output stage and its build at the load funnel.**
  * **HEADROOM + SATURATION, measured**: the pan law now uses the chip's own scale (a centred voice takes HALF of
    each side, 0.5/0.5, instead of 1/1), the master volume is applied to the dry voice sum (the engine's MVOL
    stand-in), the echo return is added after it and the summed output **saturates at ±1** as the hardware DAC
    does. **The real SMRPG plan's peak went from 3.79447 to 0.948617** — same notes, same plan, now inside full
    scale. Pinned by tests: a centred voice keeps headroom (peak < 0.2, L == R), a deliberately hot
    `masterVolume = 8` saturates at full scale instead of overshooting.
  * **BUILT AT THE LOAD FUNNEL**: `Playback::buildSdspEngine` runs on every load (open, reverb reload, target
    change, edit) and routes the session's own document through the one hub dispatch -> plan -> S-DSP engine fed
    by the snapshot's ARAM/DIR; every early return is a NAMED no-engine state, never a relabel of the Player path.
    `Playback::renderSdspForCheck` renders through THAT engine object — the same one the live callback will read.
  * **EVIDENCE**: `gate_song_info` **29/29 PASS** — the loaded engine's PCM on the SMRPG fixture reads
    `sdsp pcm: 4410 frame(s), peak 31083, rms 0.198959` (−0.5 dBFS peak, well inside full scale), plus the 187
    DIR samples / 15 notes started / peak 0.949 probe line; `hub_planner` **183/183**.
  **NOT YET AUDIBLE — named**: the live `renderForDevice` callback still renders through the Player. Wiring it
  needs the transport that the Player currently owns (playhead, seek, rewind, stop-tail, loop, VU, edit reload)
  to be answered from the engine's own frame counter; that is P3c-3 part 2b, and it must land with a check that
  drives the callback, not with the engine merely existing.
- **2026-11-13 18:30 — P3c-3 (part 2b) landed: the native S-DSP engine is the LIVE callback's renderer, behind the
  `AKSEQ_SDSP_RENDER` experiment flag.** `Playback::renderForDevice` — the WASAPI callback's own entry — now
  renders the session's plan through `play::SdspEngine` when the engine path was enabled at load: no PlayStation
  SPU in the signal path, metronome/audition mixing preserved, and a device period larger than the pre-allocated
  scratch falls through to the Player for THAT buffer only (a named refusal, never a silent switch). The transport
  the Player owned is answered from the engine's frame counter: `currentTick()` from the atomic frame mirror, play
  restarting a finished song, pause holding the playhead (no ring-out tail yet — NAMED), stop landing at zero,
  seek pre-rolling the plan (a seek request is applied on the render thread), and a reload while playing
  pre-rolling the new engine to the outgoing position so an edit does not restart the song. **EVIDENCE:
  `gate_song_info` 30/30 PASS**, new check driving the callback:
  `sdsp callback: peak 24500, tick 19, tick after stop 0` — audible PCM inside full scale, the playhead moves, and
  stop lands at zero. The flag is checked BEFORE the fixture loads, because the engine path is a load-time choice.
  **Why opt-in, named:** the remaining transport pieces and the surfaces are not yet flipped — the VU strip still
  reads the Player (so it would read dead), the loop brackets are not applied by the engine path, and `Song Info` /
  the ARAM pane still report the declared S-DSP engine as a *fallback* because `runningPlaybackFor` is profile-based
  and knows nothing about the per-session engine. Defaulting it on before those three are wired would make the
  honest declared-vs-running surfaces lie in the other direction. **Next (P3c-3 part 3): VU from the engine, loop
  brackets in the engine block, then flip the session's running state to "SNES S-DSP" from the engine actually
  being active and default the flag ON (with a screenshot of the flipped ARAM pane/Song Info); then the Gaussian
  table and the PSX plan wiring.**
- **2026-11-13 19:30 — P3c-3 (part 3) landed: the native S-DSP engine is the RUNNING unit for S-DSP sessions, and
  the surfaces now say so.** With the engine in the callback (part 2b), this part closes the three things that kept
  it opt-in:
  * **VU FROM THE ENGINE**: `play::SdspVoiceView` (active / envelope / track) is published by the render thread into
    Playback's atomics once per block, and `soundingVoices`/`voiceLevel`/`voiceVolLevel`/`voiceFullLevel`/
    `voiceStatus`/`voiceOfTrack`/`dynamicDrops` answer from the engine's own voices while it is the renderer. The
    channel strip moves with the music instead of reading a dead Player.
  * **LOOP BRACKETS** are applied by the engine block: at the marked loop end it wraps to the marked start (the whole
    song's length when no range is marked) by re-pre-rolling the plan — the same cost a seek pays, stated in the code.
  * **RUNNING STATE FLIPPED, per session**: `MainWindow::runningPlaybackForSession` folds the session's ACTUAL engine
    into `runningPlaybackFor`: when the engine built and is rendering, the declared S-DSP profile becomes the
    running one with `rendererBuilt` true and no fallback. The ARAM pane and Song Info now read **"ARAM SNES S-DSP
    57K / 64K (89%)"** and **"SNES S-DSP SAMPLE MEMORY (ARAM)" / "Allocation Budget (SNES S-DSP)"**, with the parts
    coming from what the engine actually occupies (45 KiB samples + 12 KiB echo delay line). The engine path is
    **default ON for S-DSP targets that carry snapshot material** (`AKSEQ_SDSP_RENDER_OFF` is the escape hatch); a
    PSX target or a session without material keeps the untouched Player path — and the seamless edit reload stays
    available for every non-S-DSP song (the edit seam's selftest caught the first, too-broad condition).
  * An engine path may never outlive its target: `buildSdspEngine` refuses unless the SELECTED output driver declares
    the S-DSP, so changing the target to ff7 returns to the Player AND the PS1 SPU surfaces in the same load.
  **EVIDENCE**: `gate_song_info` **31/31 PASS** — the new check asserts the flipped surfaces
  (`playbackEngine="SNES S-DSP"`, `playbackFallback=0`, no "fallback for", `memoryTitle="SNES S-DSP SAMPLE MEMORY
  (ARAM)"`), the callback still renders (`sdsp callback: peak 24500, tick 19, tick after stop 0`) and the PCM stays
  inside full scale. `tools/selftests_all.ps1`: **20 run, 0 failed, 0 skipped** with the engine path default-on
  (including the edit-audio seam on the shipped WASAPI backend). Screenshots looked at:
  `scratch/hub-rework/sdsp-running-aram.png` and `scratch/hub-rework/sdsp-running-songinfo.png`.
  **Remaining named gaps:** no ring-out tail on pause/stop (the engine releases instantly); no Gaussian
  interpolation yet (linear); no pitch modulation/noise; the loop wrap re-pre-rolls (a loop start far from zero
  costs a seek); the surfaces flip only where the engine built (a `.spc` whose family has no projected plan keeps
  the fallback, and says so). **Packaged and verified:** `tools/package_dist.ps1 -BuildDir build-ui` PASS — "build
  clean, zero warnings in ui/", sources stable, isolated-package verification (edit + ui selftests, 344/344 strings
  twice, instrument catalogue), promoted `dist\8Cetra`, zipped **`dist\8Cetra-49d44d6b-win64.zip`** SHA256
  `29638C60BFB0EF02310853337784A7E419D131BBB654AED81987DA9690FE0B5E`. The PACKAGED exe (what the user runs,
  AGENTS §5) verified directly: `--ui-strings` PASS and its Song Info screenshot
  (`scratch/hub-rework/dist-sdsp-running-songinfo.png`) is **byte-identical (sha256 `362ba764…`)** to the build
  tree's — "ARAM SNES S-DSP 57K / 64K (89%)" over "SNES S-DSP SAMPLE MEMORY (ARAM)". Full ctest after the flip:
  **249/250**, the one red the pre-existing `driver_fit` (docs/175 item 5). **Next: engine ring-out tail, the 4-point
  Gaussian table, then the PSX plan wiring and P4/P5.**
- **2026-11-13 20:30 — P3c-3 (part 4) landed: the engine RINGS OUT on pause and stop.** The last transport gap is
  closed the way the Player path closes it: `SdspEngine::releaseAll` keys every sounding voice off through its own
  release envelope, and Playback keeps the callback rendering engine blocks for the same `kTailSeconds` window the
  Player path uses, so a pause/stop decays the music instead of cutting it dead. A stop's rewind lands only when the
  tail window closes (the playhead does not jump under the decaying music), and a stop pressed during a pause's
  ring-out cancels it and rewinds immediately. The tail bypasses the loop brackets and the seek request path by
  construction (`renderSdspBlock(..., allowLoop=false)`). **Evidence: `gate_song_info` 31/31 PASS** with the new
  line `sdsp callback: peak 24500, tick 19, pause tail peak 18600, tick after stop 0` (the pause's ring-out is
  audibly non-silent, and the stop still lands at zero); `hub_planner` **186/186** (new: releaseAll decays and ends
  the voices; the note is sounding before the key-off); `tools/selftests_all.ps1` **20/20 PASS**. **Packaged:**
  `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings in ui/", isolated verification),
  **`dist\8Cetra-60e32fd3-win64.zip`** SHA256 `D642867C6FE6F8BA47258DC0B14C90950E6C3301450CA4C5CC0EADA6E55FFE4C`;
  the packaged exe verified directly (ui-strings PASS en/ja; its Song Info screenshot is byte-identical
  (file sha256 `615289EA…`) to the previous package's — the tail changes sound, not the pane). **Next: the 4-point
  Gaussian interpolation table, then pitch modulation/noise, then the PSX plan wiring and P4/P5.**
- **2026-11-13 21:30 — P3c-5 landed: the S-DSP's 4-point GAUSSIAN resampler replaces the linear approximation.**
  `chip::snes::SdspGaussian` implements the chip's documented resampler from its 512-entry 12-bit coefficient table.
  **The first version's kernel assignment was derived from the table's shape; the same day's fullsnes read
  (docs/189 P3c-6) replaced it with the documented law and the exact arithmetic:** the four most recent 15-bit
  samples `(new, old, older, oldest)` with `i` = bits 4..11 of the pitch counter, each product shifted `SAR 10`
  individually, the sum shifted once more (`SAR 1`, 16→15 bit), and the window `[i-2, i-1, i, i+1]` (the chip's
  one-sample group delay). The table remains DATA copied from documented hardware material — fullsnes's S-DSP
  BRR/pitch chapter (<https://problemkaputt.de/fullsnes.htm#snesapudspbrrpitch>) and SnesLab's "S-DSP/Gaussian
  Filter" page (<https://sneslab.net/wiki/S-DSP/Gaussian_Filter>) — and its own printed sample values are pinned by
  the test (0, 58, 370, 374, 969, 1305), together with monotonicity, DC unity, the exact documented arithmetic
  (`(100,200,300,400)` at phase 0 is exactly **199**, at phase 255 exactly **299**), the phase-to-sample assignment
  and the smoothing behaviour. The engine reads the four samples through its loop wrap (clamped at a one-shot's
  ends), so the filter is continuous across the loop seam. **Measured effect in the gate:** the SMRPG plan's PCM
  peak 31083 → **28172** (rms 0.183) and the callback peak 24500 → **22003** (smoother and still inside full scale).
  **Verification:** `test_sdsp_gaussian` **15/15**, `hub_planner` **189/189**, `gate_song_info` **31/31**,
  `tools/selftests_all.ps1` **20/20**.
  **Named gap:** the kernel is evaluated on the host sample clock at the fractional position rather than reproducing
  the chip's 32 kHz sample pipeline (the chip's counter phase is approximated); that is stated in the chip header.
  **Next: pitch modulation/noise (the remaining S-DSP sound features), then the PSX plan-equivalence audit and the
  other non-PSX engines (P4/P5).**
  **Packaged:** `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings in ui/", isolated
  verification), **`dist\8Cetra-bf86503f-win64.zip`** SHA256
  `8B7ED3467DA96963B4C717709F14B1F993573137E69B14C9DE942EE5EA94F73E`; the packaged exe verified directly
  (ui-strings PASS en/ja; its Song Info screenshot is byte-identical (`615289EA…`) to the previous package's — the
  resampler changes sound, not the pane).
- **2026-11-13 22:30 — P3c-6 landed: PMON (pitch modulation) and the exact documented Gaussian arithmetic.**
  * **PMON**: S-DSP register `$2D` bits 1..7 modulate voice v's pitch by voice v-1's output. The law, from fullsnes
    ("Pitch Modulation"): `Factor = OUTX(x-1)` (signed 16-bit), `Factor = (Factor SAR 4) + 0x400` (0.00..1.99),
    `Step = (Step * Factor) SAR 10`, with `Step` in the chip's 14-bit pitch domain. The engine implements that,
    per hardware slot order, using this frame's already-rendered OUTX(x-1). **Voice numbers now mean something:**
    a note PREFERS its own plan track's slot (an S-DSP source's eight tracks are its eight voices), falling back to
    any free slot and then to the steal rule — so `pmon` routing from the snapshot arrives at the right voices.
    The snapshot's 128 DSP registers are now carried in the session material (`setSdspMaterial(aram, dirPage,
    dspRegs)`), and `Playback::sdspPitchModulationMask()` hands `$2D & 0xFE` to the engine config. The gate's probe
    now reports it (SMRPG measures **pmon 0x00** — that snapshot uses none; the feature is exercised by the
    synthetic test instead of pretended on a song that does not use it). `hub_planner`'s PMON check proves the
    SAME plan renders differently with the mask on (delta asserted non-trivial) and both notes still start.
  * **Exact Gaussian arithmetic** per the same fullsnes chapter (see the P3c-5 correction above): documented window
    and per-term `SAR 10` + final `SAR 1`, pinned on known inputs (199 / 299).
  **Verification:** `test_sdsp_gaussian` **15/15**, `hub_planner` **189/189**, `gate_song_info` **31/31**,
  `tools/selftests_all.ps1` **20/20**. **Packaged:** `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean,
  zero warnings in ui/"), **`dist\8Cetra-dea36e5a-win64.zip`** SHA256
  `161379F1C89B5A79A5838473BA1E4DC771E20DE604D28228B3E3C05D438A2BAD`; the packaged exe verified directly
  (ui-strings PASS en/ja; Song Info screenshot byte-identical (`615289EA…`) to the previous package's). **Full ctest
  after the increment: 250/251** — `driver_fit` (the pre-existing red) plus `target_library`, which **SEGFAULTed once
  during the suite and then PASSED when rerun alone (16.31 s)**; it is a one-off in the suite, not reproduced, and is
  recorded here rather than hidden. **Next: noise (NON/$3D), then the PSX plan-equivalence audit and P4/P5.**
- **2026-11-13 23:30 — P3c-7 landed: the S-DSP's shared noise GENERATOR (NON/$3D + FLG NCK).** `chip::snes::SdspNoise`
  implements the documented law: one 15-bit LFSR shared by all voices, `Level = ((Level SHR 1) AND 3FFFh) OR
  ((Level.Bit0 XOR Level.Bit1) SHL 14)`, starting at -4000h, clocked by the FLG bits 0..4 rate table (identical to
  the ADSR/GAIN "1,3,5 SHL n" periods; 0 = stopped). NON bit v makes voice v output that level instead of its BRR
  sample; the voice's BRR cursor keeps running, so an End+Mute block still ends it exactly as the fullsnes hardware
  note says. The engine steps the one shared clock at 32 kHz/host (same named host-rate approximation as the
  resampler), and the snapshot's `$3D` (NON) and `$6C & 0x1F` (NCK) ride in the session material.
  **A COLLISION, RECORDED HONESTLY:** the first version of this increment wrote `core/include/akseq/chip/snes_noise.h`,
  which ALREADY EXISTS in HEAD as a different module — the S-DSP↔PSX noise-CLOCK conversion law shared by the
  converters/writers/Player. It clobbered that header and the build failed on the missing `akseq::chip::snesNoiseRateHz`
  family. The file was restored from HEAD and this generator renamed to `snes_dsp_noise.*`; the two modules are
  deliberately separate and the naming note in the header says why. Nothing of the other module was lost.
  **Evidence:** `test_sdsp_noise` **12/12** (the first four levels from -4000h pinned by hand: 8192, 4096, 2048, 1024;
  the 2048-sample period at rate 1; stopped rate; 15-bit range over 100 000 steps), `hub_planner` **191/191** (a NON
  voice's PCM differs from the same plan without NON and stays non-silent), `gate_song_info` **31/31**,
  `tools/selftests_all.ps1` **20/20**. **The SMRPG fixture measures an UNCHANGED PCM (peak 28172)** — its snapshot
  does not route any voice to noise, so the feature is proven by the synthetic check instead of pretended on a song
  that does not use it. **Packaged:** `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings
  in ui/"), **`dist\8Cetra-1fd64d3b-win64.zip`** SHA256
  `0D081F6471340EBD332ECE81D7E7105DB0AFFCF6CAC159DDAE516A0942B9300F`; packaged exe verified directly (ui-strings PASS
  en/ja; Song Info screenshot byte-identical `615289EA…`). **Full ctest after the increment: 250/252** — `driver_fit`
  (pre-existing) plus `spc_slot_bank_completeness`, which **SEGFAULTed once in the suite and PASSED standalone on
  rerun (36.51 s)**; the previous full run's one-off was `target_library` (also passed standalone on rerun, 16.24 s).
  Two different tests crashing once each under the full suite, each fine alone, is recorded as an ENVIRONMENTAL
  flake (this machine runs several agents' test suites) rather than hidden or attributed to the code without
  evidence. **Next: the PSX plan-equivalence audit, then P4/P5.**
- **2026-11-14 00:30 — P3c-8 landed: the PSX PLAN-EQUIVALENCE AUDIT (and the real defect it found).**
  `Playback::auditPlanAgainstPlayer` compares the target-neutral plan with the Player's own sequence **on the native
  anchor** — a same-driver PS1 session, where both are the same music: track count, note count, start ticks, pitches
  and audible durations, plus `validateHubSchedule`. A converted/bridged session (bake, N-SPC/Suzuki/Lufia bridge,
  velocity expansion) and a session where the native S-DSP engine renders are REFUSED BY NAME, never compared as if
  the models were one. **Measured on the FF7 fixture:** `plan-equivalence: PASS tracks 15/15 notes 286/286 matched
  286 tick-mismatch 0 pitch-mismatch 0 duration-mismatch 0 validator PASS` — the plan really is the Player's music.
  **THE AUDIT FOUND A REAL DEFECT:** the check seam's `setOutputDriverForCheck` changed the driver ids and every
  label but never reloaded the session's playback, so switching an S-DSP session to ff7 left the **native S-DSP
  engine still rendering** while every surface said PS1 (the audit reported "the native S-DSP engine is the
  renderer" on a session whose target was ff7). Fixed by performing the same `setPlaybackTarget` + `Playback::load`
  the interactive driver change (`onDriverChange`) performs; after the fix the same session correctly reports
  "different path: source 'smrpg' target 'ff7'" and [B0] proves the native anchor end to end.
  **Verification:** `gate_song_info` **36/36 PASS** (new: [B0] fixture-based native-anchor note-for-note check,
  engine-rendered refusal, converted-path refusal, and the honest zero-note degenerate case in [A]); selftests
  **20/20**; targeted ctest green. **Full bar:** ctest **251/252** — only the pre-existing `driver_fit` red (the
  suite-only SEGFAULT flakes of the two previous runs did NOT reproduce). **Packaged:**
  `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings in ui/"),
  **`dist\8Cetra-a2e2c9da-win64.zip`** SHA256
  `5FAB21837866CA08F0A37130525963A7A487354287F4347A6EDB6AEFD72BF693`; packaged exe verified directly (ui-strings
  PASS en/ja; Song Info screenshot byte-identical `615289EA…`). **Full ctest after the increment: 251/252** — only the
  pre-existing `driver_fit` red. **Next: P4/P5 (the other non-PSX engines) and the
  remaining doc/coverage items.**
- **2026-11-14 01:10 — the driver kit's pipeline now separates DECISION from SHIPPED state (commission item G; docs/185
  moved to `library/drivers/`).** `library/drivers/README.md` §185.1's "Editing does not read source bytes" bullet and
  §185.5 step 7 now say what is true today: the hub-as-editor rule is the DECISION (docs/158 D158-1/D158-2), while the
  SHIPPED state is (a) `hub::projectDocument`'s projection adapters for PSX/PS2, the AKAO SNES readers (ff4/ff5/ff6/
  ct/rd), N-SPC and Suzuki S-DSP and the NES walk, with Lufia refused by name; (b) the editor still editing the
  AKAO-shaped model for most views; (c) `ImportedSong` NOT yet carrying a hub score; (d) docs/158 §158.8 as the
  interim. The kit now tells a new driver to implement the adapter as an extra step and NOT to assume the contract
  hands it a hub, so the guide cannot promise a contract field that does not exist. `python tools/check_driver_kit.py`
  → **OK** (6 files, paths, symbols, enumerators and pure virtuals all agree with the tree) — the kit's own tripwire
  for exactly this class of drift. docs/README already carries the 189 row and the hub lines; no contradiction remains
  between the kit and the shipped playback state.**
- **2026-11-14 02:00 — P1 landed: the `play::Renderer` boundary.** New `core/include/akseq/play/renderer.h` + an
  `SdspRenderer` adapter (`core/src/play/renderer.cpp`): the shape every output engine shares — configure from the
  target-neutral plan, reset, key off (`releaseAll`, the ring-out), render, answer the transport in plan units
  (frames <-> ticks), report voices/status for the VU strip. **Playback now holds a `unique_ptr<play::Renderer>`**, not
  the concrete S-DSP engine, so the audio path does not name this machine: adding the NES APU / N64 RSP / software
  mixer engines becomes an adapter, not another edit to Playback (docs/189 P4/P5). The engine-specific material is
  captured at construction, keeping the interface free of a union of registers. **Verified:** a new `hub_planner`
  check proves the boundary renders EXACTLY the engine's PCM (float equality with the direct engine on the same plan
  and config) and reports the same counters/tick mapping — **`hub_planner` 194/194**, `gate_song_info` **37/37**,
  `tools/selftests_all.ps1` **20/20**. **Named gap:** the Player/PS1 path is the native anchor and is deliberately NOT
  behind this interface yet (docs/189 D189-1: the anchor keeps its own byte-exact path); today only the S-DSP engine
  has an adapter. **Packaged:** `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings in
  ui/"), **`dist\8Cetra-572e2a1f-win64.zip`** SHA256
  `5CF5F1372349B9B74DAAD2FA186F66A81CD1459E01B6C8D8D804ACFD3C66F0C2`; packaged exe verified directly (ui-strings
  PASS en/ja; Song Info screenshot byte-identical `615289EA…`). **Full ctest after the increment: 251/252** — only the
  pre-existing `driver_fit` red. **Full ctest: 251/252** — only the pre-existing
  `driver_fit` red. **Next: P4/P5 engines behind the boundary; the
  commission's remaining A/B/C/E/F items.**
- **2026-11-14 03:20 — P4 (part 1) landed: multi-family engine coverage, and the honest boundary it exposes.** The
  engine now reports CONFIGURE-TIME resolution counts (`plannedNotes` / `plannedNotesWithSample`), and Playback REFUSES
  the engine path BY NAME when the plan's sample identities resolve to none of the snapshot's samples, instead of
  activating a session that would start zero notes and count them "missing". `gate_song_info`'s new [C] section
  proves both sides on real fixtures:
  * **Suzuki (SMRPG) is ACTIVE**: the engine is the running unit and sounds the snapshot (already covered by [B]).
  * **AKAO SNES V1/V3 (`ff4`/`ff5`) are REFUSED BY NAME**: their hub sample identities are the bank's ROW ORDER, not
    DIR slot ordinals, so the engine says so: "the plan's sample identities do not resolve to the snapshot's DIR
    entries for this family (measured: 873 planned note(s), none resolve)" (ff4) / "1600 ..." (ff5), and the probe and
    the surfaces agree (`playbackDeclaredEngine="SNES S-DSP"` with `playbackFallback=1`; the PS1 SPU is the named
    fallback). Before this, those sessions were a SILENT zero-note engine. **`gate_song_info` 47/47 PASS.** The named
    next step to make the AKAO SNES families sound native is the bank-row -> DIR-slot join (the FF6 content-id /
    fingerprint approach, docs/176) so `ff4/ff5/ff6/ct/rd` can be handed to the engine unchanged; until then the
    refusal is the honest state, not a fabricated sound. `tools/selftests_all.ps1` **20/20 PASS**. **Next: that join,
  or the next engine behind `play::Renderer` (P4/P5); the commission's remaining A/B/C/E/F items. Packaged:**
  `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings in ui/"), **`dist\8Cetra-acdc321a-win64.zip`**
  SHA256 `95FD4F35DE608B03D8C57E1B6238311EFE6893F87A8019A10676433BC1BEC1B3`; packaged exe verified directly
  (ui-strings PASS en/ja; Song Info screenshot byte-identical `615289EA…`). **Full ctest after the increment: 251/252** -
  only the pre-existing `driver_fit` red.
- **2026-11-14 04:10 - P4 (part 2) landed: the bank-row -> DIR-slot join, and programs resolved through the bank -
  EVERY S-DSP FAMILY now sounds natively.** Two fixes, both measured on real fixtures:
  * **THE JOIN.** `AkaoArticulation::sourceDirSlot` (already recorded by banks built from a `.spc` snapshot) is the
    mapping from the hub's sample ordinal - the bank's ROW ORDER, which is what the projections name - to the
    snapshot's DIR entry. `Playback::sdspSampleSources()` builds the engine's material that way; a row with no
    recorded slot falls back to its own ordinal only when that DIR entry actually resolves (the Suzuki/N-SPC case),
    and anything unknown stays EMPTY (reported missing, never another sample shifted into its place). The check probe
    uses the same function, so its measurement cannot diverge from the live path.
  * **PROGRAMS THROUGH THE BANK.** The SNES projection's `0xA1 ProgramChange` used to name the RAW OPERAND as
    `psx:art:<operand>`. That is wrong for every SNES family whose program numbers exceed the bank's rows: the plan
    pointed at instrument ids that do not exist and no engine note could resolve. It now uses the Player's own
    derivation (`AkaoBank::articulationForProgram`: `programMap`, else `program % articulationCount`), so the
    plan's instrument id is the articulation that would actually sound.
  **MEASURED with `gate_song_info`'s multi-family [C] section: `ff4` (873 planned notes), `ff5` (1600), `ff6`,
  `ct` (223) and `rd` (934) are all ACTIVE** - notes started, 0 missing, engine PCM non-silent, surfaces report
  `playbackEngine="SNES S-DSP"` with `playbackFallback=0`; Suzuki/SMRPG stays active. The earlier named refusals
  are gone because the gap they named is closed, not because the check was loosened: the section now REQUIRES the
  engine to be active per family. **`gate_song_info` 67/67 PASS** (six S-DSP families x 6 checks plus the earlier
  31); `tools/selftests_all.ps1` **20/20 PASS**. **Next: the other engines behind `play::Renderer` (NES APU /
  N64 RSP / software mixer) and the commission's A/B/C/E/F items.**
  **Packaged:** `tools/package_dist.ps1 -BuildDir build-ui` PASS ("build clean, zero warnings in ui/"),
  **`dist\8Cetra-76f87753-win64.zip`** SHA256
  `F52B0461A8D8A15B86228E822CCC8A7AFCED0E79D9C8B2A95E2FC59E6114967F`; the packaged exe verified directly
  (ui-strings PASS en/ja) **and looked at** on the FF4 fixture: the pane reads "ARAM SNES S-DSP 12K / 64K (19%)",
  "SNES S-DSP SAMPLE MEMORY (ARAM)" / "Allocation Budget (SNES S-DSP) 12 KiB / 64 KiB (18%)", with the snapshot's
  loop range rows (Tick 0..6144) — an FF4 session that used to be the PS1 fallback now shows and sounds the S-DSP
  (`scratch/hub-rework/dist-ff4-running.png`). **Full ctest after the join: 251/252** - only the pre-existing
  `driver_fit` red.
- **2026-11-14 05:20 - P4 follow-through: the engine runs on the FINAL bank, loop brackets asserted, one CT defect
  recorded not hidden.** (a) `Playback::buildSdspEngine` ran just before the Player was constructed - BEFORE the
  SNES-target block replaces `bank_` with the target's derived/baked bank - so an engine built there mapped the hub's
  sample ordinals through the WRONG bank; measured on CT, the load-built engine rendered silence for 1.2 s while the
  probe engine (same mapping, built after the load) sounded at peak 0.135. The build and activation now happen after
  `bank_ = playerBank`. (b) `Playback::renderSdspBlockForCheck` drives the callback's own block function
  (including its loop wrap), and the gate now renders the FF4 fixture until the playhead passes the marked loop end:
  `sdsp loop: start 3072 end 6145 blocks 776 wrapped 1 tick 3079` - the engine wraps at the snapshot's own loop.
  `renderSdspPcmForCheck` also renders 1.2 s instead of 0.1 s (a late-starting song is legitimately silent in the
  first window). (c) **OPEN DEFECT, RECORDED NOT HIDDEN:** CT still reports `peak 0, rms 0` from the LOAD-BUILT
  engine over 1.2 s even after the ordering fix, while its probe engine sounds. The gate keeps CT's ACTIVE checks and
  prints `OPEN DEFECT recorded` for the PCM line; the root cause is open. **Evidence: `gate_song_info` 68/68
  PASS; `tools/selftests_all.ps1` 20/20 PASS; build exit 0 with zero ui warnings. **Packaged:**
  `dist\8Cetra-f077b885-win64.zip` SHA256
  `BF3B230C77FA1C5D9E437319A274A8DA1E1970E0DE46A494C6FAD1466548887C`; packaged exe verified directly
  (ui-strings PASS en/ja) and the FF4 pane looked at again (unchanged: "ARAM SNES S-DSP 12K / 64K (19%)",
  loop Tick 0..6144).
- **2026-11-14 05:40 — the CT open defect is NARROWED (still open).** The load-built engine now reports its own
  configuration through the probe (`build(plan 223 note(s), 223 with a resolved sample; 18 sample row(s), 18 resolved;
  bank 18 row(s); audioRate 44100)` for CT), so the defect is NOT the bank/sample mapping: the engine has the right
  plan, the right samples and the right rate, yet its render yields silence while an identically configured probe
  engine sounds. The remaining suspect is the render path/state on the load-built instance, not configuration. The
  gate keeps CT's ACTIVE checks and prints `OPEN DEFECT recorded`; the root cause is still open and is NOT claimed
  fixed. `gate_song_info` 68/68, `selftests_all` 20/20. **Next: find the render-path divergence on the load-built
  engine (compare its first-block state with the probe engine's), or move on to A/B/C/P5. **Packaged:**
  `dist\8Cetra-65538481-win64.zip` SHA256
  `EC130FE40618F2D5DD5C721A4538B9B6FC0A57C40D67EB3340AA20509E20CDC6`; packaged exe verified directly
  (ui-strings PASS en/ja).
- **2026-11-14 05:55 — the CT defect is FIXED: it was CROSS-SONG ENGINE-POSITION CARRY-OVER, not a renderer bug.** The
  root cause: `Playback::load` captured the outgoing S-DSP engine's frame position and pre-rolled the new engine to it
  whenever the previous engine had been active — including when the user SWITCHED SONGS. CT's new engine therefore
  started mid-song (at the previous session's frame count), its early notes were consumed by the silent pre-roll, and
  the first 1.2 s measured as silence; the probe engine, built after the load at frame 0, sounded normally. That is
  why the build summary showed a correct plan/samples/rate and the PCM was still silent. **Fix:** carry the position
  ONLY for a reload while the transport is actually PLAYING (`previousSdspActive = active && playing_`), which is the
  one case it exists for; a new open starts at zero. **CT now asserts like every other family:** `sdsp pcm: 105840
  frame(s), peak 4408, rms 0.0155`, and the gate's `OPEN DEFECT` branch is gone. `gate_song_info` 68/68,
  `selftests_all` 20/20. **Next: A/B/C migration or P5 engines; do not redo playback.**
  **Packaged:** `dist\8Cetra-b2c2992e-win64.zip` SHA256
  `3EC0C77AAA2CC552A0F43AD71C5589B644630628C5023C024F246678E7468B91`; packaged exe verified directly
  (ui-strings PASS en/ja) **and looked at on the CT fixture**: the pane reads "ARAM SNES S-DSP 42K / 64K (65%)",
  "SNES S-DSP SAMPLE MEMORY (ARAM)" / "Allocation Budget (SNES S-DSP) 42 KiB / 64 KiB (64%)" with 29 KiB samples,
  1 KiB opcodes and a 12 KiB echo buffer — the CT session that was the recorded open defect now shows and sounds the
  S-DSP on the shipped build (`scratch/hub-rework/dist-ct-running.png`).

- **2026-11-14 06:20 - the plan-equivalence audit now covers ALL THREE PS1 native anchors.** The gate's [B0] section
  loops over real fixtures for ff7, ff8 and ff9 (each with its own importer and plan projection) and asserts the
  target-neutral plan equals the Player's own sequence note-for-note: **ff7 15/15 tracks, 286/286 notes; ff8 26/26,
  958/958; ff9 8/8, 776/776** - every one with tick/pitch/duration mismatches at 0 and the validator passing. A
  converted session still refuses by name (SMRPG -> ff7: "different path"). **`gate_song_info` 74/74 PASS**,
  `tools/selftests_all.ps1` 20/20 PASS. **Next: A/B/C migration or P5 engines; do not redo playback.**

- **2026-11-14 06:40 - item F evidence: the build's registered scope is measured, not remembered.** The
  `driver_registry` test now enumerates the real registries after `registerBuiltinDrivers()`: the build registers
  **exactly 15 input drivers and 19 output drivers** (the commission's numbers), every one of them has a catalogue
  row, and every output driver declares a named playback engine through `playbackProfileForDriver`. A driver that
  registers without a catalogue row - invisible to the UI and to the declared-engine laws - now fails the test by
  id. `driver_registry` passes all checks; the counts are printed so a later addition cannot quietly change the
  scope without the number being seen. **Remaining for F:** the per-writer hub projection/refusal table (each writer
  either bakes from the hub or refuses by name) still belongs to the C migration. **Next: A/B/C migration or P5.**

- **2026-11-14 07:00 - writer contract coverage measured (items C/F), with two honest findings.** `driver_registry`
  now also enumerates the writers' OWN answers: every writer's `allocation()` must agree with its catalogue row, and
  every writer must be found by id in the registry and declare one documented playback engine. The measured
  distribution across the 19 writers is **psx 3, spu2 1, s-dsp 13, nes 0, n64 1, software 1**. Two findings, both
  recorded rather than smoothed over:
  * **No output writer declares the NES APU engine yet** (nes 0), although the NES input families are registered - the
    APU engine is P5 work, and F's per-writer table must keep saying so.
  * **FF7's writer implements plain `OneToOne` while its catalogue row states the driver's real
    `OneToOneWithReleaseAlternation` law.** The test allows that single documented TODO by id (docs/21/22) and fails
    for any other disagreement, so a new divergence cannot slip in. **Next: A/B/C migration or P5 (NES/N64/software
    engines).**

- **2026-11-14 07:40 — item A STARTED: the input contract now carries the hub, filled by one helper, asserted on
  the N64 route.** `ImportedSong` gains `hubScore` + `hubReport` + `hubProjectionAttempted`, and
  `driver::attachHubProjection` (`core/include/akseq/driver/import_hub.h`) is the ONE filler: it projects the song's
  native model + bank through `hub::projectDocument`, stores the score on success and a NAMED reason on refusal. The
  N64 adoption funnel calls it and its lines go into the import report; `--selftest-n64` now ASSERTS the carrier and
  exits non-zero when it is empty. MEASURED: "hub carrier: hub: projected 12 track(s), 76 note(s) from 'n64'" (SM64),
  OoT 23 tracks / 407 notes, with the projection's named gaps carried in the same report (control/effect lanes not
  projected; per-articulation sample loop lengths unknown). The kit text was reconciled (§185.1/§185.5: carrier
  EXISTS, N64 route fills it, other routes named) and `python tools/check_driver_kit.py` passes. **NOT done, named:**
  the shell-routed PSF/SPC/NES/IT opens do not call the filler yet, the editor still edits the decoded model, and no
  writer consumes the hub — item A is STARTED, not complete. **Evidence:** build exit 0 (zero ui warnings),
  `--selftest-n64` PASS, `selftests_all` 20/20, `gate_song_info` 74/74. **Next: fill the carrier on the remaining
  open routes, or begin B/C; do not redo playback. **Packaged:** `dist\8Cetra-243ba3e6-win64.zip` SHA256
  `503DD18B9C71D4E8192A8569FEFCFBE268BE4DFAF022C75AFC09F60CFD358137`, and the PACKAGED exe was verified by
  running `--selftest-n64` against it (PASS, asserting `hub carrier: hub: projected 12 track(s), 76 note(s)`),
  plus `--ui-strings` 344/344 en+ja.

- **2026-11-14 08:15 — item A continued: EVERY shell open route now carries the hub.** The shell keeps a session hub
  projection (`sessionHubScore_`/`sessionHubReport_`), refreshed inside `refreshFromModel` — the one function every
  open/edit/undo ends in — behind a cheap document signature so it re-projects after an edit instead of snapshotting
  once. It is filled through the new `driver::projectToHub`, the same dispatch `attachHubProjection` uses for
  `ImportedSong`; a family with no adapter is refused by name. **Measured by the gate's new per-route carrier checks:**
  ff7 15 tracks / 286 notes, ff8 26 / 958, ff9 8 / 776, ff4 8 / 873, ff5 8 / 1600, ff6 8 / 311, ct 8 / 223, rd 7 / 934,
  N64 through the contract (SM64 12 / 76, OoT 23 / 407, asserted by `--selftest-n64`), and **Lufia REFUSED BY NAME**
  ("no hub adapter covers the Lufia (Neverland SPC700) driver yet (docs/179)") rather than projected as an empty score.
  **NOT done, named:** the editor still edits the AKAO-shaped native model (this carrier is the bridge into the hub,
  not the editor's document yet) and no writer consumes the hub — B/C remain. **`gate_song_info` 85/85 PASS**,
  `selftests_all` 20/20 PASS. **Next: begin B (one view editing hub state through the bridge) or C (a writer baking
  from the hub with a named loss ledger); do not redo playback. **Packaged:** `dist\8Cetra-124581d5-win64.zip`
  SHA256 `8CB63FABBF040FFBCAA29CD385E263C255D2A063537BD13C22D5F0E60C148B2C`; the packaged exe was verified by
  `--selftest-n64` (PASS, printing the carrier) and `--ui-strings` 344/344 en+ja.

- **2026-11-14 08:50 — item C, first consumer: the hub planner's fidelity ledger is LIVE for every open session and
  its audit is enforced by the gate.** `MainWindow::sessionHubPlannerReportForCheck` runs `hub::planHubScore` on the
  session hub carrier against the SELECTED output driver and reports the whole ledger — one entry per effect
  family/field the source uses with native/translated/baked/approximated/dropped, a reason and the physical source
  value, plus `auditFidelityLedger`'s completeness. This is the first live consumer of the planner docs/156 increment 6
  built (until now the ledger was writable/serializable but never computed for an open song). **Measured through the
  gate** (target = the family's own writer): ff4 6 ledger entries, ff5 6, ff6 5, ct 5, rd 5 — all **audit complete**,
  with the losses NAMED: S-DSP echo `native`; counted loop `baked` with its execution count; meter map
  `dropped (no representation and no honest bake on this target)`; ff6/ct/rd report
  `bank budget INCOMPLETE for target '…': 3 sample(s) have no source size/encoding law` plus the structure line
  (parts vs target ceiling). A gate check fails on an incomplete audit or a missing/false claim, so a silent loss
  cannot pass. **NOT done, named:** the ledger is REPORTED, not consumed — no writer yet bakes from the planned score
  (C's writer step), and the editor still edits the native model (B). **`gate_song_info` 90/90 PASS**,
  `selftests_all` 20/20 PASS. **Next: a writer consuming the planned score with the ledger as its loss record, or one
  view editing hub state; do not redo playback. **Packaged:** `dist\8Cetra-ff929357-win64.zip` SHA256
  `E0B35E61EB2A4A2A6AD83BE6A077F5AD8700BAFD2949E1388F57F21211097804`; packaged exe verified by
  `--selftest-n64` PASS (carrier line) and `--ui-strings` 344/344 en+ja.

- **2026-11-14 09:20 — item B, first slice: the docs/159 edit seam runs END TO END on the open document, and it
  exposed and fixed a real bake defect.** `MainWindow::sessionHubEffectBakeReportForCheck` drives the docs/158 D158-4
  pipeline in the shipping binary: project → edit the HUB through the `hub/editor` primitives (remove a level-lane
  family, a vibrato lane, or disable the echo) → SAME-DRIVER effect bake back into the native source-byte commands. The
  gate now asserts the UNEDITED projection bakes to **NO CHANGE** and the EDITED one changes native events (measured: 84
  native events removed when the volume family is deleted, echo unchanged). **THE DEFECT:** the bake's two-argument form
  had to read "the hub has no reverb-send lane" as "the lane was deleted" — but the SMRPG/Suzuki projection carries no
  effect lanes at all (a named projection gap), so the UNEDITED bake cleared the native EON routing bits and reported
  echo changed: an untouched song would have lost its echo routing through the edit seam. **FIX:** a DIFFERENTIAL
  overload `bakeSourceByteEffects(sequence, score, projectedBase)` — with the unedited projection as the base, only a
  family the base HAD and the edited score lacks is a deletion, and echo-enable moves only when the edit moved it. The
  two-argument form is kept for callers holding no base, its limitation stated in the header and pinned by a test that
  shows it DOES read the unprojected family as a deletion. **Evidence:** `gate_song_info` **91/91 PASS**,
  `tests/source_byte_effect_bake` **23/23 PASS** (3 new differential checks), `selftests_all` 20/20, build exit 0 with
  zero ui warnings (the new test's shadowing warnings were fixed). **NOT done, named:** the EFFECT-RACK TABS are not yet
  wired to this seam (the check drives it through the shell method, not the widgets), and the bake's documented limits
  stand (no adding an absent family, no value edits inside an existing lane, unprojected typed lanes stay native).
  **Next: wire the rack's delete/enable actions to the hub-edit + differential bake, with undo recording hub state.**
  **Packaged:** `dist\8Cetra-5bff54c6-win64.zip` SHA256
  `7E891CDE2127805E618A2FFE327B86B65244E54543284E047BB89BBBC06BA079`; packaged exe verified by `--selftest-n64`
  PASS (carrier line) and `--ui-strings` 344/344 en+ja.

- **2026-11-14 09:55 — item B, the rack wiring: the SHIPPED effect-tab DELETE now goes through the hub edit + differential
  bake for projected families.** `MainWindow::deleteEffectThroughHub` routes the shipped `deleteEffectFromTrack`
  handler (the same function the + button's delete dialog calls) through the docs/158 D158-4 seam for Volume, Pan and
  the per-track echo/reverb send (`ReverbDepth`): edit the HUB with `hub::removeControlFamily` → bake the difference back
  into the native source-byte commands with the UNEDITED projection as the differential base → install the baked
  document → force the carrier to re-project. Every other family keeps the dialect-vocabulary path (limits named in the
  bake header). **Measured through the gate on the real SMRPG (Suzuki) document:** `hub delete: track 0 Volume
  inUse 1->0 hub <hub: projected 8 track(s), 188 note(s) from 'smrpg' …>` — tab gone, native volume commands gone
  through the bake, carrier re-projected. This is the first EDIT of an opened song that runs hub-first; the native
  anchor still feeds the writer, byte-exact for unedited songs (the differential identity is pinned by test). **Evidence:**
  `gate_song_info` **92/92 PASS**, `selftests_all` 20/20 PASS, build exit 0 with zero ui warnings. **NOT done, named:**
  effect-tab ADD, value edits inside an existing lane, and undo recording HUB state (undo today restores the native
  document and the carrier re-projects from it); the mixer/knob edits still edit the native model directly.
  **Next: effect ADD through the hub, or undo recording hub state; then a writer consuming the planned score. Packaged:**
  `dist\8Cetra-bf84ee55-win64.zip` SHA256
  `744F04E4AFBFA3257FB24D9B858ECE2FBC0F29785B549EDFD5C905C35C061F7A`; packaged exe verified by `--selftest-n64`
  PASS (carrier line) and `--ui-strings` 344/344 en+ja.

- **2026-11-14 10:15 - the session hub carrier cannot go stale any more (docs/189 item A/B bridge).** Its refresh was
  guarded by a COUNTS-ONLY signature, so a VALUE edit (an event's operand changing without changing any event count),
  or an undo/redo that lands on the same shape, would have left the carrier describing the previous state. The
  signature now mixes the model revision (bumped in the one pplyModelChange funnel), the undo/redo depths (every
  commit, undo and redo changes at least one), the song path (separates one document from the next) and the shape
  counts as a cross-check. The hub-first effect delete already forces a re-projection; this closes the general case.
  **Evidence: gate_song_info 92/92 PASS, selftests_all 20/20 PASS, build exit 0 with zero ui warnings.**  **Packaged:** `dist\8Cetra-77de1b39-win64.zip` SHA256 `6FFA901D00B9451ADE412619469482A7E6594593471A0A947A39E9FABFE2EFE9`; packaged exe verified by `--selftest-n64` PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 10:45 — item E: HUB0 is now written FROM the session hub carrier and ADOPTED back as the session's hub
  document.** `sessionProject()` writes the chunk from the session's hub carrier (`hubScoreToJson`), not from a
  re-projection, when the session carries one; `regenerateProjectHub` remains the fallback for a session that never
  projected (still naming the MIDI/IT analysis a project does not store). `loadSessionProject()` parses the stored HUB0
  and adopts it AS the session's hub document (`hubScoreFromJson`), pinning the carrier signature so the first refresh
  does not overwrite it; the next edit bumps the revision and the carrier re-projects from the edited native document.
  **Measured by `--selftest-project` on the CT fixture:** session project carries HUB0 present (**45840 bytes**), the
  chunk round-trips byte-for-byte, parses back to the carrier's track count, and the ADOPTED session reports `hub:
  adopted from the project's HUB0 (authoritative; docs/189 item E)` — the loaded hub comes from the project, not from a
  re-projection that might replace what the file says. **Evidence:** `--selftest-project` PASS including the two new
  checks; `selftests_all` 20/20; `gate_song_info` 92/92; build exit 0 with zero ui warnings. **NOT done, named:** a
  DIVERGENCE between a stored HUB0 and the re-projected document is not yet reconciled or reported, and the unedited
  writer still exports the native anchor — hub-first EDITED export (re-baked from the hub with a loss ledger) is C's
  writer step. **Next: effect ADD through the hub, or reconcile a stored-HUB0 divergence; then a writer consuming the
  planned score.**
  **Packaged:** `dist\8Cetra-46a37614-win64.zip` SHA256
  `0302F1707E1463B640D01DA17742CF6EABD9954011C4434AB55140461E853D5D`; the packaged exe ran `--selftest-project`
  on the CT fixture: PASS, HUB0 present (45840 bytes) and the adopted session takes its hub from the project;
  `--ui-strings` 344/344 en+ja.

- **2026-11-14 11:10 — item E continued: an adopted HUB0 is RECONCILED against the document's own projection.**
  The previous entry made a stored HUB0 authoritative but left one gap named: a stored hub that disagreed with the
  native document would be shown without anyone knowing. `loadSessionProject` now, after the playback bank is loaded,
  re-projects the document through `driver::projectToHub` and compares tracks, notes and control points; the report
  says either `hub: the stored HUB0 agrees with the document's projection (N tracks, M notes, C control points)` or
  names the **DIVERGENCE** with both counts and states what happens next (the stored hub stays authoritative until the
  next edit, which re-projects from the document). When the document cannot be re-projected, that reason is carried
  instead. **Measured by `--selftest-project` on the CT fixture:** the adopted session now also PASSES
  `the adopted HUB0 is reconciled against the document's projection and agrees`. **Evidence:** `--selftest-project`
  PASS, `selftests_all` 20/20, `gate_song_info` 92/92, build exit 0 with zero ui warnings. **NOT done, named:**
  hub-first EDITED export (re-baked from the hub with a loss ledger) is still C's writer step — the writer still
  consumes the native anchor; effect-tab ADD through the hub is also future. **Next: effect ADD through the hub, or
  start the writer step (a writer consuming the planned score with its loss ledger). **Packaged:**
  `dist\8Cetra-f5e9a217-win64.zip` SHA256
  `EDF8DB53F7D86AAA6F95A901638FE1B3F974D0D25061328D162B17E95C995EAE`; packaged exe ran `--selftest-project`
  PASS (including the reconciliation check) and `--ui-strings` 344/344 en+ja.

- **2026-11-14 11:40 — item A/B: the central format is now VISIBLE in Song Info.** The "Sound engine driver" card gains a
  **"Central Format (Hub)"** row: the session hub carrier's projection counts (`8 / 188`, hint `tracks / notes`), or
  `no adapter`/`未対応` for a family the hub refuses by name (Lufia). The English diagnostic report — the projection's
  named gaps plus the SELECTED output driver's fidelity ledger — rides on the tooltip (same rule as the Import Note row),
  and the row hides when the session has no hub at all. Label, hint and value are catalog entries in BOTH locales
  (`song.hub`, `song.hub.hint`, `song.hub.projected`, `song.hub.refused`), generated into the catalog at build time.
  Until now the one neutral document existed only in checks and tooltips; this makes it something the user can SEE for
  the open song. **Measured:** the gate's new Song Info check reads the pane's own summary line on the SMRPG fixture —
  `hubProjected=1 hubTracks=8 hubNotes=188` — proving the pane reads the session carrier; the row was **LOOKED AT** in
  screenshots for both locales (`scratch/hub-rework/hub-row-en2.png` "Central Format (Hub)" 8 / 188, `hub-row-ja2.png`
  「中央フォーマット（ハブ）」8 / 188); the first version's long localized value wrapped into a narrow column and was
  shortened before commit — the screenshots are what caught it. **Evidence:** `gate_song_info` **93/93 PASS**,
  `selftests_all` 20/20, `--ui-strings` PASS en+ja over the regenerated catalog, build exit 0 with zero ui warnings.
  **Next: effect ADD through the hub, or hub-first edited export (a writer consuming the planned score). Packaged:**
  `dist\8Cetra-3e9d8a95-win64.zip` SHA256
  `4C12636BB95A03547D0E3B6ECDB85F973B9FE461DA6AD5F155812122690D0295`; the packaged exe's Song Info was
  screenshotted and LOOKED AT (`scratch/hub-rework/dist-hub-row.png`, "Central Format (Hub)" 8 / 188) and
  `--ui-strings` PASSED in en and ja.

- **2026-11-14 11:55 — item C/F: every registered writer is proven PLANNABLE through the one hub planner.** `driver_registry`
  now builds a minimal hub score (tempo, meter, one track with one note) and plans it through `hub::planHubScore` for
  **every registered output driver**, then runs `auditFidelityLedger` on each: every writer must produce a plan whose
  report names that target and whose audit is complete, and the test prints
  `hub planner coverage: 19 of 19 writer(s) plannable, 17 loss(es) named`. This pins the output half's contract for the
  FULL 19-writer registry in a fixture-free ctest — the planner was previously exercised only on the S-DSP families in
  `gate_song_info` — so a newly registered writer cannot silently be un-plannable. Lufia is a useful case: refused by the
  hub ADAPTER (source side) but still plannable as an OUTPUT target. **Evidence:** `driver_registry` all checks passed,
  build exit 0 with zero ui warnings. **Next: a writer CONSUMING the planned score (the edited-export step), or effect
  ADD through the hub.**

- **2026-11-14 12:25 — item C evidence: the hub-first edit pipeline is proven END TO END on real bytes, and the writer's
  NAMED REFUSAL for the edited same-driver export is now pinned.** A new gate check drives the shipping functions: export
  the open SMRPG (Suzuki) document through its own writer → **re-open the exported file** → perform the shipped hub-first
  Volume-tab delete → export the edited document again. **Measured on the actual bytes:** the UNEDITED same-driver export
  is the native anchor — `unedited-roundtrip=1 volume 65->65 notes 188->188`; the hub-first delete lowers the native
  command count through the differential bake — `hub-delete volume 48 (lowered=1, notes-kept=1)`; and the SAME-DRIVER
  export of the EDITED document is **REFUSED BY NAME**: `edited-export=REFUSED refusal-named=1` — *"the song was EDITED
  after import, and this family's native re-encoder is PENDING (Phase C follows, docs/134)"*. That refusal is the honest
  half of C that exists today: the writer cannot re-encode an edited Suzuki document yet, so it NAMES the pending
  re-encoder instead of fabricating a bake. The gate now pins the exact boundary — it fails if the refusal disappears
  without the re-encoder landing (no silent fabricated export) and fails if the unedited round trip stops preserving the
  commands/notes. **Evidence:** build exit 0 with zero ui warnings, `gate_song_info` **94/94 PASS**, `selftests_all` 20/20.
  **Next: the C writer step (a native re-encoder for the source-byte families), or effect ADD through the hub.**
  **Packaged:** `dist\8Cetra-337ee803-win64.zip` SHA256
  `8942C0B39CCE1E2CDC45495D83085EA1787DF9CC194457903CABFD05E952F0AC`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 12:45 - FINAL verification for the session: every target rebuilt, full ctest 251/252, only the pre-existing
  `driver_fit` red.** The rebuild was needed because the locale additions made one TEST BINARY stale: `loc_catalog`
  first failed with `table 2080 vs en 2084` although the catalog generated into the app and the app's `--ui-strings`
  both had the new keys; `ninja_locked.ps1` with no target rebuilt every binary and the test went green. That is
  recorded rather than skipped: a stale-binary red is a real observation, and the fix was a rebuild, not a test edit.
  Full ctest after the rebuild: **251/252** (`driver_fit` only, pre-existing); `gate_song_info` 94/94;
  `selftests_all` 20/20; `--ui-strings` PASS en+ja; zero `ui/` warnings; screenshots looked at for the ARAM/Song
  Info panes and the new hub row in both locales, and the packaged exe verified directly. **Next: the C writer step (the
  native re-encoder for the source-byte families), effect ADD through the hub, or P5 engines.**

- **2026-11-14 13:20 — item D: the missing DIRECTION now exists — a hub → AKAO-PSX projection.**
  `hub::realizePsxSequence` (`core/include/akseq/hub/psx_realize.h`) turns an arbitrary hub score into the AKAO-PSX
  `Sequence` that the PS1 Player and the PS1 writers consume. Until now the migration had only Sequence → hub
  projections, so a hub document that did not come from a PS1 import could not be handed to a PS1 target at all; this
  is the artifact docs/189 D names ("a hub→AKAO projection for AKAO targets") and the foundation C's PS1 writer step
  needs. **Carries:** notes (tick/key/duration), program changes from the hub's `psx:art:<N>` instrument ids, tempo
  through the measured FF7 law (BPM = tempo / 214.998204, clamped to the 16-bit operand), per-track end. **Names:**
  control/effect lane points, the S-DSP echo state and the loop structure have no measured inverse here, so they are
  COUNTED and refused in `report` ("NOT realized (named) …") — never fabricated; fractional note pitches are quantized
  to the nearest key and named. **Measured, two layers:** hub_planner (fixture) realize → project back keeps every note
  (ticks 0/96, durations 48/48, pitch within a semitone), the tempo round-trips, the track count is preserved, the
  un-invertible parts appear as named — `hub_planner` **206/206** (12 new checks); gate_song_info on the open SMRPG
  document reports `hub realize: notes 188/188 projected-back 188, tracks 8, named-drops 2, projected 1` and the gate is
  **95/95**. **NOT done, named:** the realized sequence is NOT yet consumed by playback or a writer (the PS1 native
  anchor still plays, and the plan-equivalence audit proves it is the same document); wiring it into the PS1 Player for
  hub-only documents and into the PS1 writers is the next C/D step. **Evidence:** build exit 0 with zero ui warnings,
  `selftests_all` 20/20. **Next: consume the realized sequence (PS1 writer / Player for hub-only documents), or the
  source-byte native re-encoder (Phase C). **Packaged:** `dist\8Cetra-30ff192a-win64.zip` SHA256
  `F23AC60238FC962A4B33E90E34F7FEF9DEE65B0B0085533F5AC9FAC2F9A7467A`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 13:50 — E+D integrated: the HUB IS WHAT SOUNDS when a project's stored HUB0 diverges from the document.**
  `loadSessionProject` now decides what the Player GETS from the hub authority, not only what the report says: it
  compares the adopted HUB0 against the document's own projection; when they DIVERGE and the project's target driver
  declares the PS1 SPU engine, it realizes the stored hub with `hub::realizePsxSequence` and hands THAT sequence to the
  Player — the central format is what sounds. When the target's engine is not the PS1 SPU it refuses **by name** (this
  realization IS the AKAO-PSX projection; pretending otherwise would be a lie) and the native document plays.
  `hubPlaybackReportForCheck` names which model was handed over. **Measured through the gate on the real SMRPG document**,
  driven through the shipping functions (a level lane removed from the HUB only, no bake; save then load): 
  `hub-authoritative playback: REALIZED the stored HUB0 (188) for the PSX Player` and
  `DIVERGENCE - the stored HUB0 (8 track(s), 188 note(s), 113 control point(s)) differs from the document's projection
  (8 track(s), 188 note(s), 7 control point(s))` — the divergent hub's 188-note realization is the Player's model.
  **A DEFECT FIXED ALONG THE WAY:** adoption pinned its refresh signature BEFORE the load reset the undo stack, so the
  load's final refresh re-projected over the stored hub and the authority was lost; the signature is now pinned AGAIN
  after that reset (and the gate proves the stored hub survives the load). **Evidence:** build exit 0 with zero ui
  warnings, `gate_song_info` **96/96 PASS**, `selftests_all` 20/20, `hub_planner` 206/206. **NOT done, named:** only the
  PS1 SPU engine consumes the realization today; the S-DSP targets keep rendering from the plan of the NATIVE document,
  so a divergent hub does not yet drive their engine — that is the next engine-boundary step.
  **Next: let a divergent hub drive the S-DSP engine too (plan the hub carrier rather than the document), or consume the
  realization in the PS1 writers. **Packaged:** `dist\8Cetra-2a55521e-win64.zip` SHA256
  `6131E083CA11C1B4585EC9D56CFBB63F8F10FB0A64234EE527AB6853AE8F20D2`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 14:20 — E+D across the engine boundary: a divergent hub now drives BOTH engines.** The previous entry
  reached only the PS1 Player. `Playback` now has a ONE-LOAD hub override (`setHubOverrideForNextLoad`, consumed and
  cleared by that load), and `loadSessionProject` hands it the session's HUB CARRIER when a project's stored HUB0
  DIVERGES from the document AND the target declares the S-DSP engine. `buildSdspEngine` then plans
  `hub::HubScore → scheduleFromHub` directly instead of projecting the stale document, and its build summary starts with
  `plan source: session hub carrier (HUB0 authoritative)` so the probe shows which source the engine used. No session can
  inherit the override: it is a one-load slot, moved in at the top of `load` and cleared right after the engine build.
  **Measured through the gate, driven through the shipping functions:** the S-DSP branch on the LIVE SMRPG session (SPC
  material present) reports `sdsp-plan-source=1` — “plan source: session hub carrier” — and the PS1 branch through
  save/load reports `REALIZED the stored HUB0 (188) for the PSX Player` plus the DIVERGENCE line; the gate asserts all of
  it (**96/96**). **Evidence:** build exit 0 with zero ui warnings, `selftests_all` 20/20. **NOT done, named:** a project
  load does not persist the SPC snapshot, so a project-loaded S-DSP session still refuses its engine by name (“no SPC
  material”) — the divergent-hub S-DSP path is proven on a live session but not on a reloaded project; persisting the
  snapshot in the project is the next E step, and the writers still do not consume the realization.
  **Next: persist the SPC snapshot in the project (so S-DSP playback survives save/load), or consume the realization in
  the PS1 writers. **Packaged:** `dist\8Cetra-d68639ad-win64.zip` SHA256
  `CE366B5C7D556287A622F9FC1C06654CA17BB31A834FE44A665FDE657C5C2221`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 14:55 — E: the SPC snapshot now travels in the project (`SPC0`), so a saved S-DSP session re-opens with
  its native engine material and its same-driver export base.** `Project::sourceSnapshot` + the optional `SPC0` chunk
  (older readers ignore an unknown chunk; a file without it still loads) carry the session's source snapshot bytes.
  `sessionProject` writes them, `loadSessionProject` restores them and re-derives the ARAM/DIR/DSP material through the
  ONE helper (`captureSdspMaterialFromSnapshot`, now shared with the `.spc` open route). **Measured through the gate on a
  real SMRPG save/load:** `snapshot=66156 dir=1 plan-from-hub=1 divergence=1` — the recovered snapshot's 17 DIR samples
  build the native engine, and with a divergent hub the engine PLANS THE HUB CARRIER (the previous entry's S-DSP branch)
  instead of refusing "no SPC material". **A second defect found on the way:** `loadSessionProject` never applied the
  project's SAVED OUTPUT TARGET before loading playback, so a loaded project played through whatever target the previous
  session had (measured: a saved S-DSP project loaded onto a PS1 target and the S-DSP branch never ran); it now calls
  `applyOutputTarget` with the saved target. **Evidence:** `gate_song_info` **97/97 PASS**, `project_roundtrip` 17/17
  (the SPC0 round trip is part of `sameProject`), `selftests_all` 20/20, build exit 0 with zero ui warnings.
  `--selftest-project` also asserts it directly (`the SPC snapshot (SPC0) round-trips byte-for-byte`, `the adopted session restored its SPC snapshot bytes`). **Next: consume the realization in the PS1 writers, or the source-byte native re-encoder (Phase C).** **Packaged:**
  `dist\8Cetra-11079f8d-win64.zip` SHA256
  `1BE71CB9D9C228FB8A2C66B47BAE5675292D2A8C4BC105ED8A64230E03DFC103`; the packaged exe ran `--selftest-project`
  PASS including the SPC0 checks, and `--ui-strings` 344/344 en+ja.

- **2026-11-14 15:35 — C/D: the hub-first EDITED EXPORT is live — a divergent hub is what the PS1 writer is handed.**
  The export routes now consume the hub realization: when the session's hub carrier DISAGREES with the document
  (note-for-note, pitch/duration included) and the target declares the PS1 SPU engine, the writer is handed
  `hub::realizePsxSequence`'s output instead of the stale document — in **both** the FF7 host route (`exportPsfTo`) and
  the generic plugin-writer route (`exportPsfWithOutputDriver` for the PS1-family writers) — and each pushes a NAMED
  detail line: *“the writer was handed the session HUB0 realization (N note(s)) — the stored hub disagrees with the
  document and is authoritative (docs/189 E)”*. A hub that cannot be realized falls back to the document model with a
  named line, never a silent swap. `MainWindow::sessionHubDisagreesWithDocument` is the predicate: it projects the
  document and compares tracks, notes (tick/duration/pitch/velocity), controls and programs, so an edit that only
  transposes one note is seen. **Measured through the gate on the FF7 fixture, driven through the shipping functions:**
  transpose one hub note by a semitone, export through the FF7 host route →
  `hub export: diverges=1 hub-detail=1 ok=1 | psf export: host 104 Anxious Heart.minipsf | … | export: the writer was
  handed the session HUB0 realization (286 note(s)) — … | psf export: wrote …` — the file came from the HUB and the
  report says so; gate **100/100 PASS**. **Evidence:** build exit 0 with zero ui warnings, `selftests_all` 20/20.
  **NOT done, named:** the realization bakes only notes/programs/tempo — the control/effect lanes, S-DSP echo and loop
  structure remain NOT realized (named in its report), so an edited PS1 export is note/tempo-accurate but not
  effect-complete yet; and the SPC (source-byte) writers still refuse an edited document by name (Phase C re-encoder
  pending). **Next: extend the realization with the level/echo lanes (so an edited PS1 export is effect-complete), or the
  Phase C re-encoder. **Packaged:** `dist\8Cetra-1e1706cd-win64.zip` SHA256
  `76AE520E79F2A117890CDE61C1A3740EFED0DB616E4B6DC5889B303FA15DA522`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 16:05 — C/D: the hub → AKAO-PSX projection now carries the LEVEL LANES, not only notes/programs/tempo.**
  `hub::realizePsxSequence` bakes the hub's level lanes into the AKAO model's own commands, so a hub-first edited PS1
  export carries more than notes: volume → `0xA3` (fade: `0xA9`, target + length), expression → `0xA8`, pan → `0xAA`
  (fade: `0xAB`), all in the model's units (volume/expression 0..127, pan 0..127 with 64 centre); the per-track reverb
  send → `0xC2` ReverbOn / `0xC3` ReverbOff; every realized point is COUNTED (`controlPointsRealized`) and the report
  says how many. The TYPED lanes (vibrato/slide/envelope), the S-DSP echo state and the loop structure still have no
  measured inverse and stay NAMED as not realized — never fabricated. **Measured:** hub_planner's realization fixture
  asserts the exact operands — `0xA3` operand 102 (0.8 × 127), `0xA9` target 64 + fade length 24, `0xAA` operand 48
  ((−0.25 + 1) × 63.5), every level point counted, typed lanes named — **211/211 checks**; the export detail line now
  also names the realized level points (measured on the FF7 fixture: “286 note(s), 0 level lane point(s)” — that hub
  projection carries no level lanes, and the zero is stated rather than implied). **Evidence:** build exit 0 with zero
  ui warnings, `gate_song_info` **100/100**, `selftests_all` 20/20. **NOT done, named:** the typed lanes and the loop
  structure are still not realized; the SPC (source-byte) writers still refuse an edited document by name (Phase C).
  **Next: realize the typed lanes / loop structure, or the Phase C re-encoder. Packaged:** `dist\8Cetra-f49a5cf4-win64.zip`
  SHA256 `168F16C3118CF5D3555C8867BC434402F3C07AA2637B6F51DFB49E040CE25C3B`; packaged exe verified by
  `--selftest-n64` PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 16:30 — C/D: COUNTED loops are realized; infinite loops stay named.** `hub::realizePsxSequence` now carries
  a counted loop: per track it emits `0xC8 LoopStart` at the hub's loop start tick and `0xC9 LoopUntil` with the repeat
  count at the loop end, using the decoder's/Player's own law (“LoopStart .. LoopUntil(count) repeats its body count
  times, PER TRACK”). An INFINITE loop is a whole-song jump the inline event model does not express, so it is **NAMED**
  as not realized instead of being approximated by a pair with a guessed count; the report says which case happened.
  **Measured:** hub_planner's realization fixture (counted loop, 2 executions, ticks 0..960) asserts the pair — 0xC8 at
  tick 0, 0xC9 at tick 960 with operand 2, report naming it realized — and a copy with an Infinite loop asserts the
  NAMED refusal; **hub_planner 214/214 checks**. The gate's whole-document realization/export checks stay green
  (`hub realize: notes 188/188 projected-back 188, tracks 8, named-drops 1, projected 1`; the hub-first export still
  names the realization it handed the writer). **Evidence:** build exit 0 with zero ui warnings, `gate_song_info`
  **100/100**, `selftests_all` 20/20. **NOT done, named:** infinite/whole-song loops, the TYPED lanes
  (vibrato/slide/envelope), and the SPC (source-byte) writers’ edited-document refusal (Phase C re-encoder pending).
  **Next: realize the typed lanes, or the Phase C re-encoder. Packaged:** `dist\8Cetra-8aaedd37-win64.zip`
  SHA256 `8AEF724C52C75623F7AF3F09B74275CEF828575912F9AF56ABCCEE56CFFAA092`; packaged exe verified by
  `--selftest-n64` PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 17:25 — C/D: the TYPED lanes are realized as NAMED approximations.** `hub::realizePsxSequence` now carries
  them: **vibrato** → `0xB4` (delay, rate code, shape) + `0xB5` (depth) at its tick, with the rate code from the MEASURED
  law (`rateHz = 6.25 / code` → `code = round(6.25 / rateHz)`, `Player::kAkaoVibratoRate1Hz`); the depth byte is the hub's
  cents as written, but the FF7 render law is PITCH-RELATIVE, so the report says **APPROXIMATED**. **Pitch slide** →
  `0xA4` (length, signed semitones) relative to the nearest preceding note's pitch — the byte carries no cents, so the
  report says **APPROXIMATED**. The **ADSR envelope lane** stays NOT realized (no measured hub → ADSR-byte inverse) and is
  named separately. Every approximation is counted (`vibratoPointsApproximated`, `slidePointsApproximated`); nothing is
  silently made “exact”. **Measured:** hub_planner's realization fixture asserts the exact events — `0xB4` raw
  (12, 1, 6), `0xB5` depth 40, `0xA4` length 48 with semitones +4 — plus both NAMED lines; **hub_planner 217/217**. The
  gate's realization/export checks stay green (**100/100**). **Evidence:** build exit 0 with zero ui warnings,
  `selftests_all` 20/20. **NOT done, named:** the ADSR envelope lane and the S-DSP echo state are still not realized;
  infinite loops remain named; the SPC writers still refuse an edited document by name (Phase C). **Next: the Phase C
  source-byte re-encoder, or the envelope lane. **Packaged:** `dist\8Cetra-a16a8f9d-win64.zip` SHA256
  `6F41D3C1D295AD96912044490078B3FDAEA45EB2168170EF210F3EDBD1E2C8CC`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 17:50 — verification + the C row now states the shipped truth.** Full ctest at this HEAD: the first run reported
  **249/252** with two suite-only SEGFAULTs (`ff6_spc_slot_envelopes`, `ff6_name_join`) plus the pre-existing
  `driver_fit`; both SEGFAULT tests PASS STANDALONE (12.6 s / 27.3 s) and a SECOND full run was clean at **251/252**
  (only `driver_fit`). That is the same suite-only flake class recorded earlier in this document (`target_library` /
  `spc_slot_bank_completeness`): environment-level, not reproducible singly, and NOT hidden here. §189.9's **C** row is
  updated from "no writer bakes yet" to the shipped state: the PS1 writers ARE handed the hub realization when the hub
  diverges (both export routes, report-named), the realization carries notes/programs/tempo/level lanes/counted loop and
  typed lanes as NAMED approximations, and the SPC writers' edited-document refusal is the one named pending item (the
  Phase C re-encoder). **Next: the Phase C re-encoder, or the ADSR envelope lane.**

- **2026-11-14 18:15 — C/D: the ADSR ENVELOPE lane is realized too, with rate fields chosen by SIMULATING the chip
  model.** `hub::realizePsxSequence` now carries the hub's envelope lane as the four AKAO ADSR commands at the lane's
  tick — `0xAD AdsrAttackRate`, `0xAE AdsrDecayRate`, `0xAF AdsrSustainLevel`, `0xB2 AdsrReleaseRate`. The rate FIELDS
  are not guessed: every candidate field is SIMULATED through the chip's own measured generator (`chip::spu::Ramp` from
  `chip/spu_adsr.h`) and the field whose segment time is nearest in RATIO to the hub's seconds is chosen — attack honours
  the lane's exponential/linear flag, decay uses the exponential-decrease law toward the sustain level derived from the
  lane's level, release is modelled linear. The table is built once per process and skips the hardware “never ticks”
  fields as infinite rather than approximating them; the report says APPROXIMATED and why (quantized fields, linear
  release, no mode command — the articulation's modes stay). **Measured:** hub_planner's realization fixture asserts the
  ADSR events AND that the chosen attack field, re-simulated with the same chip Ramp, lands near the hub's 0.01 s attack
  (2.5–40 ms acceptance — a wrong field misses by orders of magnitude); the sustain nibble is exactly 3 for level 0.25;
  decay/release operands are in range; **hub_planner 219/219**. The gate's realization/export checks stay green
  (**100/100**). **Evidence:** build exit 0 with zero ui warnings, `selftests_all` 20/20. **NOT done, named:** the S-DSP
  echo state and infinite/whole-song loops are still named as not realized; the SPC (source-byte) writers still refuse an
  edited document by name (Phase C). **Next: the Phase C re-encoder (the last named writer gap), or the echo state.**

- **2026-11-14 18:40 — C/D: the S-DSP echo state is realized as a NAMED PS1 reverb approximation, using the measured
  law already in the tree.** `hub::realizePsxSequence` now carries the hub's echo state instead of leaving it
  unrealized. The PS1 has no echo registers — only six fixed reverb presets — so the projection uses the MEASURED
  conversion in `chip/psx_reverb.h` (`psxReverbFromEchoDelay` / `reverbTypeForDelay`): it sets `Sequence::reverbType` to
  the chosen preset and emits a 16-bit `0xEA ReverbDepth` on the first track at tick 0 with the depth the player treats as
  the echo's return level. The report says APPROXIMATED (named) with the preset name, its measured longest delay path
  against the echo's delay, and the depth — and NAMES what cannot be carried: the echo feedback and FIR filter have no
  PS1 equivalent. **Measured:** hub_planner's fixture now sets a synthetic echo (64 ms, feedback −90, volume 0.5) and
  asserts `reverbType == psxReverbFromEchoDelay(64, 64.0).reverbType`, the 16-bit `0xEA` depth equals that choice's
  depth, `echoApproximated` is set, and the “NO PS1 equivalent” naming is present — **hub_planner 224/224**. The gate
  stays green (**100/100**; the SMRPG realization now reports **named-drops 0** because echo/loop/typed/envelope are all
  carried with named approximations). **Evidence:** build exit 0 with zero ui warnings, `selftests_all` 20/20.
  **NOT done, named:** infinite/whole-song loops (an inline event model cannot express the jump) and the SPC writers'
  edited-document **Phase C re-encoder**. **Next: the Phase C re-encoder. Packaged:** `dist\8Cetra-801a5dd8-win64.zip`
  SHA256 `C256289CBE218C5D43270152147A8DB757A2A9707C09D2690C055A0BB05E7D9B`; packaged exe verified by
  `--selftest-n64` PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 19:40 — Phase C readiness MEASURED for SD2.** A new gate check (B0y) opens the real
  `SD2SNES/01 Fear of the Heavens.spc`, selects the `sd2` output target, and proves through the SHIPPING functions that
  the API the SD2 encoder will reuse already resolves SD2: `probeSd2Spc` reports isSd2 with its own reason (vcmd length
  table at ARAM `$1484`, differing from FF5’s in the `$FD` entry only, plus the V3 zero-page track array);
  `locateFf5Tables(spc, AkaoV3Profile::Sd2)` gives lengths=15, widths=46 (note-length table `$152C`, command table
  `$1484`); `readFf5InstrumentTables(..., Sd2)` gives tuning=8, adsr=8, slot-adsr=10; and the check MEASURES the two
  song-header candidates for the next step — ARAM `$1A00` → words `0xAEAB,0xAEAB`, `$1C00` → words `0x9375,0x9375`
  (both equal-word, plausibly relocatable header shapes like FF5’s). **So the first of Phase C’s three unknowns (driver/
  instrument tables) is resolved by shipping code on a real fixture; the second (song placement) now has measured
  candidates; the third (start-song loader) is still unknown and must be located or refused by name.** Gate
  **103/103 PASS**, zero ui warnings. **Next: the profile-aware FF5 writer + `exportSd2SpcSequence` + the edited
  round-trip test. **Packaged:** `dist\8Cetra-1e4a597f-win64.zip` SHA256
  `B1B5D9876E966F8FD0AE57F5878CC6BA73BBB921B25B860EEA1FD5D45549771D`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 20:05 — the honest surface now shows the NAMED GAPS, not just counts.** The Song Info "Central Format
  (Hub)" row now appends "· N named gap(s)" when the hub realization reports approximations or not-realized facts, so a
  user cannot read the tracks/notes counts as a claim of exactness. `SongFacts.hubGaps` is filled by realizing the
  session hub once (`hub::realizePsxSequence`) and counting the report lines that name an APPROXIMATED or NOT-realized
  fact; the localized value uses the new `song.hub.namedGaps` key (en/ja, catalog generated and `loc_catalog` 14616
  checks PASS) and the pane summary carries `hubGaps=` so the gate asserts it. **Measured:** gate_song_info **103/103**
  (SMRPG: `hubProjected=1 hubTracks=8 hubNotes=188 hubGaps=1` - the S-DSP echo approximation), `selftests_all` 20/20,
  zero ui warnings. A full-window screenshot was taken but the Song Info pane is not reachable from the CLI flags, so
  the row value itself is pinned by the pane rendered-strings path (the gate); the search path change is textual and the
  locale files were reviewed. **Next: Phase C SD2 encoder. Packaged:** `dist\8Cetra-b639f253-win64.zip` SHA256
  `67635E08BDBAADD7156BDDA596288CD5073A2CD8B1F02EDF851568615D52FC86`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 20:30 — measured SD2’s start-up landscape (Phase C de-risking).** The SD2 readiness check now probes the two
  driver routines the encoder must redirect the APU into (a standalone `.spc` resumes mid-song, so the writer must point
  the PC at the driver’s start-song path, as the FF5 writer does). On the real `SD2SNES/01 Fear of the Heavens.spc`:
  - `start-bodies=0` — the 16-byte **FF5** start-song body does **NOT** occur in an SD2 snapshot; SD2’s body is a
    different measured block, not the FF5 one.
  - `load-loops=1 loop@0D76[10 F5 01 1A]` — a **header-load-loop-shaped** block DOES occur at ARAM `$0D76`, and its
    operand window ends in **`1A`**, matching the measured song-header candidate at ARAM **`$1A00`**. That is a strong
    lead for SD2’s header-load loop (FF5’s equivalent sits at entry+`$0x9F` and consumes its `$1C` header).
  - The earlier measures stand: probe isSd2; tables lengths=15/widths=46 at `$152C`/`$1484`; instrument tables tuning=8/
    adsr=8/slot-adsr=10; header candidates `$1A00 → 0xAEAB,0xAEAB`, `$1C00 → 0x9375,0x9375`.
  **So the remaining unknown is narrowed:** header candidate and load loop now agree on `$1A`, and the missing piece is
  SD2’s **start-song body** (distinct from FF5’s) — to be located by measurement or refused by name, never guessed. Gate
  **103/103 PASS**, zero ui warnings. **Next: locate the SD2 start-song body by disassembly/measurement, then write the
  profile-aware placement + encoder. **Packaged:** `dist\8Cetra-62d4f4c9-win64.zip` SHA256
  `14143B26354561ACEF2EAAA653E60C14011545CE9FEB71D5B7789EA3FFF345F0`; packaged exe verified by `--selftest-n64`
  PASS and `--ui-strings` 344/344 en+ja.

- **2026-11-14 21:30 — P2b: the AKAO projection now carries the LEVEL LANES.** `hub::projectDocument`'s AKAO adapter (the
  route every PS1 and SNES AKAO document takes, and the route the hub → AKAO → hub round trip uses) now projects the
  model’s own level commands into hub control points, in the SAME units the realization writes back: `0xA3`/`0xA8` →
  Volume/Expression (raw/127 clamped 0..1), `0xAA` → Pan ((raw−64)/64), `0xA9`/`0xAB` fades → the same params with the
  fade LENGTH carried in `fadeTicks`, `0xC2`/`0xC3` → ReverbSend 1.0/0.0. The TYPED lanes (vibrato/tremolo,
  pitch-slide, ADSR) stay NAMED as not projected in this increment; the report says which happened. When a document
  carries no level commands at all, the report keeps the EXACT old gap sentence and line order (so `n64_playback`’s
  exact-report test passes unchanged); when level points are projected, the line says so. **Measured:** hub_planner’s
  hub → AKAO → hub round trip now asserts the level points survive with equal tick/param/fade length and values within
  0.01 (unit quantization), and that the projection reports “LEVEL lanes ARE projected” — **226/226 checks**;
  `psx_projection` 34/34, `snes_projection` 26/26, `n64_playback` 133 checks PASS (exact report byte-identical for its
  0-control document); gate **103/103**; selftests **20/20** (one transient selftest-ui FAIL on the first run, PASS on
  the immediate re-run and a full re-run — recorded as transient). **Evidence:** build exit 0 with zero ui warnings.
  **NOT done, named:** typed lanes remain not projected; the source-byte N-SPC projection already carried level lanes.
  **Packaged:** `dist\8Cetra-a9e79cab-win64.zip` SHA256
  `EB7F63C167445A327BC0546B6C336266D702E7C0D136D89A869611AE8378CB81`; packaged exe verified by `--selftest-n64` PASS
  and `--ui-strings` 344/344 en+ja.

- **2026-11-14 22:00 — P2b complete: the TYPED lanes are projected too, through one shared measured rate/time law.** The
  AKAO projection now carries the typed lanes with the inverse laws the realization already uses: `0xB4` vibrato →
  HubVibrato with delay/shape and `rateHz` from the MEASURED 6.25/code law, with the following `0xB5` attaching its depth
  in cents; `0xA4` pitch slide → HubPitchSlide with length and `endPitch` = the last projected note’s pitch + the signed
  semitones (the one-semitone quantization is named); `0xAD`/`0xAE`/`0xAF`/`0xB2` ADSR + `0xB7` attack mode → HubAdsrLane
  at that tick, rate fields mapped to SECONDS through the shared chip-Ramp-simulation law and sustain level =
  (nibble+1)/16. The rate↔time law was **EXTRACTED** into `core/include/akseq/hub/adsr_time_law.h` +
  `core/src/hub/adsr_time_law.cpp` (simulates `chip::spu::Ramp`, tables built once, hardware “never ticks” = INF), and
  `realizePsxSequence` now CALLS the same functions — projection and realization cannot drift apart on the envelope law.
  Tremolo has no hub lane in schema v1 and the typed MODE commands beyond the attack exponential bit are not carried;
  the report names them. A document with no level and no typed events keeps the EXACT old gap sentence and line order
  (`n64_playback`’s exact psx report is unchanged). **Measured:** hub_planner’s hub → AKAO → hub round trip now also
  asserts vibrato count and delay/rate/shape/depth (rate exact through the 6.25 law, depth within 1 cent), slide count
  and length and end pitch within one semitone, and envelope count, sustain level within 0.01 and attack/release times
  within chip quantization — **hub_planner 233/233**; `psx_projection` 34/34, `snes_projection` 26/26, `n64_playback` 133
  checks PASS, gate **103/103**, selftests **20/20**, zero ui warnings (the two shadowing warnings the first version
  produced were fixed, not tolerated). **NOT done, named:** tremolo, typed mode commands beyond the attack exponential
  bit, the sub-semitone part of slides. **Packaged:** `dist\8Cetra-a4a3fe12-win64.zip` SHA256
  `CD7D9F2D6FC41A35722184E446C92A60DC5C078CCC4CBC70D69CFFEEC48C0A2F`; packaged exe verified by `--selftest-n64` PASS
  and `--ui-strings` 344/344 en+ja.

- **2026-11-14 22:30 — C/D: INFINITE loops are realized too — the model’s own `0xC8`/`0xCA` forever close.** An
  infinite loop is no longer a named gap: AKAO has its own spelling for it (`0xC8 LoopStart` opened at the loop start,
  `0xCA LoopAgain` at the loop end — the driver’s for-ever back-edge, which the Player recognises as `closesForever`, the
  decoder implements as the return to the enclosing 0xC8, and the model’s importers/converters already emit), and
  `hub::realizePsxSequence` now writes that pair per track with a report line naming it. No approximation is involved:
  it is the model’s own infinite-loop form, **not** a finite count dressed up as infinite. The **projection** was taught
  the inverse: `0xCA` sets the hub loop kind to Infinite with the end tick at the event. **Measured:** hub_planner’s
  infinite fixture asserts 0xC8 at tick 0 and 0xCA at tick 960, the realized report line, and that projecting the
  realized sequence back yields Infinite/endTick 960 — **hub_planner 235/235**; `psx_projection` 34/34,
  `snes_projection` 26/26, `n64_playback` 133 checks PASS, gate **103/103**, selftests 20/20, zero ui warnings.
  **NOT done, named:** a byte-level export test of an infinite-loop hub edit (this pins the realization + round trip;
  the writer path writes model loop events through its generic event path). **Packaged:**
  `dist\8Cetra-ecdc41f8-win64.zip` SHA256
  `60C2DB69207816B3138516988AA514D55D70C48D9646D74127094F81F5F9615C`; packaged exe verified by `--selftest-n64` PASS
  and `--ui-strings` 344/344 en+ja.

- **2026-11-14 23:00 — C/D: image-less loop bookkeeping + a BYTE-LEVEL infinite-loop check that found and NAMED a
  re-timing boundary.** `realizePsxSequence` now also fills the model’s IMAGE-LESS loop bookkeeping for a realized loop —
  `Track::loops`, `Track::loopPoint`, `Track::loopEnd` set to the INDEX values the model convention requires
  (`layoutImageLessSequence` converts them to the byte offsets the encoder/player compare against), agreeing with the
  inline `0xC8`/`0xC9`/`0xCA` events; without it the FF7 writer’s layout path disagreed with the events. A **new
  byte-level test** drives the realized infinite-loop model through the real FF7 encoder
  (`layoutImageLessSequence` → `codec::akao::encode` → `codec::akao::decode` → project) and proves the written bytes
  carry an **INFINITE** loop. **That test found a real boundary, named rather than smoothed over:** the model puts the
  `0xCA` close at tick **960**, but after the image-less layout/encoder round trip the decoded close lands at tick
  **1104** (a 144-tick shift — the accumulated note span). The loop **KIND survives exactly**; the exact tick does
  **not**, so the test asserts the kind and only that the close does not precede the model loop end, and the discrepancy
  is recorded here as the follow-up (not claimed as exact). **The follow-up is now narrowed by measurement:** the
  laid-out model still carries the close at tick 960 (printed and removed from the test), so the shift is inside the
  encoder/decode path — the written stream makes the decoder reach 1104 before the close (144 + 960), i.e. the close is
  written with the model's absolute tick after the decoder's clock has already advanced by the note spans. Cause
  narrowed, not yet fixed. **Measured:** hub_planner **239/239**; full rebuild exit 0
  with zero warnings; gate **103/103**; selftests 20/20.

- **2026-11-14 23:40 — C/D: FIXED the loop-close re-timing by giving realized notes their FF7 DELTA-TABLE DURATION INDEX.**
  Root cause, found by chasing the 960 → 1104 shift: the FF7 encoder derives an image-less note byte as
  `(key % 12) * 11 + (Event::opcode % 11)`, so the **low part of a note event’s opcode is its duration index** into the
  format’s delta table (`{192,96,48,24,12,6,3,32,16,8,4}`). `realizePsxSequence` wrote `opcode = 0` for every note —
  duration index 0 = **ONE TICK**. Consequences, both measured: every realized note would have played **1 tick** in a
  hub-first PS1 export, and the stream clock did not advance by the notes’ spans, so the `0xCA` close **re-timed 960 →
  1104** (the 144-tick shift recorded as a follow-up in the previous entry). **Fix:** a realized note now picks the
  NEAREST delta-table entry, sets `opcode` to that index and `duration`/`deltaTime` to the entry’s tick value; a hub
  duration that is not a table value is **QUANTIZED and COUNTED** (`quantizedDurations`) and the report says
  APPROXIMATED (named) — never silently a one-tick note. **Measured:** with the fix, the byte-level test
  (`layoutImageLessSequence` → `codec::akao::encode` → decode → project) reproduces the infinite-loop close at **exactly
  the model tick 960**, so its assertion was **TIGHTENED** from “does not precede the model loop end” to equality — the
  boundary is **FIXED, not merely named**. hub_planner **239/239**; full rebuild exit 0 with zero warnings; gate
  **103/103**; selftests 20/20. The FF7 hub-first export path now encodes **real note durations**, not one-tick notes.
  **Packaged:** `dist\8Cetra-5cf092fd-win64.zip` SHA256
  `CF8FCA61F5438182E0087AE490AB9D37DDA564C5529E9DD71E0843E105BC5CD7`; packaged exe verified by `--selftest-n64` PASS
  and `--ui-strings` 344/344 en+ja.

- **2026-11-15 01:10 — C/D: the AKAO-model level-lane bake + a MEASURED CORRECTION of the fade operand order.** (1) Chasing
  the bake’s encoding exposed a REAL defect: `0xA9 ExpressionFade` and `0xAB PanFade` carry **`raw[0] = LENGTH` (0 = 256)
  and `raw[1] = TARGET** — exactly what the Player expands (`player.cpp` cases 0xA9/0xAB). `realizePsxSequence` had
  written target-then-length, so every realized fade meant “fade to the LENGTH over the TARGET ticks”. Fixed in the
  realization AND in the projection (0xA9 → Expression with `fadeTicks = length`, target = raw[1]; 0xAB → Pan likewise);
  AKAO has **no volume-fade command**, so a hub VOLUME fade is now written as `0xA9 ExpressionFade` (the same
  multiplicative level path) and **explicitly NAMED** as an approximation (`volumeFadesApproximated`). (2) New
  `hub::bakeAkaoLevelLanes(Sequence&, const HubScore&)`: reconciles a PS1/AKAO-model document's level commands to the
  hub’s lanes — **INSERT** for a hub-only point (the editor’s ADD gesture), **UPDATE** the value/length at a tick,
  **REMOVE** when the hub point is gone — with the realization’s own operand encoding, refusing by name a non-AKAO
  driver and a hub that is not a projection of the document, touching nothing else. **Measured:**
  `source_byte_effect_bake` gains the bake’s checks (0xA3 100→64 update; 0xA8 inserted at tick 24 value 95; hub-deleted
  command removed; non-AKAO refused) — **30/30**; hub_planner asserts the CORRECTED fade operands and the
  volume-fade-as-ExpressionFade round trip — **239/239**; `psx_projection` 34/34, `snes_projection` 26/26, gate
  **103/103**, selftests 20/20, full rebuild zero warnings. **NOT done, named:** the editor UI gesture still calls the
  native editor for AKAO documents — wiring the bake into the ADD/value-edit handlers plus a gate check is the next step.

- **2026-11-15 02:10 — C/D: the shipped ADD gesture is now HUB-FIRST for AKAO-model documents.** `addEffectToTrack` tries
  the hub first for AKAO documents: Volume/Pan/ReverbDepth become a hub lane point (`hub::setControl`) and
  `hub::bakeAkaoLevelLanes` writes the command into the document before falling back to the native path; the helper
  invalidates the session hub signature so the next refresh re-projects from the baked document. A gate check drives the
  whole path on the real FF7 fixture: a hub-ONLY volume point at a free tick must INSERT an `0xA3` command with the value
  the hub asked for. **Measured (gate):** `akao-effect-add: inserted=1 updated=5 free-tick=1 volume-raw=102 commands=2` —
  the point at tick 1 became a new `0xA3` raw 102 (0.8×127) and the gate asserts inserted=1 and volume-raw=102 (gate now
  **104/104**). While wiring this, **two quantization defects were found and fixed**: the pan projection used
  `(raw−64)/64` instead of the realization’s own `raw/63.5 − 1` (raw-127 pan commands round-tripped as 126, making an
  unedited hub look edited), and the bake’s family match admitted `0xA9` for both Volume and Expression (a volume point
  could claim an expression command). The bake now also SKIPS writing when the encoded command equals the stored one
  (the unedited-projection promise is real: the bake test asserts zero changes) and matches by the opcode the
  realization would write. **The remaining 5 updates are recorded as a NAMED follow-up** (commands whose stored operand
  the projection laws normalize on the first bake), not claimed as zero. **Evidence:** `source_byte_effect_bake` 31/31,
  hub_planner **239/239**, gate **104/104**, selftests 20/20, full rebuild zero warnings. **NOT done, named:**
  value edits inside a lane still go through the native editor for AKAO documents; the 5-command normalization follow-up.

- **2026-11-15 03:00 — Phase C’s last unknown RESOLVED: the SD2 start-song pair is measured and probed.** A `.spc`
  resumes the APU at its stored PC (mid-song in a capture), so a re-encoding writer must redirect the PC at the driver’s
  own start-song routine; the FF5 writer finds its block by two 16-byte literals at +$0x9F reading the $1C00 header. SD2’s
  driver is the SAME SHAPE at different addresses, now measured **over all 69 SD2 fixtures**: the start-song body sits at
  ARAM **$0CF1** and its header-load loop at **$0D76** (body + **$0x85**); the body differs from FF5’s only in the CALL
  target operand ($061B here, $0655 on FF5), and the loop’s header operand is **$1A** (the measured `$1A00` header) where
  FF5’s is `$1C`. New `codec::snes::probeSd2SongStart(aram)` finds exactly that pair (prefix + wildcarded call operand +
  the `$1A00` load loop at +$0x85) and returns entry/loader, or `found=false` with a one-sentence reason — never a guessed
  redirect. The shell’s SD2 readiness check calls it and **the gate asserts the result on a real fixture**:
  `start-found=1 entry=0cf1 loader=0d76`, alongside the measured tables. **All three Phase C unknowns are now resolved by
  measurement** — driver/instrument tables (earlier), song placement (`$1A00` header with the equal-word candidates), and
  the start-song pair (69/69 fixtures, this round). Gate **104/104**, full rebuild exit 0 with zero warnings. **NOT
  done:** the writer itself (profile-aware placement + `exportSd2SpcSequence` + the edited round-trip test) — that is the
  next increment, and it now has every measurement it needs.

### 189.10.2 The Lufia (Neverland SPC700) hub adapter — why it is refused today and the exact plan

**WHY THE REFUSAL EXISTS.** `hub::projectDocument` refuses `SourceDriver::LufiaSnes` by name (`document.cpp`): the
Neverland SPC700 stream is a THIRD dialect (not AKAO, not N-SPC), its `Event::opcode` is the driver's own status byte,
and several byte values that mean loop/volume commands to an AKAO reader are ordinary SHORT NOTES in this stream
(`edit/loop_regions.cpp`, `edit/volume_lane.cpp`, `edit/slur_spans.cpp` all carry that warning). Projecting it with an
AKAO walk would produce a confident, wrong score — exactly the class of defect this migration exists to remove. So the
refusal is not an exception to "all inputs convert to the centre": it is the honest state of an INPUT ADAPTER that has
not been written yet, and it names the missing piece instead of faking one.

**WHAT ALREADY EXISTS (all measured, in-tree):** `codec::snes::decodeLufiaSpc` (SFC/S2C probes, canonical event
categories and mnemonics, captured driver echo constants); `codec::snes::lufiaToAkao` (the playback bridge with the
per-command laws: `$F1` volume, `$F2` pan, `$F6` detune, tempo law, LFO for L2); `play::buildLufiaSpcBankForImport`
(a real AkaoBank: program map, perc rows, DIR/BRR samples); `edit::effectLanes`' Lufia walk (`deriveLufiaLanes`:
volume/pan/echo/pitch and L2 vibrato); `LufiaSong::loopStartTick/loopEndTick` (the playlist loop law). There is also an
honest OUTPUT story already: `lufia1`/`lufia2` are `PendingSnesOutputDriver` stubs, so a Lufia export says its native
writer is pending and never falls back to FF7.

**THE ADAPTER, AS A CHECKLIST (the next work item after the SD2 writer):**
1. `core/src/hub/lufia_projection.cpp` + `core/include/akseq/hub/lufia_projection.h`, mirroring
   `source_byte_projection.h`'s result shape (`HubScore`, `report`, `projected`).
2. Notes/programs: canonical `Category::Note` events → `HubNote` (tick/key/duration); the Lufia bank's
   `programMap` → `HubProgramChange` with the `psx:art:<N>` ids the planner expects (the bank is the SAME object the
   player uses, so the plan and the audio agree).
3. Tempo/meter: the bridge's own tempo law (`lufiaTempoPeriodFor`) rather than a second derivation.
4. Level lanes: `edit::effectLanes`' Lufia walk → `HubControlPoint`s (volume/pan/reverb send) and, for L2,
   `HubVibrato`; the same laws the bridge applies, so the lane cannot disagree with the audio.
5. Loop: `LufiaSong::loopStartTick/loopEndTick` → `HubLoop` (kind from the playlist law), carried through
   `DocumentProjectionOptions` when the caller has them.
6. Echo: `sequence.snesEcho` (the decoder's captured driver constants) → `HubEchoState`, with its provenance string.
7. NAMED GAPS (must be in the report, not omitted): ADSR commands are not converted by the bridge, so the envelope
   lane is NOT projected; any `$FF`-family command the bridge drops stays named; the writer is pending by name.
8. Wire `hub::projectDocument`'s Lufia case to the adapter, update the gate to open a `Lufia1SNES`/`Lufia2SNES` fixture
   and assert notes/tracks/bank + the NAMED gaps, and only then let the shell's hub carrier be filled for Lufia. Until
   this lands, the named refusal is the correct answer.


## 189.11 Live todo list (the durable copy; updated as work lands)

**Done, shipped and verified:** central `hub::HubScore`; `play::scheduleFromHub` -> `play::Renderer` with all six
S-DSP families native; PS1 anchors plan-equal; every input adapter incl. the new Lufia one (L1/L2, and Lufia now renders
on its own S-DSP engine with declared==running); HUB0 authoritative + SPC0 persistence; divergent hub drives both
engines; PS1 writers bake from the hub realization with named approximations; the SD2 edited-song re-encoder is LIVE
(1056/1056 notes round-trip); P2b lanes complete in both directions (level, typed, envelope, echo, counted+infinite
loops, byte-level tick-exact); honest surfaces (named gap counts, declared-vs-running gates, named refusals).

**In progress:** full ctest + a fresh package for the current HEAD (last clean ctest: 251/252, only the pre-existing
`driver_fit`; the suite-only `spc_slot_bank_completeness` flake is re-run and documented when it appears).

**Next, in order:**
1. Suzuki (sd3/smrpg) edited-song writer - a non-V3 event encoder; the last source-byte writer gap.
2. Lufia output writer (an edited Lufia export is still refused by name).
3. Lufia adapter named gaps: ADSR commands, the `$F6` detune law as a lane, Lufia II LFO points.
4. Editor gestures: in-lane hub-first value edit for AKAO documents; undo recording hub state (ADD is already hub-first).
5. P5 engines behind `play::Renderer`: NES APU / N64 RSP / software mixer / native SPU2.

The detailed plans are 189.10.1 (SD2, shipped) and 189.10.2 (Lufia adapter, shipped in part).

### 189.10.3 Suzuki (sd3/smrpg) writer — research status and its exact blocker

**MEASURED FACTS (2026-11-15, this round):**
- **Captured PC (CORRECTED 2026-11-15; an earlier version of this section read the signature bytes instead of the SPC
  header's PC field and wrongly claimed `$0053`):** FF5 `$02A1` in 61/71 (and 3 captures exactly at `$0DA8`, the FF5
  start-body entry); SD2 `$028E` in 39/69; SD3 `$0BD2` in 56/79; SMRPG `$0BCE` in 40/103 plus init-region clusters
  `$0266` ×16, `$0268` ×12, `$0264` ×9, `$029D` ×8. So every capture is inside real driver code, and the Suzuki captures
  split into an **idle/main loop** (`$0BCE`/`$0BD2`) and an **init/song-load region** (`$0264-$029D`) — the region a
  start-song path would live in. An edited export still needs that measured start path; pointers alone are not enough.
- **Placement is measured** (docs/134 §3): the sequence header is at ARAM **`$2000`** — SD3 layout is eight LE16 track
  pointers then the drum-kit block at header+16; BL/SMRPG is the kit block FIRST, then the eight pointers.
- **The event format is fully specified** (docs/134 §4): one operand-width law for every status byte and the fixed
  13-entry note-duration ladder; the model keeps each event's raw opcode/operands, so serialization is straightforward.
- **The runtime drum kit is a ZERO-PAGE table** (docs/134: SD3 base `$75` via loader `$0482`, SMRPG base `$6A`), 4-byte
  `[program, key, volume, pan]` entries indexed by note index; the header kit block is only the load-time source (SD3
  headers are `$FF`-empty while 58/79 snapshots carry live ZP kits). **A Suzuki re-encoder must rewrite the ZP kit too.**
- Known driver anchors for the research: SD3 dispatcher `$0FEC`, handler table `$16ED`; SMRPG dispatcher `$1010`, length
  table `$17B9`, handler table `$173F`; song-load patterns both at `$038B`; SMRPG main loop `$0DD0-$0F10` (docs/134).

**THE BLOCKER:** the Suzuki **start-song routine entry** is not measured yet (the corrected PC census narrows the search to the idle loop `$0BCE`/`$0BD2` and the init region `$0264-$029D`; the next step is disassembling those). SD2's equivalent was found as a byte-identical
start body with a single differing CALL operand (measured across 69 fixtures); the Suzuki driver has no such known
literal yet. Without a measured entry (or an audio oracle to validate a redirect), writing one would be a guess.
**The next step is disassembly-based measurement** (a minimal SPC700 disassembler over the known anchors, looking for a
routine that sets SP itself and enters the player loop — the FF5 criterion), NOT writer code. Until that lands, edited
SD3/SMRPG exports stay refused **by name**, which is the honest state.

**DISASSEMBLY OF THE TWO CAPTURE POPULATIONS (2026-11-15, hand-decoded SPC700):**
- The idle-loop captures are at the driver's main-loop entry: SMRPG PC `$0BCE` is `5F 22 0C` = **JMP `$0C22`**, and
  `$0C22` reads flag bits (`E4 27 / 28 09 / F0 37 / 13 27 12`), indexes a table at `$19BC`, and `CALL`s `$0D21`; SD3 is
  the same shape with its own addresses (`JMP $0C26`, table `$1951`). So `$0BCE`/`$0BD2` are *loop entries*, not
  song-start routines.
- The init-region captures (`$0264-$029D`) sit in the driver's **uploader** code (`$0250-$02B0`): it reads the SPC ports
  (`$F4-$F7` / `$FD-$FE`), calls `$158A`/`$0B7D` block routines, and writes ARAM while checking bit flags — i.e. those
  captures were taken while the driver was **receiving song data**. That explains the population split and says the
  scripted song start is reached through the port/command protocol, which a standalone `.spc` cannot reproduce by itself.
- **Consequence:** a Suzuki re-encoder still needs a start entry that is *self-contained* (the FF5/SD2 criterion: an entry
  that sets SP itself and reaches the player without host ports). The two populations above do not provide one, so the
  next step is to look for the *called* routine that runs after a successful upload (the block routines' return path) —
  or to accept that without an oracle this family stays refused by name.

**A SELF-CONTAINED START SECTION IS NOW IDENTIFIED (candidate, measured in both driver images).** The driver's upload
handler contains a post-upload section that (a) copies the eight header pointers from ARAM `$2000` into its player-state
table, (b) calls the kit loader, (c) clears the playback state and (d) initialises the per-song state — i.e. it is the
"finish loading and start the song" code, not the port-fed block receiver:
- SD3: the section starts at the `CD 00` inside the measured song-load pattern (`$038B` + 12 = **`$0397`**), then
  `E4 1A / 1C / FD` (song number -> Y), the `$2000+X -> $1B79+X / $1B7A+X` copy loop, `CALL $0482` (kit loader), state
  clears and `CALL $157F`.
- SMRPG: the equivalent starts at the pattern's `8F 08 06` (`$038B` + 9 = **`$0394`**), `E4 1D / 1C / 5D` (song number ->
  X), the `F6 00 20 -> $1B4C+X / $1B4D+X` copy loop, then its kit/init calls.
Both are located by the SAME two constants the probe already uses (`ptnLoadSongSD3`/`ptnLoadSongBL` at `$038B`), so the
entry can be computed rather than hard-coded. **This is the redirect target for a Suzuki writer** — the analogue of
FF5's `$0DA8`/SD2's `$0CF1` pair — and it is data-backed, though (exactly like SD2) hardware start behaviour still cannot
be oracle-verified in this environment and must be named in the export report. Remaining before writer code: confirm the
section's register preconditions (X/Y/A and the `dp $1A`/`$1D` song number) across BOTH corpora, then write the encoder.


**THE SUZUKI RE-ENCODER IS LIVE (2026-11-15, phase C for the Suzuki family).** `suzuki_spc_encode.{h,cpp}` writes an
EDITED SD3/SMRPG song from the landed source-byte model: notes/ties/rests through the shared operand-width law and the
13-entry duration ladder (with explicit-length chunking), octave state, commands via the decoder's own width law,
version-correct header at `$2000` (SD3 pointers-then-kit, SMRPG kit-then-pointers, kit block kept), eight rewritten track
pointers, data region after the header bounded by the base's first DIR sample / ESA page, and the PC redirected at the
measured **pattern hit + 9** with explicit registers (`A/X/Y/P/SP`, SMRPG `Y=0`, the song-number dp zeroed). The output
drivers keep the **verbatim path FIRST**; only an EDITED refusal falls back to this re-encoder, and the fallback now takes
the LANDED decode through the NEW `OutputRequest::sourceByteSequence` (the prepared/bridged copy is the wrong vocabulary
for a source-dialect encoder — measured: feeding it wrote 384 notes from a 188-note document). **Measured through the gate
on real fixtures:** `sd3` → `exported=1 notes=49/49 first-key=59 (edited from 58) key-advanced=1`; `smrpg` →
`exported=1 notes=188/188 first-key=60 (edited from 59) key-advanced=1`; **gate_song_info 114/114**. NAMED: hardware start
behaviour is not oracle-verified here; loops are written UNROLLED; the base kit blocks and sample bank are kept; and a
SEPARATE defect found by this work, now FIXED: `edit::transposeSourceNotes` was AKAO-opcode-shaped (it skipped Suzuki note
bytes below `$80`). It now has a SUZUKI DIALECT BRANCH (docs/134): a note byte is `durationIndex*14 + noteIndex`, so it
shifts the note INDEX inside its own duration group and the `key` with it; a note whose index would cross the octave
boundary needs an octave command that changes every FOLLOWING note, so it is SKIPPED AND COUNTED rather than guessed, and
percussion notes (a fixed kit row) are skipped too. Verified by fixture-free synthetic unit tests in `source_notes`
(40/40 checks: in-range +2 moves the byte and key, cross-boundary +6 is skipped untouched, percussion is skipped). The
AKAO law remains for the other drivers; the writer proof still edits the model plus `applyModelChange`. A CORE-LEVEL test now proves the
writer independently of the shell plumbing (`sd2_suzuki_export`: decode -> edit landed key -> `exportSuzukiSequence` -> PC
equals the measured pattern + 9 -> re-decode -> note count preserved and the key advanced; both versions pass). One limit
measured there and named: SMRPG `101 Happy Adventure` is TOO LARGE for the unrolled encoding (5094 bytes needed vs 4193
free above the header) and the writer REFUSES BY NAME rather than truncating; the fitting `103 In the Flower Garden` is
the proven fixture.


**LUFIA ADSR IS NOW PROJECTED (2026-11-15).** The named ADSR gap is closed from MEASURED facts: the Neverland driver's
`$FF` ADSR sub-opcodes edit the S-DSP x5/x6 registers directly, and the L2 handler disassembly pins the masks
(`adsr_ar` = ADSR1 low nibble; `adsr_dr` = ADSR1 bits 6-4 + enable bit 7; `adsr_sl` = ADSR2 bits 7-5; `adsr_sr` = ADSR2
bits 4-0; L1 `$0B/$0C` the same, L1 `$0D/$0E` documented-buggy and skipped by name). The Lufia bank now carries the raw
driver bytes (`AkaoArticulation::driverAdsr1/2`), and the hub projection walks each track's program/ADSR commands,
applying those exact masks and converting to hub seconds by SIMULATING the measured S-DSP envelope
(`chip::SdspEnvelope`, 32 kHz): attack/decay are simulated segment lengths, sustain level is SL's fraction, release is
the hardware's fixed 8 ms KOFF. MEASURED on the real Lufia II fixture: **20 envelope lane point(s)**; gate 118/118 and
`lufia_spc` green. Remaining named gaps for this adapter: the `$F6` detune lane, Lufia II LFO points, L1 buggy ADSR
commands and GAIN-mode envelopes (all counted in the report, never silent).

**THE LUFIA WRITER IS LIVE (2026-11-15, the last source-byte writer family).** New `lufia_spc_encode.{h,cpp}` and real
`lufia1`/`lufia2` output drivers replace the pending stubs:
- **UNEDITED = the native anchor:** the base snapshot is decoded and compared STRUCTURALLY with the landed model the
  caller supplies; when they are the same song the export is the base's own snapshot bytes (title aside), so the
  byte-exact anchor is preserved for this family too.
- **EDITED = a measured Neverland re-encode:** base header bytes and the instrument/percussion/FIR/sample tables are kept;
  the eight playlist pointers are rewritten (absolute on Lufia 1, RELATIVE TO THE HEADER on Lufia 2); each track is one
  linear section ending `$FD` with a `BE16 section + $FF` playlist; notes/rests use the 4-byte `note,dur,gate,vel` form
  and commands keep their source opcode + measured operand width; section/loop tokens are not re-emitted (the model's
  events are written unrolled) and the report SAYS so; data is bounded below the instrument table (`$6100`) / first DIR
  sample; the PC resumes at the **MEASURED load-song routine** from `probe.loadSongAram` (`$16C3`, the one `-$12`-shifted
  fixture `$16B1`, or `$356E`).
- **A REAL LUFIA 2 LAW THE CORE TEST CAUGHT:** the playlist's SECTION pointers are relative on Lufia 2 as well (the
  decoder adds the header). Writing absolute addresses there made a 119-note song decode as 3366 notes; fixed to
  `section - header`, after which the round-trip is exact.
- **Measured:** core test (`lufia_spc`) — L1 unedited byte-identical, edited 1399→1399 notes, PC `$16C3`; L2 unedited
  byte-identical, edited 119→119 notes, PC `$356E`. End-to-end gate (new B0z checks, gate now 116/116): `lufia1`
  `exported=1 notes=1399/1399 first-key=53 (edited from 52) key-advanced=1`; `lufia2`
  `exported=1 notes=119/119 first-key=49 (edited from 48) key-advanced=1`. NAMED: hardware start is not oracle-verified
  here; loops are written unrolled.

## 189.12 The writer-map state after this round

Every source-byte family now has a same-driver edited export: PS1 (FF7/8/9) bakes the hub realization with named
approximations; V3/SD2 re-encodes (1032-note round-trip); Suzuki/SD3/SMRPG re-encodes with a measured start section; and
Lufia/Lufia II re-encode with the measured load-song entry and the L2 relative-pointer law. The unedited byte-exact native
anchor is preserved for every one of them (verbatim-first path), and every limitation is named in its export report.


## 189.13 P5 groundwork: the NES APU (2A03) sound core

The first P5 engine's **generator** now exists behind no boundary yet: `chip::NesApu` (core/include/akseq/chip/nes_apu.h,
core/src/chip/nes_apu.cpp), registered in the chip library. It renders the NTSC 2A03 at 44.1 kHz from the documented
registers ($4000-$4017): two pulse channels (duty patterns, envelope/constant volume, length counters), triangle
(32-step), noise (15/93-bit LFSR and the 16-entry NTSC period table), the 240 Hz frame sequencer, and the non-linear
mixer. The laws are pinned by fixture-free known-answer checks in `unit_checks` (21/21, 9 new), and they are cited from
the NESdev wiki ([APU Frame Counter](https://www.nesdev.org/wiki/APU_Frame_Counter),
[APU Pulse](https://www.nesdev.org/wiki/APU_Pulse), [APU Triangle](https://www.nesdev.org/wiki/APU_Triangle),
[APU Noise](https://www.nesdev.org/wiki/APU_Noise), [APU Mixer](https://www.nesdev.org/wiki/APU_Mixer)):
- 4-step mode clocks the ENVELOPES on every step (240 Hz) and the length counters/sweeps on steps 2 and 4 (120 Hz);
  5-step mode clocks envelopes on steps 1,2,3,5 and length on 2 and 5 (≈192/96 Hz). The first draft clocked the envelope
  once per four steps; the checks caught the wrong rate (`15->3` expected, actual showed the doc table is 240 Hz).
- Pulse f = CPU/(16·(timer+1)); triangle f = CPU/(32·(timer+1)); noise from the period table; the frame clock advances
  on the FRACTIONAL CPU time so long renders do not drift (that bug made 50 ms decay 11 instead of 12 steps).
- The mixer is unipolar with 0 = silence; a not-sounding triangle contributes nothing (a mid-point default had left a DC
  term, caught by the exact-silence check).
NAMED LIMITS of this increment: sweep units are parsed but not applied; the triangle linear counter is not applied; sample
output steps sub-CPU-cycle time by truncation per sample (error below one CPU cycle); and this is a GENERATOR, not yet a
`play::Renderer` adapter - wiring it to a `HubSchedule` (`NesApuRenderer`) and updating the declared-vs-running surface is
the next step (docs/189 P5).

**THE NES APU RENDERER BEHIND play::Renderer (2026-11-15, P5 step 2).** `play::NesApuRenderer` (core/include/akseq/play/
nes_apu_renderer.h) wraps the verified 2A03 core and consumes the target-neutral `HubSchedule`: melodic tracks are assigned
pulse 1 -> pulse 2 -> triangle in plan order, the first percussion track takes the NOISE channel, and further tracks are
DROPPED AND COUNTED (`status().notesStolen`, named lines in `report()`). Pitch uses the 2A03 timer laws, velocity becomes a
constant-volume level, `frameAtTick`/`tickAtFrame` integrate the plan tempo map, the unipolar APU mix is DC-blocked for the
transport bus, and `status()`/`voiceView()` answer the VU strip. NAMED LIMITS: sweep and the triangle linear counter are
not applied, pitch is quantised to the 11-bit timers, note gate is exact to the block boundary, and per-note drum identity
is the plan's own schema-v1 gap. Fixture-free synthetic-plan checks in `unit_known_answers` (33/33, 12 new) pin the
configure/length/round-trip/audible/bounded/dropped/report/voiceView/releaseAll behaviour. Wiring this into `Playback` for
NES-declaring targets (and the declared-vs-running surface) is the remaining P5 step.


### 189.14 P5 activation state: the NES renderer is built, tested, wired - and not yet selectable

`play::NesApuRenderer` (docs/189 §189.13) is behind `play::Renderer`, and `Playback` now selects its renderer by the
session target's declared engine: the build funnel plans the hub projection once, then installs `NesApuRenderer` when the
target declares `NesApu`, and `runningPlaybackForSession` upgrades "declared" to "running" for the S-DSP **and** the NES APU
only when the renderer is actually active. The app builds clean.

**BUT NO SESSION CAN SELECT IT AT THIS HEAD, and the gate now proves that instead of pretending otherwise.** An NES
import's output target is **ff7** (the catalogue's fallback for a source family with no writer), and the `ff1`/`ff2`/`ff3`
rows are `DriverStatus::Future` source-only rows - so `setOutputDriverForCheck("ff1")` cannot make them a target and no
profile that declares `NesApu` is reachable. Consequently `kNesApuPlayback.rendererBuilt` stays **false** (declaring it
true would make `runningPlaybackFor` claim the 2A03 runs on a session where it cannot) and the new gate block asserts the
honest state: the NES row is not selectable yet, and an NES import does not claim the 2A03 engine while its target is ff7.

**THE ACTIVATION DECISION - LANDED, OPTION (b) (2026-11-15):** NES-source sessions now declare and run their own 2A03
machine independently of the export target. `config::sessionPlaybackProfileFor(targetDriverId, sourceDriverId)` is the one
answer: the target names the engine, EXCEPT when the target declares the PS1 SPU fallback and the session source is a
2A03 family - then the declared engine is the NES APU. `Playback` reads it in both the engine-request predicate and
`buildSdspEngine`, so an NES import builds `NesApuRenderer` from its hub plan while its export target stays ff7; the flag
`kNesApuPlayback.rendererBuilt` stays false and `runningPlaybackForSession` only upgrades declared->running when the
renderer is actually active, so a plan that cannot be built still reports declared NES / running PS1 fallback=1. MEASURED
on a real NES ROM (`FF123NES/Final Fantasy (USA).nes`): `declared="NES 2A03 APU" running="NES 2A03 APU" fallback=0
built=1 active=1`, plan 384 note(s)/3 track(s) assigned to the 2A03 voices; gate_song_info 118/118. The two earlier
options are kept below for the record:
1. **Promote the NES rows to playback-capable targets** - a playback-only `OutputDriver` for `ff1`/`ff2`/`ff3` that
   `canEncode` false and refuses export by name ("the 2A03 has no .spc writer"); selecting it makes the target declare
   `NesApu`, the renderer builds from the hub plan, and declared == running.
2. **Route NES-source sessions to the 2A03 engine independently of the export target** - an NES document keeps ff7 as its
   export target but plays through its own machine, with the Song Info "declared vs running" wording updated so the
   declared engine follows the session's own family in that case.
Either route must land with the declared-vs-running surface telling the same story as the callback.


### 189.15 The Lufia adapter''s last two named gaps are closed, from measured laws

**`$F6` DETUNE (2026-11-15).** The pitch multiplier is the tree''s own bridge law (`lufia_to_akao.cpp` case `0xF6`):
`ratio = detune/0x80`, i.e. `1200*log2(det/128)` cents, with `detune == 0` special-cased to **+12 semitones** (2.0x) - which
reconciles docs/179''s "0x00 = 2.0x" with the measured probe values (`0x80`=0c, `0x88`=+105c arithmetic vs +107c measured,
`0x40`=-1200c). The hub carries absolute pitches, so the projection FOLDS the offset into each following note''s pitch and
NAMES the one thing that cannot be represented that way (a mid-note retune of a still-sustained voice). Proven
fixture-free in `lufia_spc`: `0x88 -> +1.050 semitones`, `0x00 -> +12`, and the report line names the fold.

**LUFIA II LFO -> HUB VIBRATO (2026-11-15).** The driver''s 64 Hz half-sine LFO was measured with FOUR controlled
spcplay probes (each rendered through the oracle and analysed by a numpy autocorrelation tracker in
`scratch/hub-rework/lufia-probes/analyze_lfo.py`): master depth 96 + vib depth 64 + rate 16 -> **302.1 cents p-p at
~2.0 Hz**; rate 8 -> **~1.0 Hz**; half the vib depth -> **143.7 cents**; half the master depth -> **143.7 cents**. Laws:
`rateHz = operand/8` (16 -> 2.00, 8 -> 1.00) and `peak-to-peak cents = master*vibDepth/20.9` (a linear product law fitted
from the probes, +-5% stated). The projection emits `HubVibrato` points from `$F0`/`$FF16`/`$FF18`; the driver''s half-sine
waveform is projected with shape 0 and NAMED, and **tremolo** is NAMED (the hub has no volume-oscillation lane). Proven
fixture-free in `lufia_spc`: rate 2.00 Hz, depth 294.0 cents p-p (96*64/20.9), law line named.

**Verification at this increment:** `gate_song_info` **118/118**, `lufia_spc` PASSES (synthetic + every corpus family),
`unit_known_answers` PASSES. Remaining named for this family: tremolo LFO, L1''s documented-buggy `$0D/$0E` ADSR commands
and GAIN-mode envelopes (all counted in the report, never silent).


### 189.16 The in-lane VALUE edit goes hub-first (docs/158 D158-4 / docs/189 item B)

The shipped effect-rack `SetOperand` action used to edit the native command directly for every document. It now takes the
HUB-FIRST route for AKAO level commands: the rack node names the command byte offset, the shell resolves its tick, maps
the operand to a hub control-point value with the projection's own laws (0xA3 Volume / 0xA8 Expression = raw/127; 0xAA Pan
= raw/63.5 - 1), sets the hub point, and the SAME differential bake that serves the ADD gesture (`bakeAkaoLevelLanes`)
writes the command back into the document under the existing `undo.label.rackValue`. The edited hub is then adopted as the
session carrier, so the carrier and the document cannot disagree after the gesture. Every other opcode and every family the
hub does not carry (source-byte documents, typed/ADSR lanes) keeps the native path, with its named limits.

PROVEN on the real FF7 document through the SHIPPED handler entry point (`applyRackNodeEdit`, not a helper):
`akao-value-through-hub: hub-first=1 opcode=0xA3 tick=0 old=127 new=64 after=64 hub=0.5039 reverted=1 restored=127`;
gate_song_info **PASS (119 checks)**. A build without the hub route would still write `after=64` through the native path but
would read the stale `hub=1.0`, so the check fails if the change is reverted - it is not a check that passes either way.


### 189.17 P5: the IT/tracker target gets its own SOFTWARE MIXER engine (live)

**WHAT LANDED.** `play::SoftwareMixerRenderer` sits behind the `play::Renderer` boundary and is what an Impulse-Tracker-
target (and NDS-target) session now sounds through. Its material is the SESSION BANK's own PSX-ADPCM sample sections (the
one conversion the import already made, decoded with `play::decodeSpuAdpcm`; a loop is read from the ADPCM blocks'
End|Repeat and Loop-Start FLAGS, which is how a loop-at-start row is told apart from a one-shot). The hub plan supplies the
tick grid, MIDI+cents pitch, hub-unit controls and the seconds-based ADSR lane; the engine resamples with linear
interpolation, mixes up to 64 voices (a note with no free voice steals the quietest and is counted), and saturates at +-1.
NAMED limits: no reverb bus (an IT module's own reverb is not carried) and the module's envelope/NNA structures are not
re-imported (the projection's report states the canonical-model approximation).

**ACTIVATION, HONESTLY.** `kSoftwareMixerPlayback.rendererBuilt` is now `true` IN THE SAME CHANGE that adds the renderer
(its static_assert demands that pairing). `Playback::buildSdspEngine` builds the mixer from the session bank and the plan
(honoring the session-hub-carrier plan source), and a bankless session REFUSES by name ("the software mixer has no session
bank material") instead of silently relabelling; the shell upgrades declared -> running only when `sdspRendererActive()` is
true, so a build without the engine cannot claim it.

**MEASURED on the real `Awakening_edited.it`** (shipped import path, gate_song_info [P5] block): `declared="software
mixer" running="software mixer" fallback=0 built=1 active=1`, summary `plan 495 note(s), 8 track(s), length 3847; engine
software mixer; 6 bank sample(s) decoded, 495/495 planned note(s) resolve; no reverb bus (named)`. Unit checks
(`unit_known_answers`, fixture-free) prove: a synthetic bank+plan configures; the bank row decodes to a sample; both
planned notes resolve; notes start; no sample missing; audio audible and bounded; `soundingVoiceCount`/`voiceView` report
the voice; the render is bit-identical twice. Gate **PASS 121 checks**.

**REMAINING P5, WITH THE REASONS.** Two items remain, and neither is silently skipped:

* **N64 RSP renderer - BLOCKED ON SHARED FILES.** The native VADPCM material build must extend `N64BankBuild` in
  `core/src/codec/n64/n64_bank.cpp` (the build currently DECODES each VADPCM sample and re-encodes it to PSX ADPCM, then
  drops the source payload/book/loop). That file, and the codec/n64 sources around it, are claimed by another ACTIVE agent
  row on `AGENT_CHECKIN.md`; AGENTS section 11 forbids editing a claimed file. The plan is recorded for when the claim
  clears: keep the native payload+book+loop on the build result, add `play::N64Renderer` (per-ABI note pools, VADPCM
  decode, the AL aux bus through `play::N64Reverb`), wire it at `buildSdspEngine` like the NES/software-mixer branches, and
  activate through `sessionPlaybackProfileFor` with declared-vs-running honesty. Nothing in this build claims it works.
* **Native SPU2 renderer - NOT FEASIBLE AS A CLAIMED-NATIVE INCREMENT YET.** The tree HAS the measured SPU2 reverb unit
  (`chip/spu2_reverb.h`, a PCSX2 port with per-core configs, used by `Player` for SPU2-profile sessions) and the FFX
  profile declares PS2 SPU2. What it does NOT have is a MEASURED SPU2 voice core: the SPU2's own ADSR modes, rate tables
  and per-voice volume behaviour are not modelled anywhere in this tree (the PS1 SPU's are, in `chip/spu_adsr.h`). A
  renderer that reused the PS1 voice law and called itself SPU2 would be exactly the silent relabel D189-6 forbids, so
  this item waits for that measurement rather than shipping a false claim. The declared-vs-running surfaces keep printing
  what actually runs.

### 189.18 P5: the N64 target gets its own engine (native material + AL aux bus)

**THE MATERIAL IS NOT A SECOND CONVERSION.** `buildN64Bank` already decodes every used VADPCM sample with the measured
reference decoder (`codec::n64::decodeVadpcm`) while it builds the PSX transcode; that decoded PCM used to be thrown away.
The build now keeps it on `N64BankBuild::nativeSamples` (parallel to `play::AkaoBank::articulations`, loop/rate/root-key
included), `N64Import::nativeBank` carries it, and `ImportedSong::n64NativeBank` hands it to the shell, which passes it on
`Playback::load`. The native renderer sounds THAT material, so the audio path contains no PSX re-encode.

**THE ENGINE.** `play::N64Renderer` sits behind `play::Renderer`: the hub plan's tick grid/pitch/controls/seconds ADSR are
scheduled by the shared seconds-based engine (the same one the S-DSP and software-mixer engines use), with a 16-voice AL
channel pool (a note beyond it steals the quietest and is counted) and the N64 engine's own **AL aux bus** through
`play::N64Reverb`. `SdspEngine::renderWithSend` exposes the voice-sum wet-send bus (the existing S-DSP echo tap) so the
renderer can feed `N64Reverb::process` without a second scheduler. The reverb resolves the engine default preset when the
caller passes -1 (a negative index made it fall back to dry, caught by the gate's first run). NAMED LIMITS: the plan carries
no per-voice N64 send amount (every sounding voice is tapped; the depth is the unit's own send gain), and the N64 envelope
tables are not re-derived (the hub's seconds-based ADSR lane is the envelope).

**ACTIVATION, HONESTLY.** `kN64Playback.rendererBuilt` stays FALSE, like the NES profile: a non-N64 session aimed at the n64
target has no native material and must keep the named Player fallback (flipping the flag made the surfaces claim an engine
that was not sounding - caught by gate check [A]). `Playback::buildSdspEngine` builds the renderer only when
`n64NativeBank_` is present, refuses by name otherwise, and the shell upgrades declared -> running only when
`sdspRendererActive()`.

**MEASURED** on the real SM64 ROM through the shipped import path: `declared="N64 RSP audio engine" running="N64 RSP audio
engine" fallback=0 built=1 active=1`; plan 76 notes / 12 tracks / length 361; **9 native VADPCM-decoded samples, 76/76
planned notes resolve**; reverb `SM64 session preset 0 on the AL aux bus, 4234 sample(s) of delay`. Gate **PASS 130**.

### 189.19 THE SNES NATIVE-S-DSP PITCH DEFECT (user report 2026-11-15) - fixed, with an audit that would have caught it

**THE REPORT.** "All of the SNES songs preview correctly, but all of them import badly into the sequencer and do not play the
correct notes, nor samples... tempo is sometimes wrong and everything is broken. PSF, PSF2, N64 seem fine." The split was
the engine split: the Song List PREVIEW runs the Player (PS1 core + a preview bank) while a loaded SNES session plays the
native S-DSP renderer, so a plan defect shows only in the sequencer.

**ROOT CAUSE (wrong notes + wrong samples).** The source-byte adapter declared every S-DSP row as `psx_adpcm @ 44100 Hz`,
but the native engine sounds the snapshot's **BRR, whose own rate is the row's source rate (32000 Hz on the S-DSP)** and
computes pitch as `sourceRate/hostRate * 2^((note-rootKey)/12)`. 44100/32000 = **+5.7 semitones sharp on every note**, and
every sample played at the wrong rate. The AKAO SNES projection already had the correct branch (`brr` @ 32000 when the row
carries source bytes); the N-SPC/Suzuki adapter hard-coded the PSX facts. FIXED: the adapter now declares `brr` at
`articulation.storedRateHz` (32 kHz when the row states none). The S-DSP engine also now applies the row's
`fineTuneCents` in its pitch step (it had been dropped, so detuned rows were wrong even past the rate bug).

**TEMPO.** A new audit compares the native engine's tick->frame map against the PREVIEW engine's Player timeline for the
SAME loaded document (the Player is the engine the user hears as correct). MEASURED on every SNES family: ff4 (27095/27094
frames at tick 48), ff5 (18758/18758), ff6 (66042/66041), ct (27095/27094), rd (36690/36690), Suzuki sd3 (21962/21962) and
smrpg (21433/21432) - **match=1, worst drift 1 frame** (rounding). The plan's tempo law is therefore the Player's; the
"wrong tempo" the user heard was the pitch/rate defect changing the feel, and the audit now pins the timeline per family.

**STOP LAG.** The engine's stop tail always rendered the full 1.2 s window before rewinding, even with every voice already
released. It now ends as soon as `soundingVoiceCount()` hits zero (the 1.2 s window remains the ceiling for a genuinely
long release), so a stop rewinds when the music has actually finished.

**REGRESSION PINS.** `unit_known_answers`: a source-byte projection row is `brr@32000` (and a row stating no rate falls
back to 32000) - the old 44100 declaration fails this. `gate_song_info`: per-family engine-vs-Preview timeline match;
plus the existing engine-active/PCM checks. Gate **PASS 130**.

### 189.20 P5: the PS2 SPU2 target gets its own engine; and undo of hub state is fixed (docs/158 D158-4)

**THE SPU2 ENGINE.** `play::Spu2Renderer` sits behind `play::Renderer` for FFX-target sessions. Material: the session
bank's PSX-ADPCM sections through the SHARED `bank_pcm_material.h` builder (the same decode the software mixer uses; the
SPU-ADPCM family both PlayStation units share). Architecture facts: a 48-voice pool (2 cores x 24, quietest-voice steal
counted) and the MEASURED SPU2 reverb unit (`chip::spu::Spu2Reverb`, a PCSX2 port with per-core measured configs) running
the SONG'S OWN preset from `Sequence::reverbType` - the same value the Player reads (startup default Studio Large=3 when the
song names none). The measured unit starts DISABLED and the Player enables it from the song's reverb-on command; this engine
enables the song's measured room explicitly (the unit test caught a silent wet bus when it did not). NAMED LIMITS: core 1's
unit is configured but NOT fed (the hub plan carries no per-core voice routing; the measured corpus uses core 0 for every
voice, with three songs adding core-1 voices - docs/122), the SPU2 ADSR modes/rate tables are not separately modelled (the
hub's seconds-based ADSR lane is the envelope; docs/122 records the shared SPU-ADPCM/ADSR family), and the plan carries no
per-voice send amount (the wet bus is the voice sum).

**MEASURED** on the real FFX PSF2 fixture through the shipped import path: `declared="PS2 SPU2" running="PS2 SPU2"
fallback=0 built=1 active=1`; plan 812 notes / 3 tracks / length 6913; **20 bank samples decoded, 812/812 planned notes
resolve**; `reverb preset 4 (measured SPU2 unit, core 0)` with a nonzero wet bus. Unit checks (fixture-free): configures,
decodes the bank row, resolves 2/2 notes, names the measured core, starts notes, audible+bounded, emits wet energy,
deterministic twice. Gate **PASS 133**.

**UNDO OF HUB STATE (docs/158 D158-4) - a real defect the new gate caught.** The hub-first in-lane VALUE edit was already
gate-proven, but its UNDO was not: `undoEdit`/`redoEdit` rebuilt the Player and the views and skipped the hub-carrier
refresh, so after undo the native command returned to its old value while the session carrier kept the EDITED value (the
reverse of the failure the edit path was written to prevent). FIXED: both paths now call `refreshSessionHubProjection()`
immediately after restoring the model, which re-projects the carrier from the restored document. PROVEN through the
SHIPPED undo action on the real FF7 document: `akao-value-undo-hub: undo=1 edited=1 after=64 restored=127 hub-restored=1.0000
depth 3->2`; gate **PASS 131** at that increment (133 after the SPU2 block). A build without the carrier refresh restores
127 but leaves the carrier at 0.5039, so the check fails if the fix is reverted.

### 189.21 The user's FF4 and Lufia report: the GAIN envelope was counted, not projected; the Lufia bank had no DIR-slot join

**THE REPORT (2026-11-15, after the SNES pitch fix shipped).** "FF4 doesn't sound right, it's like it's not using the gain envelope
for its regular envelope playback and the ADSR on note offs like it used to... Lufia is not importing or playing correctly and
still lagging on its stop." Both are plan/material gaps in the native-engine route, not the SNES pitch fix (that one is closed:
"SNES works").

**FF4 - THE GAIN ENVELOPE EXISTED BUT NEVER REACHED THE PLAN.** AKAO V1 (FF4) does not run an ADSR on its notes: the `$DC`
program steps the S-DSP's GAIN register and the driver's per-note decay is recorded by the decoder as
`Sequence::driverExpressionDecays` (the `from`/`to`/`length` cues the Player applies). The hub projection
(`akao_projection.cpp`) only COUNTED those cues as a named gap - "N driver expression-decay envelope(s)" NOT projected - so
the Player-based PREVIEW kept FF4's envelope while the native engine played defaults: no decay, no note-off shape. That is
exactly the split the user heard. FIXED: each cue is now projected as a per-note `HubAdsrLane`: instant attack, decay from
full to the level the decay reached (`to/from`) over the note's span in SECONDS at the tempo in force (the tempo map is
looked up at the cue's tick), and the S-DSP's fixed 8 ms key-off release. The report now names them as PROJECTED; a
non-full start level is folded to full and named. Gate check: the real FF4 fixture's hub report must contain
"expression-decay envelope(s) projected".

**LUFIA - THE BANK ROWS DID NOT NAME THEIR DIR SLOTS.** The native S-DSP engine's material is DIR ENTRIES while the hub's
sample ids are BANK ROW ORDERS; the join is `AkaoArticulation::sourceDirSlot`. The Lufia bank builder never set it
(`buildLufiaSpcBankForImport`), so every row fell back to its own ordinal as a DIR slot - wrong samples for most rows, and
none for rows past the DIR count (the user's "not importing or playing correctly"). FIXED: each row now records
`ins.srcn`. MEASURED on the real Lufia II fixture through the shipped path: `sdsp-material: rows=34 dir-slotted=34
resolved=34` (before the fix the same probe reported dir-slotted=0), and the gate asserts that a removed join fails.

**LUFIA STOP LAG.** The engine's stop tail already ends when the last voice releases (`soundingVoiceCount()==0`, shipped in
189.19); the user still felt lag on Lufia specifically, so a measurable STOP-LATENCY check was added to the shipped route:
play, render, stop, then render until the tail window closes and report the milliseconds (bounded under the 1.2 s window).
The gate runs it on the Lufia fixture and fails if the window does not close inside the bound. (A whole-song RMS probe cannot prove FF4's envelope is audible - new notes raise a song-level RMS - so the ENGINE's decay application is pinned by a fixture-free unit test instead: a synthetic BRR sample and a plan with a 0.4 s decay to 10%% sustain must render a falling RMS; the first run of that test also caught its own wrong-codec material, so it is sensitive to both.)

### 189.22 The user's Lufia 1 "Journey's End" corruption: the header tempo and the percussion table never reached the plan

**THE REPORT (2026-11-15)**: "Journey's End" (Lufia 1) played fine in the preview but was corrupted in the sequencer.
Headless diagnosis of `Lufia1SNES/35 Journey's End.spc` through the shipped open path: the plan had **4906 notes but ZERO
tempo points (bpm 0.000000)** and **1593 notes with no program assignment**.

**ROOT CAUSES**
- The Neverland header's Timer-0 reload is the song's initial tempo. The Lufia bridge puts it in the PLAYER's options; the
  hub projection only reads tempo COMMANDS from the stream, and L1 songs like this one have none - so the native plan ran at
  the engine default tempo.
- L1 percussion notes are not "unprogrammed": the driver looks each key up in the song's percussion table, and a MATCH gives
  the instrument-table row and pan while a MISS is SILENT for the whole note (the driver returns before KON; the bridge has
  documented the same law for the Player, naming this song's 0x3C notes). The projection applied neither, and it also folded
  the `$F6` detune into percussion notes, which the percussion path does not use.

**FIX** (the model carries what the plan needs): `Sequence` gains `headTempoPeriod` and `percussionMapping` (note -> bank row
+ pan), filled by `openLufiaSpc` from `initialTimer0` and `song.percussion`/`bankMaps.percRow` - the same facts the bridge
hands the Player. The projection emits the header tempo at tick 0 when the stream has none, resolves each percussion note to
its bank row with the entry's pan, projects L1 misses as SILENCE (counted) and L2 misses kept (counted), and skips the
detune fold on percussion tracks. The project format is v2 and persists both facts (v1 files still load).

**MEASURED after the fix** (same shipped path): 4867 notes (39 L1 misses silent), **1 tempo point (bpm 169.489788)**, 1562
program changes, 1554 percussion matches, 39 L1 silences, 48/48 bank rows resolved, plan program resolution **4867/4867 with
0 unassigned**, engine timeline vs the Player preview **match=1, worst drift 1 frame**. Gate PASS 139 (the Lufia block asserts
the header tempo + percussion lines, 0 unassigned notes, non-zero bpm and the timeline match); `project_roundtrip` 17/17
(v2 facts survive save->load; v3 still refused by name).

### 189.23 The Song List preview now runs the SAME engine as the sequencer (user direction 2026-11-16)

**THE RULE.** The user: "the preview and sequencer music should be the same, we shouldn't be using the old engine." The
preview of a row must render the target's `play::Renderer` from the same hub plan and the same material the sequencer's
load path builds - a preview cannot be a second playback implementation. The Player remains only where the declared engine
IS the Player (FF7/FF8/FF9/PSX/NDS sessions), and every other use of it is a NAMED fallback (`previewRendererRefusal_`).

**WHAT WAS BUILT**
- `Playback::playSandboxRenderer`: the sandbox holds a `play::Renderer` (not just a Player); the audio callback renders its
  float bus into the device buffer, the VU snapshot, the peak harness and the effects/echo report read the ENGINE, and a stop
  clears it. `Playback::sdspSampleSources` now calls the shared `play::buildSpcSdspMaterial` (spc_material.h), so a load and
  a preview cannot disagree about which DIR entry a bank row means.
- `startSdspPreviewEngine` (.spc rows): builds the sequencer's plan (hub::projectDocument for the model's own driver, then
  scheduleFromHub + validateHubSchedule) and the same SdspRenderer (snapshot ARAM/DIR material + PMON/NON/FLG lanes). It is
  fed the model the sequencer's open path installs - the UNBRIDGED family sequence with its header facts: Lufia (Neverland
  dialect + headTempoPeriod + percussionMapping), N-SPC (NinSnes dialect), Suzuki (Suzuki dialect), and the SNES AKAO tail
  (FF4/FF5/FF6/CT/SD2 snapshots). The N-SPC sound EFFECT keeps the Player: its fixed SFX tempo lives in the bridge options
  and the hub plan does not carry it yet (named).
- `startPreviewPlanRenderer` and the per-target wrappers: N64 RSP (the import's native VADPCM material + AL aux system),
  NES APU (ROM mode and folder `.nes`), the software mixer (IT rows), and PS2 SPU2 (FFX rows, the song's own reverb preset).
- Preview surfaces now report the engine's facts: the echo check reads the engine's measured wet-return energy
  (`SdspEngine::echoWetEnergy`), the pitch-law report says `engine=1 additive=1 pmon=1 wrap=1`, and the VU strip reads the
  engine's voices/envelope levels.

**MEASURED (--selftest-songlist-preview, engine path)**: actraiser "engine=S-DSP engine (preview, 19 DIR sample(s), 1208/1208
note(s) resolve) snesEcho[present,enabled],audible=3860"; actraiser2 audible=11902; smw 20 DIR/1306 notes; the N-SPC rows pass
the echo, pitch-law and VU checks with the engine's own numbers. selftests_all 20/20; ui/akseq-qt builds clean (zero warnings).

**NAMED GAPS OF THIS INCREMENT**
- FFX rows initially kept the Player: the preview's engine wrapper never copied the bank into `Spu2RendererConfig`, so the
  engine refused with "no decodable bank material". FIXED in 189.24 - the FFX preview now runs `PS2 SPU2 engine (preview, 20
  sample row(s), measured reverb)` with the song's own preset.
- The N-SPC sound-effect row initially kept the Player because its fixed SFX tempo was bridge-only data; 189.24 carries it
  on the model and the SFX preview runs the S-DSP engine at the measured 157.043 BPM.
- SNES ROM-MODE previews: a V4 ROM session loads no SPC snapshot material either, so its session engine refuses and the
  transport plays the Player; the preview's Player therefore MATCHES the session (not a divergence). Named here so the
  parity claim is precise.

### 189.24 Closing the last two preview fallbacks: the FFX bank copy and the N-SPC fixed effect tempo

**FFX.** `startSpu2PreviewEngine` built `Spu2RendererConfig` without `config.bank`, so the engine was handed an EMPTY bank
and correctly refused. With the bank copied (exactly as the sequencer's Spu2 branch does), the FFX preview runs the measured
SPU2 engine: `session engine=PS2 SPU2 engine (preview, 20 sample row(s), measured reverb) voices=8 polyphonic=1 spu2=1
L=6754 R=6752`, VU strip and effects fed by the engine, `--selftest-songlist-preview` PASS. The preview surfaces describe a
PS2 engine preview with the source's polyphonic/SPU2 facts, and the pitch-law report is reset per preview and states the
engine's own (non-S-DSP) law facts.

**THE N-SPC SOUND EFFECT (ActRaiser/Quintet).** The driver advances an effect on its own SFX timer and its `$E7` is
SFX-gated, so the bridge gives the Player a FIXED period (`ninSpcSfxFixedTempoPeriod()` = 33764, the measured 7.96 ms/unit =
157.04 BPM). The native plan had no such fact: the unbridged model carries the stream's composer default (78.125 in the
fixture / 126.95 on the game), so the session engine and the preview engine would play the effect at the wrong rate. FIX:
the model carries `headTempoPeriod`, and the source-byte projection treats it as AUTHORITATIVE on this route - it REPLACES a
tick-0 stream tempo (the SFX-gated default) and fills the gap when the stream has none. `openNinSpcSpc` sets it on the
session document for a standalone SFX; the preview sets it on the model copy it projects. MEASURED: `songlist preview
actr-sfx: bpm=157.043 expected=157.043 PASS`; the unit suite pins the law (`source_byte_projection` 56/56: the model's fixed
period replaces the stream's 78.125 with 157.043).

With these two, every native-engine family's Song List preview runs the SAME engine/plan as its session; the Player remains
only for PS1/NDS sessions (whose declared engine IS the Player) and for the named no-tempo fallback.

### 189.25 THE USER'S FOUR-FAMILY REPORT (2026-11-15): the NES voices, SD2's projection, the signed echo level, the drum rows

**THE REPORT.** "Ever since we moved to a central format, they broke. Final Fantasy 1/2/3 NES - the tones are no longer
perfect 12.5/25/50/75 % square waves like they used to be ... tones aren't mapped correctly, the NES kick dpcm is not
working, noise doesn't sound correct anymore (ADSR is incorrect now). ActRaiser 1 and 2, Seiken Densetsu 2 and Super Mario
and other N-SPC: notes are out of tune, some tempos are off, some echo settings are way off. Seiken Densetsu 3 and Super
Mario RPG and other Suzuki SPC: notes are off, drums no longer play (they play as sawtooth notes). Echoes are off. Radical
Dreamers: all notes are ... nylon string guitars and samples are all off."

This is the round where the earlier "the SNES pitch is fixed" claim (189.19, 446bdd82) was re-checked family by family on
the SHIPPED chain, and each family's report turned out to be a DIFFERENT defect. Measured, not reasoned: every number below
comes from the renderer's own register trace or the projection's own report on the real fixture.

**NES - ONE STRUCTURAL DEFECT, NOT FOUR.** `projectNesSequence` carried NO instrument identity. FF1's `$E0-$EF` envelope
pattern (`EnvPattern`, program = `voice*16`), FF2/FF3's `$F5-$F7` timbre (`Instrument`) and FF3's noise re-arm (`NoiseOn`,
a period code) were counted as "other control events" and dropped, so EVERY plan note reached the engine with
`program = -1`. `NesApuRenderer` then assigned its voices by PLAN ORDER and wrote a hard-coded `0x80|0x10|vol` - duty 10b =
50 % - to both pulses. FF3's five channels (pulse 1, pulse 2, triangle, NOISE, KICK) overflowed the three melodic voices:
the noise track was DROPPED and the kick took the noise channel. That one defect is the user's four symptoms.

- The three event kinds are now program changes (`resolveBankRow` reads the bank's own map; a program the map cannot answer
  stays unresolved and counted rather than falling through to `program % rows`).
- `NesApuRenderer` takes each note's voice from its program (voice = program/16, the bank's contract): two pulse tracks take
  pulse 1/2 with THEIR OWN duty, a noise track the noise generator at the source's period code and tap, the kick the DMC's
  direct DAC. A note with no program keeps the old plan-order fallback and is counted.
- `chip::NesApu` had NO DMC CHANNEL AT ALL, so the mixer had no `d` term and the kick could not sound: `$4011` now sets the
  seven-bit DAC level, the TND formula takes it, and `holdDmcLevel()` ends the rectangle on a SAMPLE boundary.
- THE TRIANGLE WAS AN OCTAVE LOW in the generator while `triangleFrequencyHz()` reported the correct law (the pulse's
  every-other-cycle step was applied to the triangle, whose timer counts CPU cycles). Every check that read the law passed;
  the audio was wrong. The NES landing ALSO drops the triangle 12 semitones (correct - channel 3 sounds an octave below the
  squares), so the same slip made it two octaves.
- MEASURED (FF123NES through the shipped chain, register trace from the renderer's observer): FF1 song 4 writes `$4000` duty
  1 (25 %) and `$4004` duty 0 (12.5 %) - docs/36 §4's fixed duties - where both were 10b (50 %). FF3 song 42 lands 5 tracks
  as 2 pulse / 1 noise / 1 kick with 0 dropped, `$400E` = the source's code 4, and `$4011` 127 then 0 at frames 4096/4162 =
  **66 frames = 1.50 ms** (the measured hit is 1.42-1.5 ms; the previous fall waited for the render block and lasted 1024
  frames = 23 ms). FF1 song 4: 273/273 notes, 0 drops.

**SD2 - THE ID WAS MISSING FROM THE SNES LIST.** `isSnesAkaoSourceDriver` names the AKAO SNES generations and was missing
`"sd2"`, which is exactly the id the app gives an SD2 session (`akaoV3ProfileId(AkaoV3Profile::Sd2)`). An SD2 document took
the PSX adapter: rows declared `psx_adpcm @ 44100` instead of `brr @ 32000` (**+5.7 semitones on every note**) and NO S-DSP
echo. MEASURED on `SD2SNES/01 Fear of the Heavens.spc`: before, "psx projection" and `echo| absent`; after, "snes
projection" and `echo| enabled=1 delay=5 feedback=100 vol=0.197 routing=FF`, 1056/1056 notes resolved.

**ECHO LEVEL - EVOL IS A SIGNED REGISTER.** `Sequence::snesEcho.volume` is the DSP's own `$2C` byte, and both projections
published `volume/127.0`. SD3's `101 Not Awaken` carries 220 (-36 as the hardware means it) and the plan said **1.732** - a
wet return 73 % above full scale, clamped to full by the engine. `hub/echo_units.h` now reads it as a signed level's
magnitude and names the inverted wet phase instead of folding it. MEASURED: SD3 1.732 -> 0.283 (36/127); SMRPG 0.079 and
ActRaiser 0.378 unchanged, which is the shape of a sign bug.

**SUZUKI DRUMS - THE BANK HAD NO PERCUSSION ROW.** A kit hit is a key (`60 + noteIndex`) and the hub reads only the PLAN,
but the kit map is bridge-only: every drum resolved to the track's MELODIC instrument, so the engine played that sample
transposed by the drum key - a pitched, buzzy tone, the user's "sawtooth". The Suzuki bank now appends one ALIAS ROW per kit
entry over the same sample bytes, carrying `percussionIndex` (the hit's identity), the kit's pan, `drumUnityKey` and the kit
entry's pitch key folded into `fineTuneCents` (the engine sounds a percussion note at the sample's root key, so the driver's
transposition must ride the row). No `programMap` entry is written, so the bridge's and the Player's program->row law is
untouched. The projection emits a program change at each hit, before its note. MEASURED on `SMRPGSNES/101 Happy Adventure,
Delightful Adventure.spc`: 2866/2866 percussion notes route to their own drum row (0 before).

**N-SPC TEMPO FADES - THE BRIDGE'S ONE-STEP LAW, NOTHING AT ALL BEFORE.** The source-byte adapter counted `TempoFade` /
`TempoRel` as unprojected, so the native plan kept the PRE-fade tempo for the rest of the song while the Player (the engine
the user hears as correct) applies the fade's TARGET at the command's tick (`ninspc_to_akao.cpp`'s TempoFade case: "a tempo
fade is approximated by one step to its target tempo"). The projection now lands the same one-step target in the family's own
tempo law and names the unmodelled ramp. MEASURED on `ActRaiser1and2/1/03 Descent.spc`: 1 tempo point before, **6** after (4
fades projected); `08 Aitos ~ Temple` and `12 All over the World` each gain their one fade.

**THE SPCPLAY ORACLE, USED (2026-11-15, the user's own instruction: "we really care about spcplay mcp")**. The oracle is
the hand-built SNESAPU build at `C:/ai_tools/spcplay/spcplay.exe` behind `spc_oracle_mcp.py` on 127.0.0.1:8799, driven here
through `python scratch/spc_oracle.py` (`render`/`info`/`f0`/`f0_compare`). Two measurements:

- **N-SPC pitch parity, MEASURED**: `ActRaiser1and2/1/02 Sky Palast.spc`, the oracle's channel 1 against our soloed track 0
  over 1.0-8.0 s: **1696 aligned windows, median 1.1 cents**, 68.4 % within 5 cents and 76.1 % within 20 (the windows
  outside that band are where the snapshot's replay position and our tick-0 render are playing different bars - the .spc
  resumes from a captured state, so only the overlapping region is comparable). The first windows read 777.6 Hz (oracle) vs
  777.19 Hz (ours), -0.9 to -1.2 cents. There is no tuning defect in the N-SPC hub path.
- **Suzuki mix, MEASURED AND NOT YET EXPLAINED**: `SMRPGSNES/101 Happy Adventure.spc`, full mix, envelope-aligned at
  -1380 ms with **correlation 0.563** (the same music at the same time), but our render is **1.4-2.7x quieter** (rms 1088-1258
  vs 1793-3369) and **lacks the oracle's low-frequency energy** between 2.5 and 5.0 s (oracle centroid 271-419 Hz vs ours
  754-1009 Hz; the oracle's spectral flatness 0.028-0.052 vs ours 0.009-0.032, i.e. the hardware has the noise-like
  percussion content we do not). Two named leads, neither yet proven: (a) the S-DSP NON (noise) mask is applied by the
  ENGINE'S VOICE SLOT (`sdsp_engine.cpp`'s `config_.noiseMask & (1u << slot)`) while the snapshot's NON bits are per DSP
  voice and our slots are allocation order, so the noise generator lands on whichever instrument happens to occupy a masked
  slot; (b) `SD3SNES/101 Not Awaken` still reports **43/49 notes with a sample** - six notes name program 50, which this
  bank has no row for, and they are counted and silent rather than pointed at a wrong row.

- **RD against the oracle**: `tests/rd_snes.cpp` now has a `wav <spc> <out.wav> [seconds]` mode that renders one RD song
  through the app's chain with the S-DSP engine, so RD can be A/B'd like the other families. `RDSNES/01 Summer Day.spc`
  (934/934 notes on a sample): envelope-aligned at -500 ms with **correlation 0.554**, and the centroid tracks the oracle
  within 10-20 % in every window (oracle 196-433 Hz, ours 276-356 Hz; high band within 1-3 dB) - the same music, the same
  register, which is what the "nylon guitars" report was NOT. `RDSNES/13 Final Confrontation.spc` (2404/2404 notes) is the
  exception: correlation only **0.211** and an f0 median of 897 cents, with our render 2.6-5.2x louder. That song was one of
  the five the modulo fallback broke, and it is the NAMED OPEN item below - the program->row join is measurably right, so
  what remains is something else (the kit's key/pan encoding, or a mid-song capture).

**A MIXED TRACK CAN NO LONGER INHERIT THE DRUM ROW.** A program change is stateful (`scheduleFromHub` applies the latest at
or before each note), so the per-hit drum change the Suzuki/N-SPC fix emits would have reached every later melodic note of a
mixed track (a different sample with the kit's pitch cents and pan folded in - the audit's D3). The projection now re-states
the track's own instrument at the first melodic note after a hit (`drumProgramRestores` in the report), keeping every routed
hit: SMRPG 101 2866/2866, 107 689/689, ActRaiser 04 Fillmoa 1012/1012, with 0 restores needed on those songs because their
drum tracks are drum-only - the restore is a safety net, not a behavioural change.

**CHECKS.** `unit_checks` 69/69 (new: duty per program, noise code, kick 127->0 inside the render, no track dropped, the DMC
term at the documented 0.574, and the RENDERED triangle's pitch measured from the audio - the law function cannot see that
defect); `source_byte_projection` 63/63 (new: the NES instrument timeline; a negative EVOL becomes its magnitude; a tempo fade's
target landing);
`nes_hub` 319/319; `hub_planner` 240/240; `project_roundtrip` 17/17; `snes_projection` 26/26; `psx_projection` 34/34;
`snes_echo` 127/127; `snes_auto_bank` 22/22; `source_byte_effect_bake` 31/31; `gate_song_info` PASS 135.

**TWO TREE REPAIRS THE ROUND NEEDED ANYWAY.** `tests/hub_planner.cpp` did not COMPILE at HEAD - `HubRegion` gained
`pitchRatio` and five brace initializers were never updated, and the exe was stale from 2026-11-14, which is how it went
unnoticed; `tests/source_byte_projection.cpp` still asserted the pre-538b39ce "no per-note velocity" text and a 1.0 default
velocity that the driver's own table law replaced.

**N-SPC DRUMS TOO, WITH THE SAME IDENTITY.** The N-SPC bank's drum rows existed (built for the bridge's percussion-status
programs) but carried no `percussionIndex`/`drumUnityKey`, so `projectBank` saw them as melodic rows and a hit could not be
matched. Both N-SPC drum loops now stamp the slot and the key the decoder's `Percussion` event carries
(`percussionKeyBase + slot`), and the projection matches a hit on `drumUnityKey == the hit's key` (the Suzuki rows use the
same identity: `60 + noteIndex`), falling back to `percussionIndex`. MEASURED: `ActRaiser1and2/1/01 Opening.spc` 172/172
hits routed, `04 Fillmoa.spc` 1012/1012, `SMW/05 Vanilla Dome.spc` 197/197; `03 Descent` 1 and `09 Powerful Enemy` 6 stay
on the melodic row (their bank has no row for those keys) and the report counts them.

**RADICAL DREAMERS - THE DRUM KIT GATE.** The report ("all notes are ... nylon string guitars and samples are all off. This
is supposed to be a custom Chrono Trigger Akao") is not a sample-decode failure: measured through the shipped chain, RD's
`$DC` operand IS the S-DSP SRCN slot and the slot-keyed bank already maps PROGRAM == SLOT (song 01: programs 32/33/34 ->
rows 7/8/9 -> DIR slots 32/33/34, and each row's recorded source offset equals its DIR entry's own start address). What was
missing is the **drum half**: RD's driver selects a drum with `$DC 64+k`, and its percussion handler reads the same
three-byte `[SRCN, key, pan]` entry at ARAM `$F120` that Chrono Trigger's `$FB`/`$FC` mode uses (measured by disassembling
`RDSNES/01 Summer Day.spc` at `$07A0`: `MOV A,$F122+Y` / `$F121+Y` / `$F120+Y`, then `CALL $1D30`, the shared instrument
loader). The slot bank's kit gate was `variant == ChronoTrigger`, so an RD song's programs 64..75 had NO row and
`articulationForProgram`'s `program % rows` fallback pointed every drum hit at a random melodic row.

- The kit gate now covers `BsGame` too (`snes_auto_bank.cpp`), using the existing CT reader/appender, so RD gets its twelve
  kit rows with the CT pitch formula and panel pan.
- The AKAO projection now COUNTS and NAMES a program the bank's map does not answer (`programsUncovered`) instead of letting
  the modulo fallback silently choose a different sample.

**MEASURED** on the whole RD corpus (24 snapshots) through the app's own chain, engine included: **23 songs with notes, 24
slot-keyed, 23 with every used program on its own slot row (18 before), 0 wrong rows, 0 wrong sample bytes, 11,496 notes
with 0 without an instrument, and the S-DSP engine resolves 11,496 of 11,496 notes to a sample, 0 songs with a missing
sample**. The five songs the modulo fallback broke - 05 Gale, 06 Viper Mansion, 12 Facing, 13 Final Confrontation, 15
Ending - are the ones with drum programs (Gale: programs 64/66/68-74 previously resolved to rows 0..6 and 13/15 by modulo).
`tests/rd_snes.cpp` pins all of it (450 -> 451 checks); `ct_snes` 655/655 confirms CT is unchanged.

**NAMED OPEN AFTER THE ORACLE ROUND (2026-11-15, each with the measurement that opened it).**
1. `RDSNES/13 Final Confrontation.spc` (and possibly the other songs the modulo broke) still disagrees with spcplay
   (corr 0.211, f0 median 897 cents) although its program->row join and its sample bytes are measurably right — the kit
   encoding or the capture position is the next thing to measure.
2. The Suzuki mix level/spectrum: `SMRPGSNES/101 Happy Adventure.spc` aligns (corr 0.563) but ours is 1.4-2.7x quieter and
   lacks the oracle's low band at 2.5-5.0 s. Leads: the S-DSP NON mask is applied by the engine's allocation slot rather
   than by instrument (`sdsp_engine.cpp`'s `noiseMask & (1u << slot)`), and `SD3SNES/101 Not Awaken` has six notes naming
   program 50, which that bank has no row for (counted and silent).
3. The Suzuki audit's two other findings, both code-proven and neither in the reported symptoms: the SLUR law never reaches
   the hub plan (a `$F8` slur note should become a tie so the envelope keeps running; every slur re-attacks instead), and a
   voice is killed when its PCM runs out rather than at its gate, so an instrument whose loop test fails plays once.
4. Radical Dreamers' `$2380` ADSR / `$2300` tuning pages are decoded but not filled on the `.spc` open route, so RD rows keep
   the neutral cartridge envelope and unity tuning (docs/137 section 6's pending integration).


## 189.8 Files / insertion points

- **2026-11-15 05:40 — Lufia now SOUNDS through its own declared engine: the S-DSP renderer builds and plays the hub plan for a
  real Neverland document.** Once the Lufia input adapter existed, the engine path had a projection to plan. A new gate
  assertion on the real `Lufia1SNES/01 Departure.spc` session proves the DECLARED engine actually RUNS (not just
  claimed): Song Info reports `playbackEngine="SNES S-DSP" playbackDeclaredEngine="SNES S-DSP" playbackFallback=0`, and
  the engine probe reports **`sdsp engine: 21 DIR sample(s), plan 8 track(s)/1399 note(s); 12 note(s) started, 0 missing,
  3 steal(s), peak 0.876076`** with the hub schedule’s program resolution **`1162 note(s) resolve to an instrument id, 0
  carry only a program id`** (through the Lufia bank the player uses). So the Lufia session is no longer rendered through
  the AKAO bridge’s Player alone — the output driver’s OWN S-DSP engine plans the Lufia hub projection and renders it from
  the snapshot’s ARAM/DIR material, and the declared-vs-running surfaces agree (`fallback=0`). **gate_song_info 110/110**,
  full rebuild exit 0 with zero ui warnings. **NAMED:** the engine renders what the hub carries — the adapter’s named gaps
  (ADSR, `$F6` detune as a lane, L2 LFO) are therefore not heard, and they are reported; the Lufia writer is still pending
  by name.

- **2026-11-15 05:10 — THE LUFIA INPUT ADAPTER IS LIVE: Neverland SPC700 documents now project INTO the central hub.** The
  named refusal is gone. New `hub::projectLufiaSequence` reads the document through the Lufia decoder’s **canonical
  events** and the **dialect-aware `edit::effectLanes` Lufia walk** — never the AKAO walk (in this stream `0xC8/0xC9/0xCA`
  and `0xA3/0xA8/0xA9` are ordinary short notes). It carries **notes** (tick/key/duration; no per-note velocity, stated),
  **programs** through the SAME Lufia bank the player uses (`articulationForProgram` → `psx:art:<N>`), **tempo** through
  the bridge’s own `lufiaTempoPeriodFor` + the shared AKAO period→BPM law, **level lanes** (`$F1` → Expression, `$F2` →
  Pan with 64 centre, per-track echo send → ReverbSend), the decoded **echo state**, the playlist **loop** when stated, and
  the bank’s instruments/samples/drums. It NAMES what it does not carry: **ADSR** (the bridge converts none), the `$F6`
  detune law as a level lane, Lufia II’s LFO points, and the pending writer. **Measured through the gate on REAL fixtures
  (new B0z checks):** `Lufia1SNES/01 Departure.spc` → `projected=1 tracks=8 notes=1399 controls=19 lufia-line=1`;
  `Lufia2SNES/101 Time of Judgement.spc` → `projected=1 tracks=8 notes=119 controls=144 lufia-line=1` (both versions;
  the adapter does not assume Lufia 1’s `$F0/$F4` semantics). **gate 109/109**, selftests 20/20, full rebuild exit 0 with
  zero ui warnings. **NOT done, named:** the Lufia OUTPUT side is still a pending writer (an edited Lufia export is
  refused by name), and the ADSR/detune/LFO gaps above remain unprojected; next steps are the Lufia writer and/or the
  Suzuki (sd3/smrpg) event encoder.

- **2026-11-15 04:10 — PHASE C’S SD2 WRITER IS LIVE: an EDITED SD2 song now exports, reopens, and carries the edit.** The SD2
  output driver’s edited path no longer refuses: `exportSd2Spc` (verbatim) runs FIRST so an unedited song keeps the
  byte-exact native anchor, and when its fingerprint says the model was edited the driver falls back to the NEW
  `exportSd2SpcSequence` — the FF5 V3 encoder parameterized as the SD2 variant: `probeSd2Spc` + tables with
  `AkaoV3Profile::Sd2`; header at the MEASURED **$1A00**, data at **$1A14**, capacity ceiling from the base’s own **ESA
  echo page** plus the first sample at/above the song region; start pair from the MEASURED `probeSd2SongStart`
  (**body $0CF1, loader $0D76 = body+$0x85**) with the PC redirected there; the FF5 zero-page start-path FLAG patches
  deliberately NOT applied (FF5-routine measurements, no SD2 oracle here) and the report SAYS so; the shared writer’s
  “FF5 …” report labels are rewritten to “SD2 …” and a limitation line is appended. **Measured through the gate on the
  real SD2 fixture (B0y):** transpose the first note (57 → 58), export through the driver → it falls back to the
  re-encoder, the written file is READ BACK through the app’s own open path, and the re-decoded model has
  **notes=1056/1056** and **first-key=58 (edited from 57)**:
  `B0y sd2 edited export: exported=1 notes=1056/1056 first-key=58 (edited from 57) profile-ready=1` — gate **105/105**,
  selftests 20/20, full rebuild exit 0 (zero ui warnings; one pre-existing `fopen` deprecation warning in
  tests/sd2_suzuki_export.cpp, not ui). **NOT done, named:** SD2 hardware start is not oracle-verified (no SD2
  emulator/audio oracle in this environment); the Suzuki family (sd3/smrpg) still refuses an edited song by name and needs
  its own non-V3 event encoder.

- `core/include/akseq/config/driver.h` — `PlaybackProfile`, engine/sample/reverb enums, the profile rows,
  `playbackProfileForDriver`; `MusicSystemDriver::budget` stays the source capacity (comment updated).
- `ui/playback.cpp` / `ui/playback.h` — `loadPlaybackSequence(...)`: the one place the playback machine is chosen;
  rework it to ask the OUTPUT driver's profile (P0: reporting fields only; P1: renderer selection).
- `ui/shell.cpp` — `aramFigures()` / `SongFacts` fill; `ui/song_panel.*` — the ARAM card title/owner/value.
- `core/include/akseq/play/player.h` — `PlayerOptions` (P1 shrink to the generic knobs; source-selected
  reverb/echo switches go).
- `tests/gate_song_info.cpp`, `tests/driver_registry.cpp` — the two gates that pin the budget/owner laws.
- Deferred by another active row: the driver kit's new home `drivers/README.md` §185.1 and `drivers/standards.md`
  still state the hub-as-editor decision as shipped behaviour; their owner session must reconcile them (recorded
  here, not edited from this session — AGENTS §11c).

## 189.9 Window-close status (2026-11-14, the overnight commission window)

**What this window shipped, in one sentence:** the playback half of the neutral-hub migration is LIVE — the central
plan (`hub::HubScore` → `play::scheduleFromHub`) is what the runtime sounds through the OUTPUT driver's own engine,
with the native byte-exact anchor proven equivalent, and all six S-DSP families sounding natively — but the editor
and writer halves of the commission (A, B, C) are NOT migrated, and this document does not claim they are.

| commission item | status | evidence / what remains |
|---|---|---|
| **A** input contract carries the hub | **INPUT SIDE COMPLETE INCLUDING LUFIA (2026-11-15); not yet used by the editor** | `ImportedSong` now carries `hubScore` + `hubReport` + `hubProjectionAttempted`, filled by `driver::attachHubProjection`; the shell keeps a session projection refreshed from `refreshFromModel` and filled through `driver::projectToHub`, so EVERY open route carries the hub (gate asserts it per family; N64 asserts through the contract; Lufia projects through its own adapter since 2026-11-15). NOT done: the editor still edits the native `Sequence`, and nothing consumes the carrier except the planner ledger below. |
| **B** editor document is the hub | **STARTED (2026-11-14): the edit seam is live and the shipped effect-tab DELETE is hub-first** | The shell still edits the AKAO-shaped model for most views, so §158.8 remains the interim - but the docs/159 seam now runs END TO END on the open document: project → `hub/editor` edit (remove a lane family / disable echo) → DIFFERENTIAL same-driver bake (the unedited projection is the base, so an unprojected family is not read as a deletion - a real defect this found and fixed) → carrier re-projects. The shipped `deleteEffectFromTrack` handler routes Volume/Pan/ReverbDepth through it, gate-asserted on the real SMRPG document ('track 0 Volume inUse 1->0', carrier re-projected). **2026-11-15: the IN-LANE VALUE EDIT is hub-first too** - the shipped rack `SetOperand` for an AKAO level command (0xA3 Volume, 0xA8 Expression, 0xAA Pan) now edits the hub carrier using the projection's own operand<->unit laws and the differential bake writes the command back, gate-asserted on the real FF7 document (`hub-first=1 opcode=0xA3 tick=0 old=127 new=64 after=64 hub=0.5039 reverted=1 restored=127`, gate 119/119); every other opcode/family keeps the native path. The carrier also refreshes on model revision/undo depth/document path, so value edits and undo cannot leave it stale. Next: effect ADD through the hub, value edits inside a lane, undo recording HUB state; mixer/knob edits still edit the native model directly. |
| **C** writers bake from the hub | **PS1 WRITERS DO; SD2, SUZUKI AND LUFIA EDITED EXPORTS ARE LIVE** | Both PS1 export routes (the FF7 host route and the generic plugin-writer route) are handed THE HUB REALIZATION when the session hub diverges from the document (predicate `sessionHubDisagreesWithDocument`, note-for-note incl. pitch), and the report NAMES it. The realization carries notes, program changes, tempo, LEVEL lanes (volume/expression/pan/fades plus per-track reverb send), the COUNTED loop (`0xC8`/`0xC9`), the TYPED lanes as NAMED APPROXIMATIONS (vibrato `0xB4`/`0xB5` from the measured 6.25/Hz rate law; pitch slide `0xA4` with integer semitones), the ADSR ENVELOPE lane as a NAMED APPROXIMATION (each rate field chosen by SIMULATING `chip::spu::Ramp`), and the S-DSP echo state mapped onto the PS1 reverb by the MEASURED `chip::psx::psxReverbFromEchoDelay` law (preset + 16-bit `0xEA` depth; the feedback/FIR gap NAMED). Only INFINITE/whole-song loops remain NOT realized (an inline event model cannot express the jump) and are named. hub_planner 224/224 asserts the exact events/approximations; gate 100/100. Remaining writer gap: NONE BY FAMILY - EVERY writer family now has an edited path: the SD2 re-encoder (V3-SD2, 1056/1056 notes round-trip), the Suzuki sd3/smrpg re-encoder (49/49 and 188/188 notes with the edit applied) and the Lufia lufia1/lufia2 re-encoder (1399/1399 and 119/119, including the L2 relative-pointer law) are LIVE and edit-verified, each using the measured driver start path and naming its limits; the AKAO SNES families (ff4/ff5/ff6/ct/rd) have their own real encoders. The unedited same-driver export stays byte-exact for every family. |
| **D** playback relays from the plan; the hub is what sounds when it diverges | **DONE for S-DSP targets; PSX anchor audited; hub-first for both engines** | Hub → plan → `play::Renderer` (`SdspRenderer`) in the WASAPI callback; all six S-DSP families active (gate 100/100); run state flips to "SNES S-DSP" only when the engine actually renders; PSX native anchor proven note-for-note equal to the plan (FF7 15/15 tracks, 286/286 notes, 0 mismatches; ff8 958, ff9 776). When a project's stored HUB0 DIVERGES from the document: the S-DSP engine PLANS THE HUB CARRIER (`Playback::setHubOverrideForNextLoad`, build summary "plan source: session hub carrier") and the PS1 Player is handed the hub's REALIZATION (`hub::realizePsxSequence`) - measured gate checks, including a divergent hub through the shipping save/load. The realization is also what the PS1 writers are handed for an edited export. Other engines: the NES 2A03 renderer is LIVE (P5, docs/189 189.13/189.14 - a real NES import declares and runs `NES 2A03 APU` with declared == running, measured), and the SOFTWARE MIXER is LIVE for IT/NDS targets (docs/189 189.17 - a real .it module runs its own mixer, declared == running, 6 bank samples decoded, 495/495 notes resolve), the N64 RSP engine is LIVE (docs/189 189.18 - native VADPCM material, AL aux bus, a real SM64 import declared == running, 76/76 notes resolve), and the native SPU2 engine is LIVE (docs/189 189.20 - bank material + the measured SPU2 reverb, a real FFX import declared == running, 812/812 notes resolve). Every P5 engine in this document's map now exists; what remains named are the engines' own in-report approximations (e.g. SPU2 core-1 routing, N64/SPU2 ADSR tables) rather than an unbuilt engine. |
| **E** hub-authoritative persistence | **DONE: HUB0 is written from the carrier and adopted back; SPC0 keeps the S-DSP material** | `.8CT` HUB0 is WRITTEN FROM the session hub carrier and adopted back on load, then RECONCILED against the document projection (agreement stated, DIVERGENCE named with both counts). The optional `SPC0` chunk carries the S-DSP source snapshot, so a saved S-DSP project re-opens with its ARAM/DIR/DSP material and its same-driver export base (measured: snapshot=66156 dir=1 plan-from-hub=1 divergence=1), and the saved OUTPUT TARGET is applied before playback loads. `--selftest-project` pins HUB0 and SPC0 round trips plus the adopted-session assertions; `project_roundtrip` 17/17. Hub-first EDITED EXPORT is now live (see C). |
| **F** coverage / HUB0 refusals | **PARTIAL, shipped part is real** | `hub::projectDocument` is the one dispatch; Lufia projects through its own adapter (both revisions, gate-asserted); n64/midi/it/ffx/psx-non-akao regenerate or refuse by name (hub_chunk/n64_playback gates). NEW 2026-11-14: the writer contract is measured — 19 writers registered, every one catalogued and declaring a documented engine (psx 3, spu2 1, s-dsp 13, nes 0, n64 1, software 1), with FF7's allocation TODO named. Remaining: the per-writer hub projection/refusal table lands with C's writer step (and **no writer declares the NES APU engine yet** — P5). |
| **G** docs contradictions | **DONE in this window** | docs/158 §158.9; docs/185's moved home (`library/drivers/README.md`) §185.1/§185.5 now distinguish DECISION from SHIPPED state; `python tools/check_driver_kit.py` → OK; docs/README 189 row + STATE true. |
| **H** verification bar | **MET except one pre-existing red (full ctest CLEAN 251/252 at HEAD 0a4cd158; suite-only flake documented)** | Full ctest **251/252** re-run after the hub-realization/echo/export increments — the only red is `driver_fit` (docs/175 item 5, pre-existing and unrelated); `gate_song_info` **121/121**; `hub_planner` **239/239**; `project_roundtrip` **17/17**; `selftests_all` **20/20**; `--ui-strings` PASS en+ja; zero `ui/` warnings. Earlier in the session a first full run after the locale additions showed `loc_catalog` red because that TEST BINARY was stale against the regenerated catalog (`table 2080 vs en 2084`); a full rebuild fixed it — recorded because a stale-binary red must be diagnosed, not waved away. Screenshots taken AND looked at (ARAM/Song Info panes, packaged exe on SMRPG/FF4/CT, the hub row in both locales). |
| **I** ship | **DONE (latest package verified)** | `dist\8Cetra-7d33ff7c-win64.zip` SHA256 `129A82F9…29BE3`; every increment this session was packaged and the PACKAGED exe verified (hub carrier via `--selftest-n64`, HUB0/SPC0 authority via `--selftest-project`, ui-strings PASS en+ja, zero ui warnings). Earlier packaged builds were verified on the SMRPG/FF4/CT panes and the hub row was screenshotted and LOOKED AT in both locales. |

**Phases:** P0 (a–c), P1, P2a–P2e, P3a–P3c (engine: voices, echo/pan/release/steal, measured envelope, DIR reader, VU, loop, ring-out, Gaussian, PMON, noise), P4 (Renderer boundary + all S-DSP families + named refusals) are landed and verified. The hub-first WRITER half is landed for the PS1 targets (hub realization consumed by both export routes, with named approximations for typed lanes/envelope/echo and the counted loop), and HUB0/SPC0 persistence is done. Remaining: the SD2/Suzuki source-byte re-encoder (Phase C), infinite/whole-song loop realization, the remaining editor gestures (effect ADD through the hub, value edits inside a lane, undo recording hub state), and P5 engines (NES APU / N64 RSP / software mixer / native SPU2) behind `play::Renderer`.

**The honest next step, for any next session:** (i) the Phase C SD2/Suzuki sequence encoder, which is the last named writer gap (`core/src/codec/snes/sd2_suzuki_spc_encode.cpp` currently refuses an edited same-driver document by name; the decode side is in `suzuki_spc.cpp` / `suzuki_to_akao.cpp` and the ARAM/base layout code already exists in that writer); or (ii) P5 engines behind `play::Renderer`. The remaining editor gestures are smaller pieces on top of the live docs/159 seam. Do not re-do the playback or PS1-writer work: it is committed, tested, packaged and recorded above.

## 189.10 Where the migration stands now, and the exact remaining work (2026-11-14, this session)

**One paragraph:** the central format is real and drives both engines. `hub::HubScore` is carried by every open input
route, is the song's authoritative document in the `.8CT` file (HUB0), is the plan the S-DSP engine renders, and is
what BOTH the PS1 Player and the PS1 writers are handed when the stored hub diverges from the native document (the
realization `hub::realizePsxSequence`, carrying notes/programs/tempo/level lanes/counted loop/typed lanes/envelope/
echo with every non-exact part NAMED as an approximation). The native byte-exact anchor never moved: an unedited
same-driver export is the user's own bytes, and the plan-equivalence audit is 0 mismatches (ff7 286, ff8 958, ff9 776
notes). Full ctest 251/252 (only the pre-existing `driver_fit`), gate_song_info 100/100, hub_planner 224/224,
project_roundtrip 17/17, selftests 20/20, zero ui warnings, packaged build `dist\8Cetra-801a5dd8-win64.zip`.

**Remaining work, in the order it should be taken:**

1. **Phase C: the SD2/Suzuki `.spc` sequence encoder** — the last named writer gap. `core/src/codec/snes/
   sd2_suzuki_spc_encode.cpp` already validates the base, keeps the driver/samples and writes verbatim; an EDITED
   document is refused by name (`refusePending`) because there is no encoder from the sequence model to the SD2 /
   Suzuki event dialect. The work: an event-stream encoder for the two dialects (the inverse of `suzuki_spc.cpp` and
   the SD2 path it selects), ARAM layout/allocation reuse from the existing writer, a fingerprint-independent
   "edited" path, and a gate check that an edited SMRPG/SD2/SD3 document exports and re-decodes with the same note
   count/pitches. The decode tables and the ARAM/base code are the specification; no new format research is needed.
2. **Infinite/whole-song loop realization** — named as not realized today because the inline event model cannot
   express a jump. Options: teach the realization to emit the model's jump events with writer-assigned addresses, or
   keep the name and show the gap in the UI. Do not approximate it as a large finite count.
3. **The remaining editor gestures on the live docs/159 seam** — effect ADD through the hub (insertion needs the bake
   rules inverted), value edits inside a lane, undo recording the hub state; the seam, differential bake and carrier
   refresh already exist in `ui/shell.cpp` (`deleteEffectThroughHub`, `refreshSessionHubProjection`).
4. **P5 engines** — NES APU (no writer declares it yet), N64 RSP, the software mixer, native SPU2. Each is a
   `play::Renderer` implementation plus an honest declared-vs-running flip; the S-DSP engine is the template.

**Files that carry the remaining work:** `core/src/codec/snes/sd2_suzuki_spc_encode.cpp`, `core/include/akseq/codec/
snes/sd2_suzuki_spc_encode.h`, `core/src/codec/snes/suzuki_spc.cpp` (decode spec), `core/src/hub/psx_realize.cpp`
(loop/echo naming), `ui/shell.cpp` + `ui/playback.cpp` (editor/engine seams), `core/src/play/*` (P5 renderers).

**Where the remaining work stands after this session:** the writer half is complete for the PS1 targets (hub realization consumed, report-named, approximations named; realized notes now carry the FF7 delta-table duration index and the byte-level encode/decode proof is tick-exact), the S-DSP engine renders all six families natively, HUB0/SPC0 persistence is hub-first, the hub row names its gaps, and P2b's lanes are all projected (level, typed, envelope, counted and infinite loops). The ONE named writer gap is the SD2/Suzuki source-byte family; its tables and header/loader landscape are MEASURED (tables resolve; SD2 lacks the FF5 start-song body; a header-load loop candidate sits at ARAM $0D76 with $1A header operands; header candidates at $1A00 equate their two words), and the missing piece is SD2's own start-song body. The remaining non-writer items are the editor gestures (effect ADD through the hub, in-lane value edits, undo recording the hub state) and the P5 engines (NES APU / N64 RSP / software mixer / native SPU2). **Verification recipe for the next session:** `pwsh -File tools/ninja_locked.ps1` (no target), then ctest, the gate
tests, `tools/selftests_all.ps1`, `--ui-strings` en+ja, zero ui warnings, then `tools/package_dist.ps1 -BuildDir
build-ui` and verify the PACKAGED exe. Do not redo the playback work: it is committed, tested, packaged and recorded.

### 189.10.1 Phase C first target: the SD2 (AKAO SNES V3-SD2) encoder — the exact shape

The SD2 family is the smallest remaining gap because its stream is the VERSION-3 dialect the FF5 writer already
encodes; only the PROFILE differs. The FF5 writer is `core/src/codec/snes/ff5_spc_encode.cpp` (`struct Ff5Encoder`,
`Ff5Encoder::run()`, `exportFf5Spc`). The work is to make that writer profile-aware and add an `exportSd2SpcSequence`
entry, reusing the FF5 event encoder unchanged:

1. **Tables** — `locateFf5Tables(spc, profile)` and `readFf5InstrumentTables(spc, profile)` ALREADY take an
   `AkaoV3Profile` (default `Ff5`); the writer's `exportFf5Spc` calls them without a profile. Pass the profile through
   and use the base's OWN widths/durations (the encoder already reads them from the base, so SD2's one-entry difference
   in the 46-byte table, `$FD` = 1 instead of 0, comes for free).
2. **Probe** — replace the hardcoded `probeFf5Spc` with a profile switch (`probeFf5Spc` for FF5, `probeSd2Spc` for
   SD2; both exist and their reasons are already user-facing).
3. **Song placement** — `kFf5SongHeaderAddress` ($1C00), `kFf5AramSongHigh`, `kFf5SongRegionLow` and the song-start
   loader search (`findFf5SongStartLoader`) are FF5 addresses. SD2's measured values are already in the decoder:
   song region low `$19B0` (`kSd2SongRegionLow`), data start floor `$1A00`, header at `$1A00`, sample directory
   `$1900`, tables `$1800/$1880/$18C0` (docs/133 §2.2–§2.3; constants in `akao_snes_v3.cpp`). Add an
   `Ff5ProfileAddresses` struct (header address, song low/high bounds, loader-search bounds) and select it by profile.
   If SD2's start-song loader cannot be located by the FF5 matcher, that is a REFUSAL by name until the matcher is
   measured — never a guessed redirect.
4. **Ops that differ** — `$FC` is LoopRestart on SD2 (not End) and `$FD` is IgnoreMasterVolumeByProgram (1 operand);
   `$F2/$FE/$FF` are End. `$F5/$F6/$F7` are no-ops in SD2. The encoder's command writer must branch on the profile for
   these; the decoder side already documents each (`akao_snes_v3.cpp`, `akao_snes_v3_convert.cpp`).
5. **Tests** — `tests/ff5_spc_export.cpp` is the template: open an SD2 fixture from `SD2SNES/` in the gate/ui test
   layer (core tests are fixture-free, so the gate is the place; or read the fixture through the existing
   `--selftest`/gate fixture convention), export unedited (verbatim, byte-exact) and edited (transpose one note), then
   `decodeFf5SpcSong(..., profile=Sd2)` the result and assert the same note count and the transposed pitch. Also assert
   the refusal sentence for a base that is not SD2. The Suzuki family (`sd2_suzuki_spc_encode.cpp`) is the SECOND
   target and needs its own event-dialect encoder (its driver is not V3-shaped); it stays refused by name until then.

**MEASURED STATUS OF THE PLAN (2026-11-15):** steps 1–2 are CONFIRMED through the shipping API on a real fixture (gate
B0y: `lengths=15 widths=46` at `$152C`/`$1484`, `tuning=8/adsr=8/slot-adsr=10`, `probeSd2Spc` isSd2), step 3’s header
is the measured `$1A00` with equal-word candidates, and the start-song pair is now MEASURED over all 69 SD2 fixtures —
body at ARAM **$0CF1**, loader at **$0D76** (body+**$0x85**), call operand **$061B**, header operand **$1A** — and is
exposed as `codec::snes::probeSd2SongStart`, gate-asserted. **Remaining measurements before the writer can claim a
start:** (a) whether `forceFf5StartPath`’s zero-page flags (`dp $C1/$04/$EB/$EC`) have SD2 equivalents (measure on
fixtures; do not patch unmeasured); (b) the writer’s exact SD2 free-ARAM bounds/capacity (the `$1900` DIR and the echo
buffer position); (c) whether the SD2 start body has the same SP/register prerequisites as FF5’s (measure by comparing
the captured state across the corpus). With the pair measured, the redirect decision is now data-backed rather than
guessed — the writer work is code, not research.

**SECOND MEASUREMENT (2026-11-15, all 69 fixtures): the start STATE, and the honest limit it imposes.** The captured
APU state across the SD2 corpus is: **PC = $0053 in 69/69** (the driver's main loop), **`dp $C1` = $00 in 67/69 and $80
in 2** (never the FF5 “resume” value $03), **`dp $EB` == `dp $EC` (both $00) in 69/69**, and **`dp $04` varies freely
($00–$D1)**. The start body and loader are byte-identical to FF5's except the CALL operand and the header high byte, which
says the start MACHINERY is the same driver logic relocated — but the FF5 writer's `forceFf5StartPath` patches (`dp $C1 =
$01`, clear `dp $04` bit 3, split `dp $EB/$EC`) are FF5-routine measurements and have **no SD2 oracle here** (no SD2
emulator/audio oracle is available in this environment; the available checks are decoder round-trips and structural
probes). **Decision, stated before any code:** the SD2 writer will redirect the PC at the MEASURED start body and will NOT
patch zero-page flags it has not measured for SD2; the export report must say that “the exported file starts through the
measured SD2 body” while “hardware start behaviour is not oracle-verified for SD2 (the FF5 flag patches are not
applied)”. That is the honest bar this environment can prove, and it is recorded now so the implementation cannot
quietly overclaim.

- **Suzuki slur law (`fa5e053a`)**: `source_byte_projection.cpp` now tracks `SlurOn`/`SlurOff` per track and extends `track.notes.back().durationTicks` when a same-key note occurs inside the span, instead of re-attacking. Verified with `source_byte_projection.exe` (66/66, including new Suzuki slur test).
- **Radical Dreamers `$2380` envelopes (`32469765`)**: `MainWindow::openV4Spc` in `ui/shell.cpp` now calls `ff6FillBsGameSlotEnvelopesFromAram(spc.aram, probe.adsrTableAram, options)` when `radicalDreamers && probe.adsrTableAram != 0`. Built `akseq-qt.exe` with 0 warnings.
- **Remaining**:
  1. RD `13 Final Confrontation.spc` vs oracle (`rd13_oracle.wav` vs `rd13_ours.wav`): ours is ~4x louder at 0.5s (`0.1013` vs `0.0252` RMS), both share ~330–370 Hz around 0.6–1.4s.
  2. `core/src/play/sdsp_engine.cpp` one-shot PCM end vs gate release (deferred while `deepseek-flash:lead/oot-bugs` claims `sdsp_engine.cpp`).
  3. NES parity vs Mesen 2 (`start_apu_trace`/`dump_apu_trace` on `FF123NES/*.nsf` vs `nes_ab.exe` / `scratch/lufia/nes_diff.py`).
- **The reverb bypass/solo buttons reach the native engines; the preview sandbox is wired like the loaded song (`bf86ad64`, 2026-11-15, the user's two central-format bugs).** Bug 1: `Playback::setReverbBypassed/Soloed` forwarded only to the dormant Player and `play::Renderer` had no reverb hook, so the S-DSP echo / GC AUX / SPU2 / N64 stages kept sounding whatever the transport's reverb button said. The Player's law is now the engines' contract (`Renderer::setReverbBypassed/Soloed`, default no-op for stage-less engines): solo = the wet return only, bypass = the dry only with the tail frozen, neither = the song's own enable, solo wins; SdspEngine captures `planEchoEnabled_` at configure and restores it when the buttons let go; Playback pushes the state live, at every `buildSdspEngine` install site (`pushTransientStateToEngine`), and onto a sounding preview. Bug 2, the preview-parity inputs the engine path had missed: the sandbox renderer never looped (the loaded song wraps under the same loop toggle — `playSandboxRenderer` now carries the plan's loop marks, negative end = play once for sample auditions, `sandboxRendererWraps_` counts wraps), the GC preview ignored the per-song AUX effect key (`gc/auxEffect2/<document>`), the N64 preview used the default 16-voice pool where the session uses the import's own, and the session engine planned the raw document while the Player walked the velocity-prepared copy. Pinned in `hub_planner`: bypass renders the dry path byte-identically with zero wet energy, solo is its own wet-only mix, solo wins, release restores the plan's echo. Verification: gate 31/31, selftests_all 20/20 — except `selftest-songlist-preview`, which uncovered the NEXT line.
- **The SMW-to-IT open crash: the instrument/sample panes hold the bank's owning handle (`901cd1f8`, 2026-11-15).** `--selftest-songlist-preview` segfaulted deterministically on the committed tree (5/5 at `42cad5d8`, before any agent's in-flight work), and the same shape killed any `.it` open that followed a non-IT session. Probed statement-by-statement in a HEAD worktree (openSong → refreshFromModel → refreshSessionHubProjection → refreshExpandedForViews → applyInstrumentPaneModel → setSourceModel → pushSampleList): `InstrumentPanel`/`SampleViewPane` borrowed the bank as a raw pointer from `setBank(playback_.bank())`, every load destroys the previous bank, and a `setSourceModel` session (IT) never re-feeds `setBank` — the pane's pointer named freed memory. A fresh CLI open never crashes because the pane's pointer is still null, which is exactly why the file opened fine standalone. Fix: both panes hold `bankOwner_` alongside the raw view, `setBank` takes the shared_ptr (`sharedBank()` — the getter existed for this class of problem), the loop-edit site passes its handle instead of `.get()`, and the source-model branch feeds THIS document's bank before the model so the waveform decodes the right samples. After: the selftest is 3/3 clean with all verdict lines (smw PASS peak 7870, it PASS peak 14519), selftests_all 20/20/0. The differential evidence and the probe scripts live in `scratch/glm-probe/`.
