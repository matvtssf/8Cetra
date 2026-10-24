# 138 — Impulse Tracker (.it): the input/output driver

Status: in flight (2026-10-24). This is the index for the workstream; the four codec files have their own
documents: [139](139-it-container.md) (container reader), [140](140-it-import.md) (import mapping),
[141](141-it-export.md) (output writer), [142](142-it-bank.md) (samples/instruments → PSX bank + list model).

---

## 1. The user's request, verbatim

> Okay we need to start supporting impulse tracker files. This is gonna be a tough one.
> https://github.com/herrnst/impulsetracker The official 1990s source code for impulse tracker.
> This is going to be interesting. So.. we have to figure out how we're going to do this.
>
> 1. It will be an input / output driver.
> 2. It supports 64 tracks. I believe we support that now.
> 3. 1 note per channel/track
> 4. We need to translate and support all vibrato / tremolo LFOs / speeds / depths
> 5. All volume/pitch envelopes should be baked into the sequence if possible
> 6. all samples should be imported into the sample list, all instruments that use those samples and mapped
>    should be shown in the instrument list
> 7. We don't currently support note Velocity tabs. We should start supporting that but only use it for
>    Impulse Tracker for now (we'll support velocity in imported MIDI later but we need to refine it)
> 8. No reverb is used in Impulse Tracker.

And the follow-up that makes verification concrete:

> There are plenty of Final Fantasy style remixes in I:\music work\spc and I:\music work\sources such to test.
> We don't have an impulse tracker MCP tester app so it's fine we'll just do what we can for now.

That last sentence sets the verification bar for this round: **the user's own 469-module corpus is the
oracle**, plus independent implementations as cross-checks. There is no IT player in this repository to
compare against sample-by-sample, so nothing in this workstream may claim audio-parity that was not
measured; what IS measured is container fidelity, import census, and write→read→import round trips.

## 2. What Impulse Tracker is, for this project's purposes

A PC tracker by Jeffrey Lim (1995–1999), the last and most capable of the DOS-era trackers. Its file is a
module, not a console program: **orders** name **patterns**; a pattern is rows × channels; a cell has a
note, an instrument, a volume-column command and an effect-column command; **instruments** carry a
120-key map to **samples** plus three multi-point envelopes (volume, panning, pitch) and autovibrato;
samples are 8/16-bit mono/stereo PCM with forward/ping-pong loops and two compression schemes (2.14 and
2.15). The mixer is software: 64 channels, 32/64 voice mixing in the original, no fixed sample RAM.

That is the whole reason this is a different kind of driver from every console source in this build:

| | console source (FF/SNES/DS/…) | Impulse Tracker |
|---|---|---|
| where the music lives | a program image for fixed hardware | a data file for a software mixer |
| channels | the hardware's voice count | 64, always |
| envelope | the driver's own per-note ADSR fields | arbitrary multi-point envelopes, baked per note |
| LFOs | a few fixed driver laws | per-instrument autovibrato + per-cell effect columns |
| velocity | absent (AKAO hard-codes 127) | the volume column's Set Volume is the per-note level |

## 3. Architecture

Four codec files, one family, the Nintendo-DS split (`codec/nds/`: `nds_seq` → `nds_bank` → `nds_import`):

```
                        core/include/akseq/codec/it/it_module.h
                        ┌───────────────────────────────────────────────┐
 .it bytes ───────────► │ it_module.cpp : readItFile / looksLikeItFile  │  container only:
                        │   header, orders, patterns, instruments,      │  no canonical model
                        │   samples with decoded PCM                    │
                        └──────────────┬────────────────────────────────┘
                                       │ codec::it::Module
                   ┌───────────────────┴────────────────────┐
                   ▼                                        ▼
   it_bank.cpp : buildItBank                  it_write.cpp : writeItFile
   samples → PSX ADPCM, instrumentModel       canonical model → Module → .it bytes
                   │                                        ▲
                   ▼                                        │
   it_import.cpp : importIt(Module) ──► Sequence + AkaoBank + InstrumentModel + NoteVelocities
                   │
                   ▼
   driver::ItInputDriver / driver::ItOutputDriver (core/src/driver/builtin_*.cpp)
```

Why the split matters here rather than being ceremony:

* the **container** can be tested against ITTECH.TXT and the local independent implementers without a
  player, a bank or a target model;
* the **bank** can be tested from synthesized `Module` values (sine PCM, known loops) without a parser;
* the **importer** is the only file that knows the canonical model, so when a target-vocabulary decision
  changes there is one place to change;
* the **writer** produces `Module` values and serializes them, so write tests can assert on a data
  structure rather than on byte offsets.

The two driver adapters are thin, by the plugin contract (`core/include/akseq/driver/driver.h`,
`docs/83`, `docs/84`): a driver is a pure function of its bytes plus options, `id()` is stable and
persisted, capabilities are published rather than sniffed.

## 4. Decisions (and the reasons)

### 4.1 64 tracks — an existing model capability, now used

`codec::akao::kMaxModelTracks` is already 64 (it was raised for the PS2/FFX family, `akao_seq.h`), so the
model can carry IT's 64 channels without widening anything. The driver row states 64 hardware channels
and 64 tracks; playback uses the Player's dynamic allocator (`ChannelAllocation::LowestPriority`) because
64 written tracks sound over the emulated SPU's 24 voices, exactly as the PS2 rows do over 48.

### 4.2 1 note per channel/track — inherent, and checked

IT patterns carry at most one note per channel per row; the model's one-note-per-track-per-tick rule is
therefore satisfied by construction. The importer asserts it (two notes on one channel at one tick is a
malformed pattern, and is diagnosed rather than silently keeping the last).

### 4.3 "All vibrato / tremolo LFOs / speeds / depths"

The model's LFO vocabulary (`0xB4/0xB5/0xB6` vibrato, `0xB8/0xB9/0xBDE` tremolo, `0xBC/0xBD/0xBE` pan LFO)
is not a superset of IT's: the tracker's LFOs have their own speed/depth units, a per-instrument sweep,
four waveforms (sine, ramp-down, square, random) selectable per cell, and per-effect depth overrides. So
the importer does both, per site:

* **arm** the canonical LFO event when the shape/rate/depth convert exactly (the common sine case);
* **bake** the LFO into per-tick events when it cannot be expressed — pitch modulation as `0xA4` pitch
  slides, tremolo as `0xA3`/`0xA8` volume events, panbrello as `0xAA`/`0xAB` pan events — so the sound is
  right even where the vocabulary is not;
* **count** every class and report the split, so "supported" is a number rather than an adjective.

### 4.4 "Envelopes baked into the sequence"

A PSX voice's ADSR register cannot express a 25-point arbitrary envelope, so the volume/pitch/panning
envelopes are evaluated per tick at import time and written as `0xA3` Volume, `0xA8` Expression, `0xAA`
Pan and `0xA4` pitch-slide events on the track (sustain/loop semantics and the carry flag applied). The
bank's articulation ADSR is derived from the envelope's first segments so the voice envelope does not
fight the baked curve. Cross-check for the future: `edit::effectLanes` reads those same events, so the
baked automation shows up as the Volume/Pan/PitchMod lanes.

### 4.5 Samples and instruments in their lists

Every module sample becomes a bank articulation (transcoded to PSX ADPCM so the existing Player can sound
it) AND a `config::Sample`; every module instrument becomes a `config::Instrument` whose `regions` are its
120-key map resolved to bank programs (names included). That is what the Samples and Instruments tabs read
— the user's "all samples … sample list, all instruments that use those samples … instrument list".
Full details in docs/142.

### 4.6 The Velocity tab — the model's Materia extension, switched on for IT

The per-note velocity table already exists (`edit::NoteVelocities`, `edit::expandVelocityForPlayback`,
`EffectKind::Velocity`) and was deliberately left unused: "this front end has no velocity extension"
(`ui/effect_lanes_view.cpp`), and the shell passes nullptr. IT is the first source that fills it: the
volume column's Set Volume (0..64) at a note row maps to the note's velocity (→1..127, 127 when absent),
and the result travels in `driver::ImportedSong::velocities`. The shell then (a) keeps the table in its
document state and undo snapshots, (b) passes it to `effectLanes`/`effectRack` so a **Velocity tab**
appears, (c) applies it at render time through `expandVelocityForPlayback`, and (d) edits it by dragging
in that lane. The user's ruling is that this is IT-only for now; imported MIDI velocity comes later after
the semantics are refined.

### 4.7 No reverb

IT has no reverb unit. The imported `Sequence` sets `reverbType = 0`, emits no `0xC2` reverb-send events
and carries no `SnesEchoState`; the export writes no reverb controls. (The model's song-level effect tab
therefore reads OFF for an IT song rather than showing a leftover preset.)

### 4.8 Timing: IT's native 24 ticks per beat

IT's tick is `2.5/BPM` seconds and a beat is `60/BPM` seconds — **24 ticks per beat**, exactly. The import
sets `sequence.ppqn = 24` and one model tick = one IT tick, so the model's BPM equals the tracker's BPM
(the Player's tempo law then reproduces IT's tick wall-clock exactly) and no resampling of event times is
needed. The export inverts the same law: `IT_tempo = 2.5 · ppqn · modelBpm / 60` (docs/140 §2, docs/141
§2). Every other importer in this build uses ppqn 48; 24 is not a deviation from a law, it is the source's
own grid, stated once in the importer and once in the writer.

### 4.9 The output direction

The user asked for an output driver, and the same-id target rule (`config::kSourceOutputTargets`,
`driver::outputTargetForSource`) makes an IT session target `it`. The writer builds a `Module` from the
canonical sequence + bank and serializes it (uncompressed samples, S3M-style pattern cell packing, tempo/
speed derived from the model, loops via a `Bxx` jump). Fidelity is documented honestly in docs/141: the
model is FF7-shaped, so an IT→IT round trip preserves notes/orders/loops/tempo and samples/loops to the
documented tolerance, while an arbitrary PlayStation song exported to `.it` is a conversion, not a
reconstruction.

## 5. Where the code lives

| path | what |
|---|---|
| `core/include/akseq/codec/it/it_module.h`, `core/src/codec/it/it_module.cpp` | container reader (docs/139) |
| `core/include/akseq/codec/it/it_bank.h`, `core/src/codec/it/it_bank.cpp` | samples/instruments → bank + list model (docs/142) |
| `core/include/akseq/codec/it/it_import.h`, `core/src/codec/it/it_import.cpp` | module → canonical model (docs/140) |
| `core/include/akseq/codec/it/it_write.h`, `core/src/codec/it/it_write.cpp` | canonical model → module (docs/141) |
| `core/src/driver/builtin_inputs.cpp`, `builtin_outputs.cpp` | the `it` input/output driver adapters |
| `core/include/akseq/config/driver.h` | `AkaoVersion::ImpulseTracker`, the `it` row, the `{"it","it"}` target |
| `core/include/akseq/driver/driver.h` | `InputKind::ModuleFile`, `OutputForm::ModuleFile`, `ImportedSong`'s `instrumentModel`/`velocities`/`versionText`/`songName` |
| `tests/it_module.cpp`, `tests/it_bank.cpp`, `tests/it_import.cpp`, `tests/it_write.cpp` | the four test targets |
| `tools/ittool.cpp` | headless container/import/export report over a corpus file |
| `ui/` (shell + effect rack) | the Velocity tab and the `.it` open path |

## 6. The corpus and the reference implementations

* **Corpus** (read-only, never committed): `I:\music work` — 469 `.it` files at depth ≤ 2, including the
  user's Final Fantasy remixes (`ff5p_atma.it`, `ff6_troian.it`, `ff7_boss_redone.it`, `ff7_judgement.it`,
  `CTTHEME.IT`, `ff3end-a.it`, `ff4dead.it`, …), OpenMPT autosaves, IT 2.00-era files and sample-mode
  modules; plus `.its` sample files, `.mptm` OpenMPT modules and one `.s3m`.
* **Reference readers** (read, never copied): ITTECH.TXT (format authority), the user's link
  `https://github.com/herrnst/impulsetracker` (the 1990s source — the authority for per-tick effect
  semantics), `I:\music work\spc\it2amk\pyIT.py` + `pyitcompress.py` (an independent Python reader/writer
  and the compression reference), and the OpenMPT/Schism/Furnace binaries under
  `I:\music work\Trackers`.

Fixtures are never committed (dossier D9): every corpus section in the four test targets exits 3 (CTest
SKIP) when the drive is absent, and the synthetic spec-derived cases always run.

## 7. Verification record

Filled in as the workstreams land; the exact commands and results live in docs/139–142 and in the commit
messages. The bar for this round:

1. the four IT test targets build warning-free (`/W4 /permissive-`) and pass, including their
   fixture-free spec cases;
2. the container reader accepts every readable module in the corpus (diagnosing rather than crashing), with
   the census recorded in docs/139;
3. the importer's corpus section imports a representative set with sane track/note/effect counts
   (docs/140);
4. write → read → import round trips preserve the semantic counts on real modules (docs/141);
5. the `it` input/output drivers are registered and resolvable through the plugin contract, and
   `outputTargetForSource("it")` answers `it` (never `ff7`);
6. the full `ctest` suite is green, `--ui-strings` resolves in both locales, and the app's own selftests
   still exit 0;
7. one packaged build (`tools/package_dist.ps1 -BuildDir build-ui`) so the user's binary carries it.

There is no Impulse Tracker emulator/MCP tester on this machine and the user has accepted that limitation
for this round; anything that would need a tracker reference render is listed under "open items" in the
four sub-documents instead of being claimed.

## 8. Open items

Tracked in the four sub-documents; the cross-cutting ones are:

* **Audio reference.** The user has `.mp3`/`.wav` renders beside many modules in `I:\music work`; a future
  round could compare onset timing against those to pin the envelope/LFO bake against a tracker render.
* **Effect-column completeness.** IT's `Z` filter/resonance and NNA/DCT/DCA have no canonical-model
  equivalent; the importer names them as dropped rather than inventing behaviour (docs/140 §5).
* **IT 2.00-era instruments.** The pre-2.04 "old format" instrument header is decoded defensively; the
  corpus census in docs/139 records how many of the user's files use it.
* **Velocity semantics refinement** with imported MIDI (the user: "we'll support velocity in imported MIDI
  later but we need to refine it").
