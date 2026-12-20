# 83 — Enabling the FF8/FF9 output drivers: modular drivers, dynamic channel priority, effect mapping and VU meters

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status:** the design this round implements. The research it stands on is already in the tree:
`docs/78` (FF8's allocator, measured), `docs/82` (FF9's allocator and reserved voices, measured),
`docs/81` (the FF8/FF9 instrument standard, the driver-capability table and the bake), `docs/80`
(mapping-modal output audition), `docs/62`/`docs/61` (FF8 bank/driver format), `docs/69`–`docs/72`
(FF9 container/driver/bank), `docs/77` (the cross-driver opcode matrix), and `docs/65`'s export design.
This document turns that research into the plugin contract, the playback allocation model, the
effect-mapping rules and the acceptance list. It is the architecture of record for "input and output
drivers are plugins".

> **Update (2026-11-14).** The plugin contract and driver model below still hold. The canonical song
> model has since become the neutral hub (`core/include/akseq/hub/`; docs/158 and docs/189); the
> FF7-shaped `Sequence` + `AkaoBank` described in §1 is now the **AKAO-PSX projection** of the hub,
> not the product's centre. Read "canonical model" below with that projection in mind.

The user's request, quoted so the deliverable can be checked against it:

> "we need to start enabling FF8 and FF9 output drivers. That means we need to start using the dynamic
> channel priority output system and our VU meters need to show which dynamic channels are being engaged.
> FF8 and 9 tracks will stay importing as normal but the channel output will start being staggered like it
> does in the system, this should allow for more robust releases from the ADSRs and such. We also need to
> ensure that when FF8 output mode is enabled, and FF9 output mode is enabled, all imported converted
> effects map to their FF8 or 9 equivalents. … if the user is in FF9 output driver mode, and they import
> FF4 music and convert it, that PSF needs to export with FF9's driver and not FF7's. … keep input and
> output 'drivers' modular … so people can create their own input and output drivers."

---

## 1. What "driver" means in this build, after this round

Two different objects share the word, and the code now separates them:

| | **Input driver** | **Output driver** |
|---|---|---|
| Reads | a container (PSF/psflib image, SPC, ROM, …) | the canonical song model (`Sequence` + `AkaoBank`) |
| Produces | the canonical song model + import report | bytes for a target container (PSF) and a report |
| Decides | how bytes become events/programs | how events/programs become bytes; **which channel-allocation policy the target hardware uses**; which effects it can carry |
| Examples now | FF7 native decode; FF8 importer; FF9 importer | FF7 (host-image patch, the existing path); FF8 (V3_1 data overlay); FF9 (V3_2 data overlay) |
| Planned adapters | FF4/FF5/FF6 ROM/SPC imports, FF1/FF2/FF3 NES imports (their importers exist; they are wrapped by the same interface) | FF4/FF5/FF6/2A03 targets, third-party drivers |

The canonical song model is the **FF7-shaped `Sequence`** (`akao_seq.h`) plus an `AkaoBank`
(`play/akao_bank.h`). That choice is deliberate: every importer already produces it, the Player already
plays it, and every output driver can be written against it without knowing which game the song came from.
The consequence — and it is the honest limit of v1 — is that converting FF4 → FF9 goes *through* the FF7
model, so an FF4 effect that the FF7 model cannot express is not recoverable at export time. The mapping
report says so per event class.

## 2. The plugin contract (v1)

New public headers: `core/include/akseq/driver/driver.h` (interfaces) and
`core/include/akseq/driver/registry.h` (discovery/registration). Design rules:

1. **No UI, no globals, no I/O in a driver.** A driver is a pure function of its bytes plus an options
   struct; it reports through `base::Result` and a diagnostics vector. That is what makes a third-party
   driver testable and safe to fail.
2. **Stable string ids.** `"ff7"`, `"ff8"`, `"ff9"` are persisted in the settings file and in exported
   tags; a plugin's id is its ABI. Titles are catalogue keys (localizable), not ids.
3. **Versioned capability description, not booleans scattered in the UI.** A driver publishes its
   `AkaoVersion`, family, status (`Current`/`Future`), hardware budget and allocation policy. The UI reads
   that instead of hard-coding `driverId_ == "ff8"` checks (the mistake the old FF8 code records).
4. **Static registration now, dynamic loading later.** Plugins register at start-up through
   `akseq::driver::registerInputDriver()` / `registerOutputDriver()` (an initializer in the plugin's own
   translation unit). The registry is append-only and ordered; a duplicate id is a programming error and
   reported. Loading third-party `.dll`s is deliberately **not** in v1: it needs an ABI/version gate and a
   threat model before it is safe, and the user's goal (people can write drivers) is already met by
   "implement the interface, add the file, register it, we build it". `docs/84` has the contributor guide.
5. **The built-in drivers are registered through the same API a plugin uses.** If the interface is only
   used by external code, it drifts; the FF7/FF8/FF9 paths go through it, so the contract is exercised by
   the project's own tests.
6. **No fixture data in a driver.** A driver never embeds game bytes; the FF8/FF9 output drivers take the
   user's own container as the driver base (see §6) and the tests use synthetic images.

The interfaces (exact signatures in the header):

```cpp
struct InputBytes { std::span<const std::uint8_t> image; std::uint32_t loadVma; std::string path; };
struct ImportedSong { codec::akao::Sequence sequence; play::AkaoBank bank; std::string bankLabel;
                      std::string sourceDriverId; std::vector<std::string> report; };
class InputDriver {
 public:
  virtual std::string_view id() const noexcept = 0;
  virtual config::AkaoVersion version() const noexcept = 0;
  virtual bool canRead(const InputBytes&) const noexcept = 0;
  virtual base::Result<ImportedSong> read(const InputBytes&, const ImportOptions&) const = 0;
};

struct OutputRequest {
  const codec::akao::Sequence& sequence;
  const play::AkaoBank* bank = nullptr;
  std::span<const std::uint8_t> hostImage{};  // FF7 only: the image to patch
  std::uint32_t hostVma = 0;
  std::span<const std::uint8_t> driverBase{}; // FF8/FF9: the user's own container's flattened text
  std::string title;
};
struct OutputResult {
  enum class Form { SelfContainedPsf, MiniPsf } form = Form::SelfContainedPsf;
  std::vector<std::uint8_t> psf;   // the file bytes
  std::string libraryName;         // set for MiniPsf: the `_lib` value the user must place beside it
  std::vector<std::string> report;
};
class OutputDriver {
 public:
  virtual std::string_view id() const noexcept = 0;
  virtual config::AkaoVersion version() const noexcept = 0;
  virtual config::ChannelAllocation allocation() const noexcept = 0;  // playback policy
  virtual bool wantsDriverBase() const noexcept = 0;                  // FF8/FF9 true
  virtual base::Result<OutputResult> encode(const OutputRequest&) const = 0;
};
```

### 2.1 Registry

```cpp
void registerInputDriver(const InputDriver*);    // plugin initializer
void registerOutputDriver(const OutputDriver*);
std::span<const InputDriver* const> inputDrivers();
std::span<const OutputDriver* const> outputDrivers();
const InputDriver* inputDriverById(std::string_view);
const OutputDriver* outputDriverById(std::string_view);
```

Registration is by pointer to a function-local static object, so no allocation and no teardown ordering
problem. The registry rejects a duplicate id with a diagnostic and keeps the first registration (a plugin
cannot shadow a built-in silently).

## 3. Dynamic channel priority — the output system FF8/FF9 use

The two measured allocators (`docs/78`, `docs/82`) agree on the rule this build implements. Written as
the algorithm the Player runs **per note onset** (the drivers run it in their 240 Hz voice-sync pass; our
render loop runs per frame and queues onsets inside the frame, which is the same ordering because the
driver also defers the key-on to the frame's single KON):

1. A track that already holds a voice for the note just released flushes it first (KEYOFF); its voice is
   not free until `ENVX == 0`.
2. Else take the **lowest-numbered free voice** — a voice is free when its live envelope level
   (`ENVX`, 0..0x7FFF) is zero and it is not held by a track this tick.
3. Else **steal the voice with the strictly smallest signed priority `< 0x7FFF`**, lowest index on ties.
   The priority here **is the live `ENVX`**; there is no musical priority field, and the measured traces
   show exactly that (`docs/78` §priority, `docs/82` §priority).
4. Else **drop the note** and count it (the driver sets `player+0x1`).
5. A stolen voice is detached from every track, **fully reprogrammed** from the new track's cached state
   (VOL_L/R, pitch, SSA, ADSR1/2, LSAX), and keyed on with the frame's KON. The victim gets **no KOFF**:
   it is a hard cut, not a release. In our SPU model that is "silence the voice now, then load the new
   registers".
6. Because the released note keeps its voice while `ENVX` decays, the next note gets a different voice:
   **the channel assignment staggers across notes**, which is exactly what lets an ADSR release ring out
   instead of being cut by the next note on the same track.
7. FF9 additionally has the **reserved-voice cursor** (`FE 10`/`FE 11` and the per-track permission bits
   from `FE 1D`/`FE 1E`, `docs/82` §reserved): permitted tracks scan from voice 0, others from a cursor.
   This round implements the cursor and the permission bits, since the sequence model can carry them
   (they are already preserved as `FE 10/11/1D/1E` events in `Sequence`).

**Playback policy selection.** `PlayerOptions::allocation` (new enum
`play::ChannelPolicy { OneToOne, OneToOneWithReleaseAlternation, LowestPriority }`):

* `OneToOne` is the FF7 behaviour and stays the default, so nothing existing changes.
* `LowestPriority` is selected when the session's output driver is FF8 or FF9 — **including when the song
  was imported from FF4/FF5/FF6/FF1–3 and converted** — because the policy belongs to the hardware the
  user is exporting to, not to where the song came from. That is the user's request: "FF8 and 9 tracks
  will stay importing as normal but the channel output will start being staggered like it does in the
  system".
* `OneToOneWithReleaseAlternation` is the FF7 driver's own per-note alternation (Tifa's Theme). It is
  named in the enum because `docs/78` measured the difference, but this round keeps it a future row and
  says so in the UI rather than pretending the FF7 driver alternates by priority.

**What the Player exposes for the VU meters** (all lock-free atomics, read by the UI at paint time):

```cpp
struct VoiceStatus {
  bool engaged;          // the allocator holds this voice for some track
  std::uint16_t level;   // live ENVX 0..0x7FFF (the same number the allocator uses as priority)
  std::uint8_t track;    // which track the voice is currently serving (0xFF = none)
  std::uint32_t steals;  // how often this voice has been taken from another track (per render)
};
VoiceStatus voiceStatus(std::size_t voice) const noexcept;
std::uint32_t dynamicDrops() const noexcept;      // notes the allocator could not place
std::uint8_t voiceOfTrack(std::size_t track) const noexcept;  // the track's current voice, 0xFF = none
```

## 4. VU meters that show the dynamic channels

The transport's SPU channel strip already exists and is fed by `Player::soundingVoices()` /
`voiceLevel()`. The contract after this round:

* In `OneToOne` mode the strip keeps its current behaviour (voice *i* is track *i*; the existing render is
  unchanged).
* In `LowestPriority` mode every voice the allocator engages lights **when the allocator engages it**, so
  the user watches the staggered assignment: a new note lights a *different* strip channel than the
  previous note, and the previous one stays lit while its envelope decays.
* The strip shows which track a voice serves (the channel number/tooltip and, where the strip has room, a
  two-digit track label), plus a **DYN** badge and a drop counter when notes are refused.
* The data is the Player's own getters — no second model in the UI, no UI-side allocation. That is the
  rule the earlier rounds learned the hard way: a display derived from a different source than the audio
  is a screenshot that lies (`docs/67`'s theme).

## 5. Effect mapping: the FF7 model → the target driver's vocabulary

The mapping is a **module** (`core/src/codec/akao/akao_effect_map.cpp`), not a branch in the export path,
so it can be tested event-by-event and reused by every output driver:

```cpp
struct EffectMapReport {
  int identity = 0;       // same opcode and operands in the target
  int relocated = 0;      // same effect, different opcode/sub-op (FE space)
  int converted = 0;      // same effect, numerically rescaled (tempo divisor, tuning law, length forms)
  int approximated = 0;   // representable but lossy (e.g. looping structure)
  int dropped = 0;        // no representation; named in the diagnostics
  std::vector<std::string> diagnostics;
};
struct MappedSequence { codec::akao::Sequence sequence; EffectMapReport report; };
MappedSequence mapEffects(const codec::akao::Sequence& source,
                          config::AkaoVersion targetVersion,
                          const play::AkaoBank* bank);
```

Rules, from `docs/77` and `docs/63`/`docs/71`:

| FF7-model event | FF8 (`V3_1`) | FF9 (`V3_2`) |
|---|---|---|
| `A0` end | `A0` | `A0` |
| `A1` program 0..127 | `A1` art id (same) | same |
| `A2`,`A3`,`A4`,`A5`,`A6`,`A7`,`A8`,`A9`,`AA`,`AB`,`AC`,`AD`..`B3` | identity | identity |
| `B4`..`BF` LFO/ADSR | identity (the LFO forms are the same table family) | identity |
| `C0`..`C7` transpose/octave/reverb/noise/pitch-mod | identity | identity |
| `C8`,`C9`,`CA` loops | identity | identity |
| `CB` reset effects | identity | identity |
| `CC` legato on / `CD` legato off | `CC` = **slur on** (real), `CD` = **no-op** → mapped to `CC`; the off becomes a diagnostic | same |
| `D0`/`D1` full-length-note mode | no-op in V3.x | no-op |
| `D2`..`D9` pitch-mod/tuning/portamento | identity except `D8`/`D9` **tuning law**: FF7 `amount/128` multiplier vs V3.x signed pitch multiplier → recomputed | same |
| `DA`/`DB`/`DC`/`DD`..`DF` | identity | identity |
| `E0`..`E7` | **not in FF7's vocabulary**; FF8 `E0` is a track-flag command, `E1`–`EF` route to end | FF9 adds `E1/E2/E4/E5/E6` |
| `E8`/`E9` tempo / tempo slide | `FE 00` / `FE 01`; **BPM divisor must be rescaled** (`214.998204 → 218.453333`) | same |
| `EA`/`EB` reverb depth / slide | `FE 02` / `FE 03` | same |
| `EC`/`ED` drum mode on/off | `FE 04`/`FE 05` **and the kit must travel in the collection/sequence data**; a converted source has drums baked as programs, so this is a diagnostic, not a silent loss | same |
| `EE`/`EF` jump / conditional jump | `FE 06` / `FE 07` | same |
| `F0`/`F1` loop branch/break | `FE 08` / `FE 09` | same |
| `F2` no-attack program change | `FE 0A` | same |
| `F4`–`F9` overlay / alternate voice | **no representation** → dropped, counted | same |
| `FA`–`FC` unimplemented | dropped | dropped |
| `FD` time signature | `FE 15` | `FE 15` |
| `FE` measure | `FE 16` | `FE 16` |
| long notes / arbitrary durations | `F0`–`FB` explicit-length notes for anything the 11-entry table cannot express; a written span **over 256 ticks is expanded into a note byte plus chained `FC` explicit-length ties** (V3's normal long-span encoding), never dropped | same |
| ties/rests | `84`–`9E` + `FC`/`FD` explicit forms; spans over 256 ticks chain multiple `FC`/`FD` events | same |
| note the model carries as an ABSOLUTE key (`Event::key`, every non-FF7 importer) | the note byte carries the pitch class only, so the writer derives the octave and emits the `A5` OCTAVE state command before the note when it changes (and rewrites the pitch class if the opcode disagreed) | same |

The last two rows were implemented on 2026-10-20 after the PSX conversion measured both defects on the
real FF9 driver: without the `A5` derivation every converted song played octaves low (the oracle saw
PITCH `0x003F`), and the old "duration over 256 ticks" branch silently dropped 22 notes of FF5 PSX `101`.
`tests/v3_encode.cpp` `[4c]` now pins the exact bytes of a model with absolute keys and 1000/300-tick
notes, a 700-tick tie and a 1000-tick rest; the map report prints an expansion line instead of a drop.

Report rules: every dropped event increments `dropped` **and** names its class and count in the report;
"approximated" is only used where the audio can still be produced (e.g. an overlay voice folded onto the
primary). A conversion with a non-empty drop list still exports — the file is valid — but the export dialog
shows the report, and the test suite asserts the counts for a fixture song.

## 6. FF8 and FF9 output drivers: data-only export

The two export paths are data-only by design, for legal and practical reasons: **the app never ships or
emits Square's driver binary.** It emits the song's own data blocks and reuses the driver the user already
owns.

* **FF8** (`ff8` output driver, V3_1): like the FF8 PSF set, the file is a **MiniPSF** whose text is the
  per-song overlay (descriptor + sequence + instrument sets + drum kit + collection), carrying
  `_lib=ff8.psflib`. The user points the app at their own `ff8.psflib` (the PSF set already needs it);
  the exporter validates the lib's driver table addresses before writing. The overlay layout is
  `docs/62`'s: descriptor `[2, 0x14, seqSize, collOffset, collSize]` at `0x80100000`, sequence at
  `+0x14`, collection at `collOffset`.
* **FF9** (`ff9` output driver, V3_2): FF9's public set is self-contained (`docs/69`), so the exporter
  *composes* a full image: the base text (`0..0xF0000`, the driver + boot patch) comes from a
  **user-selected FF9 PSF** — `psfinfo --ff9-extract-base` writes that prefix — and the exporter puts the
  sequence at text `0xF0000` (VMA `0x80100000`) and the collection at text `0x110000` (VMA `0x80120000`),
  exactly where the driver's boot patch expects them (`docs/69` §4), then writes a self-contained PSF.
  The base is validated structurally (the two AKAO structures must be present in the template so the
  extracted prefix is from a real FF9 image; `docs/69` §8 predicate).

The **bank → collection encoder** is shared between the two: the `AkaoBank` is already stored as one
contiguous SPU image with absolute start/loop addresses and composed ADSR registers, so the collection
writer turns it back into `0x10`-byte art records relative to a chosen `spuDest`, emits the sample payload
at `+0x40+16*nArts`, and honours FF8's `nArts`/`startArt` limits (≤128/≤256; `docs/62` §4, `docs/72` §2).
The **sequence encoder** writes the header, track-pointer table (`slot + relative`, no `+2` bias, per
`docs/71` §1), track streams from the mapped events, and the instrument-set/drum offsets. For FF9 the
instrument-set offset is always non-zero (the detection predicate requires a set); what sits behind it is
chosen by `V3EncodeOptions::instrumentSetMode`: `Empty` (the default; sixteen `0xFFFF` slot pointers, so
an export that used direct `A1` arts stays the same output it always was), `Declared` (the caller's exact
slots/regions, for a converter that read a source's multisample table), or `DerivePerProgram` (one
full-range single-region slot per program the sequence names, as a strictly additive fallback — more than
sixteen programs keep their direct arts and are counted). The FF8 overlay writes no set (`instrRel = 0`),
as `docs/62`/`docs/85` measured. The PSX importers do not declare a set: their key splits are baked as
`A1` programs (one articulation per used VAB tone / SNTp record), which is the same audible result on the
V3 driver; the declared mode exists for a source reader that carries its own region table (`docs/107` §6.2).

**Why this is testable without the game data in the repo:** a round-trip test writes an FF8/FF9 file for a
synthetic `Sequence`+bank, then reads it back with `importFf8`/`importFf9` (which are in-tree and already
tested on the retail corpus) and asserts the sequence's notes, programs, tempo and sample payloads survive.
The FF9 path needs the base prefix; the test synthesises a minimal base image (a PS-X EXE header plus
zero padding is not enough — the extractor requires the two AKAO magics, so the test builds a synthetic
"driver base" whose structure satisfies the predicate) and documents that the real base is the user's.

## 7. What changes in the tree

| Area | Change |
|---|---|
| `core/include/akseq/driver/` (new) | the interfaces of §2 and the registry of §2.1 |
| `core/src/driver/registry.cpp` (new) | registry storage + built-in registrations |
| `core/src/driver/builtin_*.cpp` (new) | FF7/FF8/FF9 input adapters; FF7/FF8/FF9 output drivers |
| `core/src/codec/akao/akao_effect_map.*` (new) | §5 |
| `core/src/codec/akao/akao_v3_encode.*` (new) | the shared sequence/collection writer, parameterised by V3_1/V3_2 |
| `core/src/play/player.cpp` / `player.h` | §3: `PlayerOptions::allocation`, the allocator, `VoiceStatus` getters |
| `ui/shell.cpp`, `ui/transport*` (or the strip's owner) | §4: dynamic ring display, driver selection plumbing |
| `ui/export_dialog.cpp` | output-driver choice for the PSF export, full report |
| `config/driver.h` | FF8/FF9 status flips to `Current` **only when their output path is verified**; the capability flags become honest |
| tests | allocator, effect map, encoder round-trips, registry; plus the existing suite must stay green |

## 8. Increments and acceptance

1. **Architecture + registry + adapters** (this document + the headers). Acceptance: build green; a test
   enumerates the registry, asserts the ids/versions/budgets, and asserts FF7/FF8/FF9 inputs are reachable
   through the interface with the same results as the direct calls (FF8/FF9 fixture-backed).
2. **Dynamic allocation + VU** (§3, §4). Acceptance: a unit test with a synthetic sequence proves
   lowest-free → steal-lowest-priority → drop ordering, that a released voice is not freed until its
   envelope is zero, and that the per-voice `track`/`level`/`steals` getters agree with the audio path; a
   screenshot of the strip shows engaged dynamic channels staggered; FF7 playback is byte-identical
   (existing player tests unchanged).
3. **Effect map** (§5). Acceptance: a table-driven test maps a synthetic sequence carrying one of every
   class and asserts identity/relocation/conversion/drop counts; tempo rescaling is exact to 1 LSB;
   `docs/77`'s table is the reference.
4. **FF8 output** (§6). Acceptance: round-trip through `importFf8` on a synthetic song; the exported bytes
   validate against the FF8 importer's structural checks; the report lists the dropped classes.
5. **FF9 output** (§6). Acceptance: round-trip through `importFf9` from a synthetic base; the exported
   file flattens with the project loader and imports with the same notes/programs.
6. **UI integration**: output-driver choice in the export dialog and session driver switch; converting
   FF4/FF5/FF6/FF1–3 then exporting to FF9 writes an FF9 PSF (the user's acceptance sentence); screenshot
   of the driver choice and the dynamic strip.
7. **Verification bar**: zero warnings, every `ctest` listed by `ctest -N` green, every `--selftest-*` 0,
   `--ui-strings` en+ja, screenshots looked at, `package_dist`.

## 9. Risks and honest limits at v1

* **The FF7 model is the interchange format.** Effects the FF7 model cannot represent (FF8's overlay
  voices, FF9's patterns) cannot survive a conversion even if the target driver has them; the effect map
  reports them. A later "rich model" is a bigger change than this round.
* **Instrument granularity.** FF7 programs are single articulations; FF8/FF9 instruments are key-split
  region lists plus a drum kit. A converted song exports as one articulation per program (direct `A1`
  arts), which is faithful to what the model holds but does not rebuild the original key splits. A future
  export can group programs back into instrument sets (`docs/81`'s bake is the reverse direction).
* **Drum kits.** FF7's `0xEC` kit and the V3.x drum kit are different layouts. Converted sources bake
  drums as programs (the FF8/FF9 importers do), so exporting them re-emits programs; a native FF7 source
  with `0xEC` exports with the kit dropped and counted.
* **Allocator fidelity.** Our SPU model's `ENVX` is the same quantity the hardware exposes, but our render
  loop allocates at frame boundaries while the driver allocates in its 240 Hz pass; the ordering within a
  frame is the same (driver defers key-on to the frame's KON), and the test pins the ordering rather than
  claiming cycle parity.
* **Driver bases are the user's data.** FF8/FF9 export requires the user's own container (or the extracted
  prefix). The app says so; it never embeds or downloads a driver.
* **Dynamic plugin loading** is out of scope for v1 (§2 rule 4): the registration API and the contributor
  guide are the deliverable, with the ABI gate named as the prerequisite for `.dll` loading.
