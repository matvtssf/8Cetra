# 90 — The Convert path: FF7's samples through the FF4/FF5/FF6 drivers, and the SPC sample manifest

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status: implemented and verified (2026-10-19).** The user's scenario 1 is fixed end to end: opening an
FF7 song under the FF4, FF5 or FF6 output driver and answering the mapping modal's **Convert Original**
now plays the FF7 sample library (converted to BRR) through the target driver, and the exported `.spc`
carries a fresh sample manifest holding **only the samples the song uses**, with a sequence stream that
re-decodes to exactly the notes the sequencer plays.

The design of record for the preceding driver work is `docs/87` / `docs/88`; the plugin contract is
`docs/83` / `docs/84`; the GAIN and ADSR tables are `docs/45` and `docs/46`.

---

## 1. What the user reported (2026-10-19)

> "When opening an FF7 song in FF4's driver (ie: FF7 999 Unused.psf) and clicking 'Convert'. Symptom: The
> song opens up in the sequencer, notation looks alright. But when playing, all I can hear are FF4 samples.
> If I export to SPC, the export song window shows Music system as 'FF7' (it's not FF7, we're in FF4 mode)
> .. Output driver is set to Final Fantasy IV.. when I click OK and play the SPC file it is playing with FF4
> samples, with a jumble incorrect sequence stream."
>
> "Expectation: The song should open up in the sequencer, and replace the entire FF4 sample library with the
> FF7 sample library converted to BRR. The music should be playing in FF4 driver mode meaning all sounds
> should have ADPCM converted to GAIN using our table as a reference (in fact all drivers should be using the
> conversion table matrix instead of hardcoding any values because we might be adjusting the table in the
> future and don't want to have to keep updating the hardcode). When exported to SPC, FF4's driver / music
> system should be used with the new sample manifest, the only samples exported to SPC should be the ones
> used in the song and ONLY them. The sequence should play back correctly exactly the way it does in the
> sequencer."
>
> "clicking 'Conversion' actually acts like 'Apply' so conversion is the issue here" … "conversion to FF5
> and FF6 have the exact same problem".

---

## 2. The six defects that produced those symptoms

Each was measured on the shipped path (`build-ui\ui\akseq-qt.exe`, FF7 `999 Unused` as the fixture) before
being fixed; the commands are in §5.

1. **"Convert Original" was ignored on a PS1 → SNES conversion.** The mapping modal's
   `replaceSoundbank` answer was read in `mapLoadedSongIntoOutputTarget` and then only used to choose a
   bank — the function always applied the *target-bank mapping*. So Convert Original did exactly what
   Arrange to Driver did: the playback bank became the target game's library and the mapping table's
   articulations. That is the user's "Conversion acts like Apply" and the "all I can hear are FF4
   samples" half of the report.
2. **There was no PS1 → BRR path at all.** The only sample-into-snapshot code was
   `play::transplantSnesSamples`, which copies a SNES source's ORIGINAL BRR bytes verbatim. A PlayStation
   source has no BRR to copy (PSX ADPCM at 44.1 kHz vs the S-DSP's BRR at 32 kHz), and the export path's
   comment said so: "the sample bank and its directory are the base's, untouched". So the exported file
   always carried the target game's library.
3. **The export's program operands were not the converted manifest's.** With no transcode there was no
   program map for a fresh bank, so the FF4 writer emitted the model's own operands (128 of them below
   `0x40` in the measured run), and the driver selected resident boot samples — the user's "jumble
   incorrect sequence stream".
4. **The Export modal's Music system row named the source document, not the writer.**
   `onExportDialog` passed `driverId_` (ff7) into `ExportDialog`'s `system_` label while the dialog was
   seeded with the session target (ff4). The row is now derived from the SAME combo the export dispatches
   on, and retitles when the writer changes.
5. **The FF6 writer emitted cross-track `$F6` loop destinations (pre-existing, found by this round's
   round-trip check).** The FF7-shaped model's loop is an `0xEE Jump` whose `target` is an absolute offset
   in the SOURCE sequence image. For 999 Unused all eight tracks jump to the song-start region (targets
   11..44 while the eight track starts are 40, 201, 344, …), so the writer's global label table resolved
   the target to an event in TRACK 0 and every written `$F6` pointed into another track's bytes. The V4
   driver then read the neighbour's stream until it re-reached a visited address: measured **633 re-decoded
   notes against the 551 the sequencer plays**, with per-track counts wrong on tracks 5-8 (track 7: 1
   played, 69 re-decoded). FF6 can only express an in-track back-edge, so such a jump is now written as
   the track's own loop point and the redirection is counted in the export report.
6. **The GAIN/ADSR conversion tables were duplicated.** The same 32-entry fit lived in
   `akao_snes_v1.cpp`, `ff4_spc_encode.cpp` and `target_bake_ff4.cpp`. They are now ONE header
   (`core/include/akseq/codec/snes/snes_conversion_table.h`) consumed by all three drivers and by the
   bake; the user's reason was explicit ("we might be adjusting the table in the future and don't want to
   have to keep updating the hardcode"). The refactor itself caught a real transcription bug — 14 of 32
   decay-field entries had been shifted when the table was first copied; the existing
   `akao_bank_collections` argmin pin caught it, the shipped values were restored, and full-table pins now
   guard both fits.

---

## 3. What happens now, in the order it happens

**Playback (the sequencer).** Convert Original keeps the SOURCE bank. `play::buildSongDrumBank` copies it
and appends the song's twelve `0xEC` kit records as named percussion articulations (the shared drum bake
addresses kit records positionally, and the FF7 bank has no percussion rows — without this, 999's 161 drum
hits would be counted unmapped). The Player is then reloaded with that bank for the target driver, which
runs the same `bakeForTargetDriver` playback always runs: for FF4 the per-instrument GAIN envelopes are
derived from the PlayStation ADSR fields through the conversion matrix (`gainRateForPsxAdsr`), releases
stay `$DD`, the drum hits become program+note pairs on the appended rows, and the S-DSP echo is the target
driver's. Measured for 999 Unused: **111 articulations in use (99 source + 12 drum rows), bake
`drums=161 drumUnmapped=0`, 23 events dropped (NextNoteLength/time-signature/measure, all named)**.

**Export (the `.spc`).** `OutputRequest::transcodeSourceSamples` takes the BAKED model and
`play::transcodePs1SamplesToBrr`:

1. collects the distinct `0xA1` programs of the first eight written tracks;
2. resolves each through the bank's `programMap`/`articulationForProgram` to a source articulation;
3. reads that articulation's PSX ADPCM bytes from its owning collection, decodes them
   (`decodeSpuAdpcm`), resamples 44.1 kHz → 32 kHz loop-aware (`resamplePcm`), and encodes BRR with the one
   encoder `play::encodeBrr` (9-byte S-DSP blocks; measured sine SNR 55.7 dB, real PSX-pipeline SNR
   55.45 dB);
4. places the payloads in the target snapshot's free ARAM (the base's dead song bank; resident samples,
   the driver image, its tables, the song region and the echo ring are never written);
5. writes the target's S-DSP directory entries at the driver's own addressable slot window and **zeroes
   every other slot in that window**, so no program the song does not name can reach the target game's
   samples;
6. returns the model-program → operand map the writer must emit. The operand convention was resolved from
   the writers: for FF4 the written operand IS the directory slot (`0x40..0x4F`); for FF5/FF6 it is the
   S-DSP sample slot (`8..41` / `8..47`). The DIR entry itself is the hardware's two-word `(start, loop)`
   record — there is no pitch/flags word to write.

The FF4/FF5/FF6 writers then bake the model for the target (drums/slur/legato/GAIN as their rules say) and
write the sequence with the transcode's program map, so the file's operands address the payloads just
written. Measured on 999 Unused:

| target | used samples → BRR | slots written (window) | unused window slots zeroed | re-decode vs sequencer |
|---|---|---|---|---|
| ff4 | 9 (42,528 PSX bytes → 30,465 BRR) | 64..72 (64..79) | 7 | **551 → 551 notes**, exact |
| ff5 | 9 | 8..16 (8..41) | 25 | **551 → 551 notes**, exact |
| ff6 | 9 | 8..16 (8..47) | 26 | **551 → 551 notes**, exact (after fix #5) |

Every output is a 65,920-byte `.spc`; every byte outside the payload ranges and the directory window is
byte-identical to the supplied base (driver image, tables, song region, DSP registers, PC, echo included).
Bake and encode diagnostics are printed in the export report (`--export-psf`/`--report`).

**The Export modal** names the writer's system ("Final Fantasy IV") in the Music system row, retitles the
format tab SPC, and — above all — states the same output driver the transcode writes for.

---

## 4. Verification

All commands are PowerShell, from the repository root; the binary is `build-ui\ui\akseq-qt.exe`.

### 4.1 The scenario, driven through the shipped paths

```
build-ui\ui\akseq-qt.exe "FF7PSF\FF7 999 Unused.psf" --selftest-convert --exit-after 120000
```

The check puts each SNES writer in force the way the Song Info dialog does, answers Convert Original
through the SAME `mapLoadedSongIntoOutputTarget` the modal's accept button calls (the check flag stands in
for the click a script cannot make), exports through the SAME `exportPsfWithOutputDriver` the Export menu
calls, and asserts from the FILE: the bank in use is the source library, the bake ran, the directory
carries exactly the used samples, and the file's own decoder re-reads the notes the sequencer plays. The
last measured run ends `convert self-test: PASS` with three PASS lines (one per writer), on this fixture
and on `101 The Prelude` (the `selftests_all` fixture).

One exemption, because the target drivers genuinely differ from the single-pass model: a model track with
a **counted loop** (`0xC8..0xC9`) is exempt from exact note equality and the reason is printed per track.
FF4/FF5 cannot carry the model's pass count ("FF4 loops a track for ever, so the count is not written",
the writer's own sentence), so their re-decode has FEWER notes on exactly those tracks; FF6 writes
`$E2`/`$E3` and its decoder expands every pass, so it has MORE. A cross-track destination (the defect
`ff6_spc_export` gates and this check exists for) would appear as more notes on a non-loop track, which is
still a failure. Tracks without a counted loop must match exactly on every target.

### 4.2 The suite

```
. .\tools\devshell.ps1
cmake --build build-ui --parallel
ctest --test-dir build-ui --output-on-failure -j 4
```

**127/127 tests passed, 0 failed** (2026-10-19, `scratch/ctest-full2.log`). New/strengthened gates:

* `brr_encode` — 4,085 checks: 9-byte block layout, closed-loop predictor search, loop flags/snapping,
  determinism, measured SNR floors (440 Hz sine 55.71 dB, full-scale 60.69 dB, noise 23.36 dB, the real
  PSX pipeline 55.45 dB) and a mutation control proving the search is load-bearing (filters off −31.2 dB,
  range search off −55.6 dB).
* `conversion_table` — 615 checks: the measured GAIN↔PSX fits, documented anchors, inverse round trips,
  full-table pins (the bug in defect 6), docs/46 tables re-exported as the same objects, and a drift
  catcher against `ff4InstrumentAdsrFields`.
* `ps1_sample_transcode` — 167 checks: only-used sample set, DIR/payload round trip, other slots zeroed,
  program map covers every used program, base bytes outside the writes identical, echo untouched,
  determinism, the driver-registry path with the flag, and named refusals (a set larger than the target's
  window is refused with both counts named, never truncated).
* `ff6_spc_export` gained the per-track re-decode check that gates fix #5: a written track whose model
  has no counted loop must re-decode with its own note count (counted loops are exempt because the V4
  decoder expands their passes by design; the comment on the check says why).

### 4.3 The 8Cetra MCP, on the live converted session

```
build-ui\ui\akseq-qt.exe "FF7PSF\FF7 999 Unused.psf" --output-driver ff4 --convert-original --mcp-port 8791
python tools\akseq_mcp_client.py --port 8791 --status
```

measured `"bank": "converted ff7 sample bank (ff4 driver)"`, format `VERSION_1_0`, 10 tracks, loop
770..5760, and the console's convert report lines (111 articulations, 12 drum rows, drums=161/0 unmapped)
while the app stayed alive to be queried. The seam itself is unchanged; `--convert-original` is the
headless/mcp way to apply the modal's Convert Original after the song and target are in place.

### 4.4 The Mesen 2 MCP, on the exported `.spc`

```
pwsh -File tools\mesen_launch.ps1 -Rom "<exported.spc>" -TimeoutSeconds 50 -NoAudio
python tools\spc_playback_probe.py --spc "<exported.spc>" --slots <window> --seconds 6
```

The trusted headless build lives at `F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe`
(docs/47 §0.1.1; the user's 2026-10-19 relocation). `tools/spc_playback_probe.py` is the new probe:
it reads the S-DSP directory and the written samples' payload starts IMMEDIATELY at connect (before the
still-running SNES CPU can replace the song — docs/48 §2b), then watches `ENVX`/`SRCN` after the load
transient.

| file | directory at load | written sample starts | voices sounding | SRCN seen |
|---|---|---|---|---|
| `FF7 999 Unused_ff4.spc` | **matches** (0 bytes differ) | — | peak 5 | **[64,65,66] — the exported slots** |
| `FF7 999 Unused_ff5.spc` | **matches** (0 bytes differ) | — | peak 1 | **[11] — an exported slot (8..16)** |
| `FF7 999 Unused_ff6.spc` | matches (4 bytes differ, the driver's own init writes) | **9 of 9 match** | peak 6-7 | resumes the base snapshot's mid-song state (see limits) |

So the FF4 and FF5 files were not merely valid: a real S-DSP loaded their directory and sounded voices
on the exact slots the transcode wrote. The FF6 file loads with its directory and all nine payload starts
intact; its voice watch is dominated by the base snapshot's frozen mid-song state because a `.spc` restores
the APU while the SNES CPU keeps running and the FF6 supplied base was captured mid-song (docs/48 §2b) —
the file's own sequence equality is proven by its decoder (§4.1), not by that watch.

---

## 5. Reproducing the individual measurements

```
# the end-to-end check (all three writers, files under scratch/selftest-convert)
build-ui\ui\akseq-qt.exe "FF7PSF\FF7 999 Unused.psf" --selftest-convert --exit-after 120000

# the same export through the CLI for one writer
build-ui\ui\akseq-qt.exe "FF7PSF\FF7 999 Unused.psf" --output-driver ff6 --convert-original ^
    --export-psf scratch\999_ff6.spc --exit-after 90000

# the conversion-table gate (the table itself)
ctest --test-dir build-ui -R 'brr_encode|conversion_table|ps1_sample_transcode|ff6_spc_export' --output-on-failure
```

---

## 6. Named limits and open items (not hidden)

* **FF4's 16-slot window.** The target driver addresses 16 song sample slots (`$40..$4F`); a song using
  more distinct samples is REFUSED by the transcode with both counts named ("22 distinct PS1 sample(s),
  but … 16 song sample slots"), never truncated. 999 Unused uses 9.
* **FF5's decoder reads the converted drum program one octave low.** The FF5 writer's program-change
  percussion heuristic (`60 + noteIndex`) misclassifies the baked drum rows on re-import; the FILE's
  pitch is the note key the writer wrote (the driver's own table decides), and the transcode test asserts
  every such difference is exactly one octave and names it. Fix belongs to the FF5 writer owner.
* **Sustained FF6 playback cannot be verified in the Mesen rig** for the supplied FF6 base snapshot: the
  snapshot was captured mid-song, so the restored S-DSP resumes that frozen state rather than starting the
  written song from its top. The file's directory and payload starts ARE verified in-emulator; the note
  equality is on the file's own decoder. A base captured at a song boundary would settle the rest.
* **The FF6 `$F6` redirection is a semantic choice for a sequence-global jump.** FF6 has no cross-track
  branch, so a model Jump leaving its track is written as that track's own loop and counted; the exported
  report says how many.
* **Counted loops are not note-identical on re-decode, by design of the targets.** The model's `0xC8..0xC9`
  pass count has no FF4/FF5 representation (those drivers loop a track for ever, and the writer says so),
  while FF6's `$E2`/`$E3` is expanded by the V4 decoder on re-import. The scenario check prints this per
  track and exempts exactly those tracks; every track without a counted loop must match note for note.
* **Arrange to Driver is unchanged** — it still maps onto the target game's palette. The two buttons now
  do different things, which is the report's complaint.
* **PSF output of a converted song is out of scope here**: the SPC writers write a complete `.spc`, and
  the PSF container path was not part of scenario 1.
* **The provided `--driver-base`/loaded snapshot still supplies the DRIVER**, never the samples: a
  converted export keeps that snapshot's driver image, tables and DSP echo byte for byte. (Round 2: the
  container's **SPC700 PC is now owned by the writer** — $1530 on FF4, the driver's own start-song loader,
  because a `.spc` resumes the APU at that PC; see §7. Everything else in the container header and the
  driver image is still the base's.)

---

## 7. Round 2 (same day): scenario 1 through the actual player, and the three defects the first round missed

The user's follow-up, verbatim in substance: *"still some major issues with scenario 1 … even a tiny song
doesn't work."* Their procedure was: open `FF7 999 Unused` (or `Tango of Tears`) from the folder selector →
preview → open in the FF4 driver mode → mapping modal → Convert Original → listen → export to SPC. Round 1
had made the file's bytes self-consistent but had verified them with our own decoder and a directory check;
the user was judging the file by *playing it*. Three defects were invisible to those checks, and the
mapping/export UI had two reported gaps.

### 7.1 The mapping modal now offers consolidation, and auditions the source bank

The user: *"if any song over 8 tracks is opened, it should be giving an option on the mapping modal to try
and consolidate any tracks it can to 8 tracks then truncate the rest. That option is missing."* The modal
now takes the target driver's channel budget and shows **"Consolidate tracks to 8 channels (merge parts
that never overlap; anything else is truncated)"**, checked by default, exactly when the loaded song has
more tracks than the target can sound. Both accept buttons carry the answer
(`InstrumentMappingResult::consolidateToTracks`); `MainWindow::applyTrackConsolidation` runs the same
`consolidateTracks` merge the export warning uses, on the editing model, **before** the bank is baked or the
Player reloaded, so playback and export describe one track list. On 999 Unused: 10 → 8 tracks, 599 notes
kept, and the exported `.spc` re-decodes to exactly 599; the option disappears when the song fits.

The user: *"While it DOES show the correct imported samples in the list, when you play them they are
absolutely not the FF7 samples."* The input column's audition was using `playback_.sharedBank()`, which for
a PS1→SNES session is the **target-derived** bank (the FF4 library), so the buttons played the wrong
samples. It now uses `loadedSourceBank_` — the document's own FF7 bank. The gated
`AKSEQ_MAP_PREVIEW_DEMO` run reads, for example, `row 52 #52 piano … bank=source arts=99 program=52 art=52
peak=5899` for every input row and `bank=target arts=22` for every output row; `--selftest-convert`
asserts the identity ("input audition bank is the source bank: yes (99 articulation(s), source 99)") and
the screenshot is `scratch/r2_shots/map.png`.

The user: *"the export window 'Final Fantasy IV' has a drop down. Why is Music System and Output driver
listed? that is an artifact I don't want there. The export of this song will be whatever driver is currently
loaded."* The Output-driver combo is **removed**; the dialog's writer is the session's target, the only
remaining row is Music system ("FINAL FANTASY IV"), and the headless check asserts both
(`export modal driver control: absent; writer id "ff4", expected "ff4"`;
`export modal music system: "FINAL FANTASY IV"`). Screenshot: `scratch/r2_shots/export.png`.

### 7.2 Drums: every kit row played at its sample's natural rate

The user: *"Track 5 is alternating between 'Tom high' and 'rsnare' when it should be 'ohh' and 'chh'."*
The FF7 source Player plays a kit drum at `pitchFor(relUnityKey)`, not at the articulation's own unity key
(`player.cpp:2647`); the bake emitted the articulation's unity key instead, so all twelve appended rows
sounded at their sample's natural rate — which turns a hi-hat figure into pitched tones that read as other
drums. The kit record's `relUnityKey` (0 → 60) now travels on the appended articulation
(`AkaoArticulation::drumUnityKey`) and the bake emits it; `--selftest-convert` cross-checks every baked
drum note against the kit record's key (999: p128=72, p134=71, p138=61; zero mismatches). This is a
PLAYBACK and export fix; both read the same baked sequence.

### 7.3 The exported `.spc` resumed the base snapshot's mid-song APU state

This is the "jumbled wrong sequence" and, with the flat sample slots, most of "corrupted samples". A `.spc`
restores ARAM, the DSP registers **and the SPC700's PC/stack**; the supplied FF4 base (`01 The Prelude.spc`)
was captured mid-song, its PC is the `RTS` at the end of the driver's DSP-write routine (`$10ED`), so the
driver resumed the base song's runtime track positions — the eight words at `dp $02..$11` — while the bytes
under them had been replaced by the new song. Measured in headless Mesen on the old export: at the first
sample after connect the live pointers were `$2046 $21C0 $21FD $222F $227B $22A2 $22E3 $245E`; only 2 of 8
were inside their own track's new span, and after 2.5 s two tracks had ended (`dp = 0000`). That is what a
listener hears as a jumble.

The driver's own start-song loader lives in the snapshot at ARAM `$1530` (the 16-byte block
`8D 01 CB 8D CD 00 F5 00 20 D4 02 F5 01 20 D4 03`, present in 69/69 FF4 fixtures; its tail CALLs
`$1012/$0F5B/$103F` and RETs): it reads the eight pointers at `$2000` into `dp $02..$11`, sets the track
flags, clears the per-track modulator/GAIN blocks, resets the tempo counters and keys every voice off. The
writer now sets the container's SPC700 PC (SPC header bytes 0x25/0x26) to `$1530`, leaving SP/A/X/Y/P and
the stack untouched so the loader's RET returns through the base's own captured continuation. It REFUSES,
with the reason named, if the loader block is absent, `SP > $EF`, or the base's stack top is outside the
driver image `$0800..$18FF`. It is not tuned to the supplied base: the same export on `04 Theme of Love.spc`
(PC `$0C8B`, stack top `$0F13`, SP `$C7`) also starts the loader and returns through that snapshot's own
continuation.

Mesen after the fix (`scratch/exp_conv_fixed.spc`, sha256 `8C5957C5…380BE`): PC `$1530`; live `dp $02..$11`
at the first sample `$202D $20BD $216E $228C $236D $24AA $2590 $25C4`, and after an 8 s watch (4,361
emulated frames, past the 5,760-tick loop) `$2053 $20E3 $21A5 $22B4 $23AF $24DA $2598 $25CC` — **all eight
inside their own new track spans, no track ended**; all eight voices sounded and all nine converted directory
slots 64..72 were observed in SRCN; live `$2000..$20FF` stayed byte-identical to the file (the docs/48 §2b
guard). Voice 6's first sound at frame 3,655 (~tick 5,725) matches its decoded first note tick 5,664.

### 7.4 The per-slot tuning byte, and the loop the writer dropped

* **Tuning.** The FF4 ProgramChange handler (`$0F13`) is `MOV !$02C1+X,A ; MOV Y,A ; MOV A,!$FF00+Y ;
  MOV !$0300+X,A ; RET`; the byte at `$FF00+operand` is a pitch scale applied to the semitone period table
  at `$1877` (`$0A87..$0A9A`). The base's rows for slots 0x40..0x48 belonged to the BASE song's instruments
  (`02 01 E3 E3 01 E3 E3 FF FF`), so the same note came out up to ~2.2 semitones different per converted
  slot. The writer now writes the driver's unity scale `0x00` to `$FF00+operand` for every `$DB` operand it
  actually writes (when `programMap` fills the 0x40..0x4F window, i.e. the transcode or the cross-SNES
  transplant), and touches no other entry. Mesen before/after on one slot: voice 5's pitch register
  `$10DE` (4,318) with the inherited `$E3` → `$1306` (4,870) with `0x00` = +208.3 cents, matching the
  project's own `ff4Tuning` law (1200·log2(256/227) = 208.1).
* **Absolute pitch (the "samples don't sound like the source" residue).** Writing unity `0x00` everywhere is
  only right if the driver's natural-rate key equals each articulation's own unity key, and it does not.
  Measured in the emulator with two notes an octave apart (keys 60 and 72 on slots at `0x00`): live PITCH
  registers 2,435 and 4,870, ratio exactly 2.0000, which solves `R = 4096·2^((K−Kref)/12)` at
  **Kref = 69.00** (−0.1 / −0.4 cents at the two points). The nine used slots' source natural-rate keys are
  50.01, 39.21, 67.09, 74.08, 39.19, 60.00, 72.00, 72.00, 72.00, so `0x00` alone detuned them by +18.99,
  +29.79, +1.91, −5.08, +29.81, +9.00, −3.00, −3.00, −3.00 semitones. The byte's representable window is
  only −12..+7 semitones, so four of the nine cannot be fixed by tuning alone. The transcode now splits each
  slot: where `(Kref − U)` fits the byte it writes that byte and resamples nothing; where it does not, the
  byte carries what it can and the BRR is **resampled** by the remainder, with the S-DSP 16-sample
  loop-block pitch residual folded into the byte too. It writes the bytes into the edited base's own
  `$FF00+slot` table (and returns them as `Ps1TranscodeResult::slotTuning`; the writer only overrides a
  base's bytes when a caller supplies `SpcExportOptions::slotTuning`). Measured in Mesen on the fixed
  export (`scratch/exp_conv_pitch3.spc`, sha256 `E66622CC…37B2C6`): live registers match
  `4096·2^((K−69)/12)·byteScale` to **≤1.1 cents**, and the SOUNDING pitch (register × measured BRR loop
  body) matches the source within **≤4 cents on all nine slots** (0x40 +0.4, 0x41 0.0, 0x42 +1.7, 0x43 +0.8,
  0x44 −2.0, 0x45 +2.3, 0x46 +0.5, 0x47 −0.3, 0x48 −3.7); live `$FF40..$FF48` = `6A 52 52 BC 52 6A D7 D7 D7`.
  After that file: 8/8 live track pointers inside their spans, PC `$1530`, `$2000..$20FF` stable, 31/31
  ff4/ff5/ff6/ps1 tests green.
* **Loop.** VGMTrans measured the old export as ending `F1` on every track: the model's playback loop
  (999: loop start tick 770, end 5,760) was lost, "10 Jump event(s) dropped". The FF4 writer now translates
  the model's single backward `0xEE` Jump into FF4's own form — `$E0 0` immediately before the target
  event's bytes and `$F0` in place of the jump — and, when the target bake already removed the 0xEE (the
  Convert path), uses `Track::loops`/`loopPoint` (emit `$E0 0` at the loop point, `$F0` at the end, no
  `$F1`). Tracks that already carry FF4's own `0xC8/0xC9` are untouched, so the same-game round trip is
  unchanged. Report: all 8 written tracks "playback loop … $E0 0 at tick 768 … $F0 at end tick 5760";
  VGMTrans's first pass is 5,758 ticks.

### 7.5 Consolidated export: merged notes now carry their own instrument

VGMTrans on the first consolidated export: 8 tracks / 599 notes (exactly the consolidated model, pitch
multiset preserved), but the 48 notes merged from tracks 9/10 into tracks 0/1 had **no `$DB` program
change** — a PSX track keeps its instrument as a `0xA1` command on its own stream, and `consolidateTracks`
treated it as a conflicting voice parameter and dropped it, so the piano notes played with the destination's
flute/strings program. `consolidateTracks` now reads each track's program timeline and inserts a program
change before a merged note whose program differs from the voice's current one, restoring the destination's
program before its own next note; the count is reported (`programChangesInserted`) and tested in
`tests/track_consolidate.cpp [6]`. VGMTrans on the new file: track 0 states program 69 at tick 0 and 67 at
tick 4,032 (the piano slot), track 1 66 then 67; still 8 tracks / 599 notes.

### 7.6 Independent sequence verification (the user's VGMTrans check)

VGMTrans v1.3 was built from the vendored checkout (its four empty `lib/` submodules were fetched:
fmt 12.1.0, spdlog v1.15.3, zlib v1.3.1, libchdr master; the win-x64 preset's `/DNOMINMAX` is required on
MSVC). Checker: `tools/vgmtrans_check.py` (`convert`, `midi`, `compare`; stdlib only).
`vgmtrans-cli "scratch\exp_conv_fixed.spc" -o scratch\r2_vgm\fixed` writes `FF7 999 Unused.mid/.sf2/.dls`
— the song title, not the source path (the ID666 tag needed the same fix: a headless load's label is the
full path, so the exported file used to carry `C:/AI_Work/Akao_Sequencer/FF7PS`; the tag now falls back to
the song's stem). MIDI: format 1, division 48, **8 tracks / 551 notes / 1,325 events / 5,758 ticks /
117.19 BPM**, per-track note counts 68, 68, 179, 50, 92, 69, 1, 24 — identical to the sequencer's baked
model, so the exported sequence is what the sequencer plays. The `.sf2` holds 16 samples: the 7 resident
boot samples + the **9 converted samples at slots 0x40..0x48**, so the manifest/DIR half is read too. The
same-game control (ROM Prelude → FF4) decodes note-identical 1,640/1,640 to the cartridge snapshot.

### 7.7 FF5 and FF6 parity: the same start-state and loop defects, measured and fixed

The same mid-song resume applies to FF5 and FF6, and their writers were fixed in the same shape (different
driver entries, different loop bytes). Both loaders were located by their own bytes and are entered with the
same rules; both writers refuse rather than guess when the base lacks them.

* **FF5 V3** resumes at ARAM **`$0DA8`** (the start-song command body; its header-load loop is at `+$9F` =
  `$0E47`). The writer also forces the three start flags the body expects — `dp $04` bit 3 clear,
  `dp $C1` 3 → 1, `dp $EB != dp $EC` — and reports each. Loops are V3's own vocabulary: a synthetic
  `$F0 0` before the loop-point event and `$F1` at the track end (not FF4's `$E0`/`$F0`/no-`$F1`), or a live
  backward `0xEE` Jump translated the same way. **Mesen:** before, PC `$02A1` gave 0/8 voices and no KON in
  5 s; after, PC `$0DA8` kept 8/8 live `dp $0C+2t` pointers inside their own spans for frames 393–8017,
  voices peaked 4/8 (ENVX `0x6F`, KON at frame 2,935) with SRCN {10,12,13,14,15,16} on the transcode slots,
  and the pointers wrapped back to the loop point at the `$F0/$F1` pair.
* **FF6 V4** resumes at ARAM **`$0A3F`** (the song-reload half of the start routine; its sequence-init half
  is `$0AC3 = +$84`). The writer forces `dp $C4` in {`$10`,`$20`} and `dp $C6 != dp $C7` (reported), and
  leaves the stream echo routing at 0 because the loader clears the EON shadow (each track's own `$D4`
  re-establishes it; Mesen final EON = FF). FF6 already had the `$F6` Goto back-edge translation; it is
  verified here. **Mesen:** before, PC `$0291` left 1/8 pointers in span at the first sample and 0/8 after,
  silent with ARAM `$1000-$1FFF` churned by 3,748 bytes; after, PC `$0A3F` kept 8/8 in span for frames
  352–6817, voices peak 2/8 (ENVX `0x17`) with SRCN {12,14} on the transcode slots, wrapping at the `$F6`
  back-edge.
* **VGMTrans decodes both files**: FF5 export 8 tracks / **551 notes** / 117.19 BPM / 5,758 ticks; FF6 export
  8 tracks / **552 notes** (the +1 is the counted-loop-exempt track, 51 vs 50 — identical to the pre-fix
  export, so no regression) / 5,782 ticks. The same-game controls also resume correctly: FF5 snapshot→writer
  8 tracks/1,600 notes with 8/8 voices on the base library's SRCN 32–40, FF6 ROM→writer 8 tracks/520 notes
  with 8/8 voices. `tests/spc_output_driver.cpp` asserts each writer's loader address (FF4 `$1530`,
  FF5 `$0DA8`, FF6 `$0A3F`), and ff5/ff6 export tests assert the loader body in ARAM and the allowed
  zero-page start flags.

### 7.8 What round 2 does NOT claim

* **FF5/FF6 parity is landed for the `.spc` start state and the loop** (§7.7): loaders at `$0DA8`/`$0A3F`,
  V3 `$F0/$F1` and V4 `$F6` loops, Mesen pointer tables and VGMTrans counts in that section.
* **FF5's cartridge-import sample transplant still refuses in the shell path** (independent of the PC fix,
  which is verified through the snapshot→writer control): "the target base snapshot cannot take a
  transplanted bank: its sample directory names no BRR stream in the range it trusts". Named, not worked
  around.
* **The VGMTrans MIDI of a CONSOLIDATED export now measures the model exactly: 8 tracks / 593 notes**
  (was 647 before this round, then 636). Root cause, measured with an instrumented VGMTrans event trace and
  writer diagnostics: a merged source note could start at a tick that collided with the destination
  track's own tie/rest chain. The FF4 writer walks events in time order and advances its clock by each
  note/tie/rest length, so a note inside an own chain made the clock overshoot (measured closing `$F0` at
  tick 6336 instead of 5760) and VGMTrans replayed the loop tail. Three fixes landed: (a) a merged note may
  no longer start on a tick where the destination has an own note/tie/rest event - 999 drops the 6 notes
  that collided on every destination (599 -> 593, reported and re-decoded 593/593); (b) every rest in the
  merged track is clamped to the next event's tick (silence shortened, nothing audible lost), which is the
  fix that brings the clock back to 5760; (c) consolidated End ticks are clamped to a looping destination's
  own end and merged-event byte offsets are cleared so a stale offset cannot be read as the loop point.
  The earlier unreachable `$F1` after the closing `$F0` was removed too. Non-consolidated export is
  unchanged (sha256 E66622CC...37B2C6, VGMTrans 8 tracks / 551 notes). A headless seam for this path was
  added: `--consolidate-to <n>` applies the mapping modal's consolidation answer before a
  `--convert-original` and export, so the check runs without clicking.

  **Absolute per-articulation tuning is settled for FF4** (§7.4): Kref = 69, hybrid tuning-byte/resample,
  sounding error ≤4 cents per slot in Mesen. **FF5/FF6 absolute pitch is not done**: their drivers read
  their own per-slot tuning words from the snapshot and the writers do not write them, so the transcode
  leaves FF5/FF6 at the 32 kHz natural-rate behaviour and says so ("FF5/FF6 natural-rate key NOT
  established … absolute pitch unverified"). The same three steps (measure Kref, write that driver's tuning
  word per used slot, fold the loop-block residual) are the follow-up.
* **Short-loop block granularity is intrinsic**: a loop whose ideal body length is not a whole number of
  16-sample blocks gets up to ±290 cents of register/byte offset that its actual body length cancels; the
  sounding pitch is right (measured ≤4 cents) but the raw PITCH register is not the note's nominal rate.
* **Echo from the model is written into the DSP block but the running driver re-writes FLG/EVOL/EFB/EON
  every frame from its zero-page shadows** (`dp $40/$41, $79, $7E/$81, $8A`); the converted echo is
  therefore not audible as written until the writer also writes those shadows.
* **The FF4 bake still counts the 0xEE events as "dropped"** even though the writer now restores the loop
  from `Track::loops/loopPoint`, so the export report's "10 Jump event(s) dropped" line is pessimistic.
* **Loop tick 768 vs 770**: the FF4 3-tick command ladder cannot express the last 1–2 ticks; the writer
  reports the per-track silent gaps.
* **"It doesn't show preview notes on the timeline"** was not reproduced: the converted arrangement renders
  the note blocks and the piano roll in the screenshot (`scratch/r2_convert_ff4.png`). If the user still
  sees it, the exact click path/screenshot is needed.

