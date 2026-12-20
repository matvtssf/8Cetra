# 74 — The FF9 input driver: implementation plan, reuse map and acceptance tests

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status:** the plan this round implements. It is the FF8 plan's shape (`docs/68`) with FF9's measured
differences folded in. The measured facts are `docs/69`–`docs/72`; this document is about **code**.

---

## 1. What is being built, and what is not

**Built:** `core/include/akseq/codec/akao/akao_ff9_import.h` and
`core/src/codec/akao/akao_ff9_import.cpp`:

```cpp
bool looksLikeFf9Image(std::span<const std::uint8_t> image) noexcept;
Result<Ff9Import> importFf9(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                            const Ff9ImportOptions& options = {});
std::shared_ptr<const play::AkaoBank> arrangeFf9BankOnFf7(
    const play::AkaoBank& host, const std::vector<int>& programRow,
    const std::map<int, int>& mapping);
```

with the FF8 twin's result shape: `Ff9Import { Sequence sequence; AkaoBank bank; Ff9ImportStats stats;
std::vector<int> programArtIds; std::vector<Ff9InstrumentRow> instrumentRows; std::vector<int>
programRow; }` and `Ff9ImportOptions { bool mergeEmptyTracks = true; }`.

**Not built:** no FF9 player, no FF9 output driver/encoder, no dynamic channel allocator, no FF9 export
path, no sample catalogue names. The user's scope rule ("treat FF9 → FF7 as a conversion") is the design
constraint, exactly as FF8.

## 2. Reuse map: what is version-agnostic and what is V3_2-specific

The FF8 importer is 2,108 lines. The FF9 importer is a copy adapted at the seams below; the alternative
(generalising the FF8 file with a version parameter) was rejected because it would put FF8's proven code
and the 86-document FF8 test at risk for no shared-code benefit: the shared parts are already plain
functions, and the version-specific parts are constants and three functions.

### 2.1 Version-agnostic — copied unchanged

| Area | FF8 code | Why it carries |
|---|---|---|
| `Image` reader (`atOff`, `u8Off`, `u16Off`, `u32Off`, `containsOff`) | lines 40–134 | image-offset addressing; identical need |
| `Event`/`Sequence` construction and the FF7-shaped output model | via `akao_seq.h` | the target is FF7's model in both paths |
| track merge with handoff resets (`mergeEmptyTracks`) | 1,750–1,900 | the algorithm is format-agnostic; only the in/out track list differs |
| ADSR composition (`composeMelodicAdsr`, `composeDrumAdsr`, `sustainModeBits`) | 633–672 | FF9's region/drum record bytes have FF8's meaning (`docs/72` §7) |
| pitch multiplier → cents (`pitchMultiplierCents`) | 677–685 | same `s16` law |
| bank synthesis (copy spans, build `AkaoBank`, program map, `programArtIds`) | 1,380–1,600 | same output object; `startArt` makes FF9 *simpler* (absolute ids) |
| walker skeleton (tick accounting, loop frames, alias inlining, program baking, `A1`-before-note emission) | 977–1,360 | FF9's language is the same skeleton with a measured table |
| `arrangeFf8BankOnFf7` | 2,020–2,100 | copy/rename; the host-bank redirection is format-free |

### 2.2 V3_2-specific — changed

| Area | FF8 | FF9 |
|---|---|---|
| Overlay discovery | descriptor `[2, 0x14, …]` at `0x80100000`, seq at `+0x14`, collection at `overlay.coll` | **none**: `AKAO` sequence at `AKAO 0x80100000`, collection at `0x80120000` (`docs/69` §2) |
| Driver tables | read from the image at `0x800516F8`/`0x80051758`/`0x800517D8` | **compiled-in**: FF8's static table + V3_2 additions (`docs/71` §3; `docs/69` §5) |
| Collections | three (two shared + song), load order matters | **one** per song; art space absolute 0..255 with `startArt`/`nArts` (`docs/72` §2) |
| Art array size | 128 | **256** absolute ids |
| Drum bounds | to the song collection minus 4 | **to `seq+4+blockSize-4`** (`docs/72` §4) |
| `FE 07` | treated as an unconditional jump with `rel` at `payload[0]` (base `pc+2`) | 5-byte `FE 07 <cond> <s16>`, consumed and **fallen through** (`docs/71` §5) |
| Tempo | convert with `214.998204/218.453333` | **same ratio** (both are late-AKAO `/218.453333`), so the existing constant is reused |
| Detection | `FF8PATCH.EXE` / "Final Fantasy 8 psf driver" strings | structural predicate (`docs/69` §8) |
| `0xE1/E2/E4/E5/E6` | end/generic | real V3_2 lengths (2/1/3/3/3); only `0xE6` occurs in the corpus |
| `0xA0` | end (FF8 code already) | end, confirmed 102 tracks |
| `blockSize` bound | `seq+4+blockSize` | same |

### 2.3 The one deliberate behavioural difference

`FE 07` is consumed but **not taken** (FF8 has no `FE 07` events, so its code path is untested anyway).
Reasons in `docs/71` §5. The stat `conditionalJumps` reports the count so a future trace can settle it
without a silent change.

## 3. Conversion rules (the FF8 rules, restated where FF9 differs)

1. **One static channel per track.** No `0xF4` is emitted; the existing Player maps track *i* to voice
   *i*. Songs with more tracks than 24 are merged with handoff resets when the option is on (default),
   and dropped alias-first when it cannot fit (`docs/68` §4's algorithm, unchanged).
2. **Regions and drum notes are baked into the sequence, not modelled as instruments.** Every distinct
   `(articulation, composed ADSR)` becomes a bank program; an `0xA1` is emitted before a note when the
   program changes. This is the user's standing instruction and FF8's proven path.
3. **The sample bank is synthesized.** All samples of the song's collection that any used program
   references are copied verbatim into one contiguous SPU image; addresses are recomputed. FF9 has no
   shared collection to union (`docs/72` §6), so the bank is exactly the song's own arts.
4. **Loops are unrolled to intro + two passes** and the sequence is left linear; the container `length`
   tag is what the renderer uses to stop (`docs/71` §5, `docs/63` §7.3).
5. **Alias inlining** — unchanged.
6. **Programs are A1-addressed, so ≤256.** `kMaxPrograms = 256` stays; `kMaxLibraryPrograms = 4096`
   (mapping-modal audition programs) stays. `docs/75` §6 states the projection rule.
7. **What is counted but not mapped:** `FE 01/03` fades, `FE 10/11/1D/1E` voice reservations, `FE 0E/0F`
   pattern events (absent), `0xE6` rate fade (its width is consumed, its effect skipped), region volume,
   drum attenuation/pan, and every per-note envelope override the FF7 articulation cannot carry. All are
   in `Ff9ImportStats` and printed by `psfinfo --ff9-import`.

## 4. App integration (mirrors the FF8 path)

1. Detection in `MainWindow::openSong` **before** the FF7 decode and after FF8's check; the FF9 image
   must **not** become `flattened_` — keep a real FF7 host image for export, exactly as FF8.
2. Pass the synthesized bank as the `Playback` override labelled `FF9 sample bank (N channels, M
   programs)`; set `driverId_ = "ff9"`.
3. Preserve the override across `commitEdit`, `undoEdit`, `redoEdit`, reverb changes and MIDI-import
   reloads (the FF8 round's reload-override fix sites).
4. **Mapping modal**: rows are instruments (each valid slot, the direct-`A1` arts the song uses, the drum
   kit), with the same instrument-row audition columns the FF8 modal has; the "merge tracks with empty
   parts to fit all channels" switch is present, checked by default, styled like the NES noise switch
   (label left, indicator right, right-aligned); en + ja catalogue entries; disabling it re-imports with
   merge off before arranging/loading. `dialogForCheck("ff9map")` exists so the modal is photographable.
5. `psfinfo --ff9-import`, `--ff9-render`, `--ff9-no-merge`; `--ff9-library` for the census (`docs/75` §7).

## 5. Risks and their mitigation

| Risk | Mitigation |
|---|---|
| A table hole in some song's live table makes the compiled table wrong for a future document | the table is compiled from FF8's static image + V3_2 additions; a document whose *per-image* table disagrees on an opcode it actually uses is reported as a diagnostic and fails the import rather than silently desyncing (a `lengthMismatches` stat) |
| >24-track songs lose content | merge with handoff resets (default), `mergeFailed` reported; 14 songs affected, expected by the user's scope |
| `FE 07` branch choice | counted (`conditionalJumps`), fall-through documented; one-line change if a trace proves otherwise |
| Memory: a 428 KiB song bank per import | synthesized only for the opened song; no corpus-wide load (`docs/75` §5) |
| The 32-art documents' absolute ids | `startArt` handled; tests cover `119` and `209` specifically |
| 416's appendix | parser bounds every structure by its own declared size; test opens 416 |

## 6. Acceptance tests (`tests/ff9_import.cpp`)

The FF8 test file is the template. The FF9 file must cover:

1. **Fixture gate**: `AKSEQ_FF9_DIR` (default `FF9PSF`); skip with exit code 3 when absent.
2. **All 108 import**: every document yields a non-empty sequence, a bank, >0 tracks and notes; no
   document raises an error.
3. **Representative song structure**: `105 Vivi's Theme` (15 tracks, drums) — header id/blocksize/reverb,
   track count, tempo event count, bank program count, `programArtIds` all resolve to the collection's
   art range, drum record count matches the measured table bound.
4. **Drum-heavy song**: `118 Battle` — drum notes > 0, every drum program's art ∈ range, drum program row
   = 300.
5. **Absolute-art document**: `119 Fanfare` (startArt 192, 32 arts) and `209 Ukulele de Chocobo`
   (startArt 96) import and every region art is in `[startArt, startArt+nArts)`.
6. **Merge-fit and merge-impossible songs**: a song with >24 tracks (`416 Final Battle`, 32) imports with
   and without `mergeEmptyTracks`; with merge on, kept tracks ≤ 24 and `mergeFailed` reported honestly.
7. **No forbidden opcodes emitted**: no `0xF4`, `0xF8`, `0xEC`, `0xED` in any converted track (the FF8
   test's assertion, reused).
8. **Tempo/length**: `105`'s first tempo converts to a period matching `BPM = tempo/218.453333` rescaled
   by `214.998204/218.453333` within 1 unit.
9. **Every sample imported**: for `105`, the set of sample offsets in the synthesized bank equals the set
   of offsets of the arts its programs reference; sample bytes ≤ collection `sampleSize`.
10. **Render RMS**: `psfinfo --ff9-render`-equivalent in-test render of 1–2 s has float RMS above a noise
    floor (the FF8 test's method).
11. **Arrange redirection**: `arrangeFf9BankOnFf7` with a synthetic host bank maps a row's programs to the
    host articulation and leaves unmapped rows on the host's own mapping.
12. **Detection**: `looksLikeFf9Image` is true for all 108 and false for a synthetic FF8-shaped image and
    a synthetic FF7 image; a `.minipsf`-style image with only the base text (no sequence at
    `0x80100000`) is refused.

`tests/CMakeLists.txt` gets a `ff9_import` block copied from the `ff8_import` block.

## 7. Future rounds (explicitly deferred)

* Dynamic channel allocation and the >24-track problem's real answer.
* An FF9 output driver/encoder (needs its own design round: pattern events, `E1/E2`, `E4..E6`, the driver's
  own tables, a bank builder with `startArt`).
* A library browser with on-demand loading (`docs/75` §7 is the design; only the headless census ships
  this round).
* Portamento/slur semantics beyond what FF7's model carries, and the FF7 articulation's inability to hold
  a per-note envelope override.

## 8. Checklist (every item shipped; `docs/76` records what actually landed and how it was verified)

- [x] Research set `docs/69`–`docs/75`.
- [x] `akao_ff9_import.h/.cpp`.
- [x] `tests/ff9_import.cpp` + CMake block.
- [x] `psfinfo --ff9-import/--ff9-render/--ff9-no-merge/--ff9-library`.
- [x] UI detection, override, reload sites, mapping modal, `ff9map`.
- [x] Capacity groundwork (`docs/75` §8's safe increases) and the census tool.
- [x] `docs/76` implementation companion; `docs/README.md` rows.
- [x] Zero warnings, full `ctest`, selftests, `--ui-strings`, screenshots, packaged app.
