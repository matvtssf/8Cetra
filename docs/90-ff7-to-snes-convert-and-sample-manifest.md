# 90 — The Convert path: FF7's samples through the FF4/FF5/FF6 drivers, and the SPC sample manifest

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
  converted export keeps that snapshot's driver image, tables, PC and DSP echo byte for byte.
