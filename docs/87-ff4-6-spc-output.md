# 87 — The FF4/FF5/FF6 SPC output drivers, the hardware-limit displays and SNES echo

**Status:** the design of record for the 2026-10-18 round. The research it stands on is already in the
tree — `docs/24` (FF4), `docs/44`/`docs/58` (FF5), `docs/49`/`docs/50`/`docs/51`/`docs/55` (FF6),
`docs/27`/`docs/31`/`docs/45`/`docs/46` (FF4 envelopes and echo), `docs/32` (modulators), and
`docs/77-driver-effect-matrix.md` — **the cross-driver chart** the user named as the reason these writers
should now be possible. The plugin contract is `docs/83`/`docs/84`; the previous output round is
`docs/85`/`docs/86`.

> **Update (2026-11-14).** §2's "the model is still the FF7-shaped `Sequence`" records the
> 2026-10-18 architecture. The canonical model is now the neutral hub (docs/158, docs/189) and the
> FF7-shaped sequence is its AKAO-PSX projection; the export rule, the hardware-limit displays and
> the echo laws below are unchanged.

The user's request, verbatim (2026-10-18):

> we need to do output drivers for FF4, 5 and 6 … We have a definitive documentation and chart that
> explains how each driver works, we should now be able to output edited / new SPC files with these
> drivers. … enable FF4 5 and 6 as output drivers, when SPCs are exported when those drivers are used,
> they follow the unedited driver. … FF4 will be the most challenging because there are missing features
> from later drivers such as legato as far as I'm aware, slurs are not supported, ADSR is limited to
> release only and GAIN is used for the others, so we will have to convert ADSR settings to GAIN … so our
> sequencer/converters will have to bake things in. … how do you bring a song that's 24 hardware channels
> down to 8? and 512kb to 64kb … our sequencer should still allow these channels to be used. HOWEVER, we
> should tint the VU meters at the top, and the ARAM meter past hardware limitations. … the channel numbers
> from 9 to 24 should be red … the ARAM values will change to a maximum of 64K … 499K / 64K (780%) would
> have the 499K and the 780% be red. anywhere between 60 to 64K would be yellow. … All UI elements that
> mention "Reverb" should turn into "Echo" (with jp locale). We will have to start supporting SNES echo too
> in place of reverb. If we use open sources, we need to also credit in our "about" documentation. … If a
> song exports that is within memory limits, it should still work, but open a modal that warns that it
> cannot export more than 8 channels and it should only take the first 8 tracks. There can be an option
> that asks the user if they want to consolidate the tracks as best it can.

**CORRECTION, 2026-10-19 — the blanket word change in item 4 was wrong, and §4.1 records the fix.** The user
clarified the next day: *"When the sequencer is in PSX mode, the effect name is 'Reverb'. When the sequencer
is in SNES mode, the effect name is 'Echo'."* This round had renamed every "Reverb" to "Echo" in both
locales, which made every PlayStation song name an effect the PS1 SPU does not have. The name is now a
property of the RUNNING driver's hardware family, not of the model. The rest of this document stands.

---

## 1. The one rule: follow the user's unedited driver

An exported `.spc` is **the user's own snapshot with the song's bytes replaced**. It is never a
driver-plus-song bundle this project writes from scratch, and the app never ships, embeds or
redistributes a game's driver.

The mechanism is the same one `docs/83` §6 established for FF8/FF9, restated for the SNES family:

| | FF8/FF9 (existing) | FF4/FF5/FF6 (this round) |
|---|---|---|
| Caller supplies | the user's PSF/psflib driver base | the user's `.spc` snapshot of the same game |
| The writer emits | the song's data blocks | the song's ARAM bytes + the pointers that name them |
| The driver comes from | the user's base, untouched | the user's base, byte for byte |
| Container written | PSF (`_lib`) / self-contained | a `.spc` snapshot: the 0x10180-byte header+ARAM+DSP container (real dumps carry an ID666/xid6 trailer beyond it; the exporter does not invent one) |

This is why the request's phrase is "they follow the unedited driver": the edited file keeps the same PC,
the same SPC700 registers, the same driver image, the same tables, the same sample bank and directory, and
the same per-song zero page that the snapshot carried. Only the song's own region, its track pointers and
the S-DSP echo registers the song owns are rewritten.

## 2. The model is still the FF7-shaped `Sequence`

Every importer produces it and the Player plays it (`docs/83` §1). The three encoders invert the three
importers — that is what makes them reviewable against a document that already exists, and it is what the
round-trip gate measures:

| Driver | Reference | Decoder/ converter inverted | Effect map |
|---|---|---|---|
| FF4 (AKAO SNES V1) | `docs/24`, `docs/27`, `docs/31`, `docs/45` | `akao_snes_v1.cpp`, `akao_snes_v1.h` | `docs/77` §5.4 |
| FF5 (AKAO SNES V3) | `docs/44`, `docs/58`, `docs/52` | `akao_snes_v3.cpp`, `akao_snes_v3_convert.cpp` | `docs/77` §5.5 |
| FF6 (AKAO SNES V4) | `docs/49`, `docs/50`, `docs/51`, `docs/55` | `akao_snes_v4.cpp`, `akao_snes_v4_convert.cpp` | `docs/77` §5.6 |

`core/include/akseq/codec/snes/snes_spc.h` defines the container value type (`SpcSnapshot`), the export
options/result and the per-driver entry points; `snes_spc.cpp` implements the container and the dispatch;
`ff4_spc_encode.cpp`, `ff5_spc_encode.cpp` and `ff6_spc_encode.cpp` are the three drivers.

## 3. The hardware limits are DISPLAYED, never enforced (the user's rule)

Three numbers, kept apart since `config/driver.h`: the song's **track count**, the driver's **channel
count** (8 for the SNES drivers — 24 for the PlayStation ones) and the **ARAM budget** (64 KiB vs 512 KiB).
The editor still lets a song use up to 24 tracks and any amount of sample memory — "everything should
always play back" — and the surfaces say what the selected OUTPUT target can take:

* **VU strip:** when the session's output target has 8 channels, hardware channels 9–24 are tinted red
  (their numbers and their troughs), because a track using them cannot be sounded by the target.
* **ARAM pane and the Songs tab's card:** the limit is the SELECTED OUTPUT target's budget, so choosing
  FF4/FF5/FF6 shows `used / 64 KiB (percent)`. Over the limit the used figure and the percentage turn red
  (`499K / 64K (780%)` — the 499K and the 780% are red); between 60 KiB and 64 KiB both turn yellow.
* **Export modal:** a song with more than 8 tracks still exports inside the memory limits, after a modal
  warns that no more than 8 channels can be written and only the first 8 tracks are taken, and offers to
  **consolidate** the tracks as best it can first (non-overlapping parts merged; what cannot be merged is
  reported). The same modal warns when the estimated ARAM exceeds 64 KiB.

## 4. Echo: the SNES S-DSP's own effect, in place of the PS1 reverb

The user asked for the word and the effect. Both follow from the same fact: on the S-DSP, echo is a
per-voice routing mask (`EON`), a delay (`EDL`, 16 ms units), a feedback (`EFB`), an output volume
(`EVOL`) and an 8-tap FIR filter (`$0F`–`$7F`), whereas the PS1 SPU's reverb is one preset index
(`Sequence::reverbType`, docs/31). The model therefore grows a `SnesEchoState` (`akao_seq.h`), filled by
the FF4/FF5/FF6 importers from the snapshot registers they already read, and:

* the **Player** uses an S-DSP echo processor instead of the PS1 reverb when the model carries one
  (`core/src/chip/snes_echo.*`), fed by the same per-voice send bus the reverb uses — so a track's echo
  send is exactly the `EON` bit;
* the **exporters** write the state into the exported file's `$4D`/`$2C`/`$3C`/`$7D`/`$EF`/FIR/`FLG`
  registers;
* every user-visible **"Reverb"** label in both locales became **"Echo"** in this round — **that blanket
  change was corrected on 2026-10-19; see §4.1**, because the word belongs to the running hardware;
* the About screen credits the open documentation the S-DSP echo arithmetic is taken from.

### 4.1 The WORD follows the hardware — the blanket rename corrected (2026-10-19)

This round renamed **every** user-visible "Reverb" to "Echo" in both locales (keys kept, values changed).
That is wrong in a PlayStation session, and the user reported it the next day: *"When the sequencer is in
PSX mode, the effect name is 'Reverb'. When the sequencer is in SNES mode, the effect name is 'Echo'. It
renamed all our reverb name to 'echo' ugh."*

The reason is structural: the editor has ONE `EffectKind::ReverbDepth` slot because the FF7-shaped model is
its home format, but the two console families put DIFFERENT hardware objects in that slot — the PS1 SPU's
reverb network and the S-DSP's echo delay line. So the name is a property of the RUNNING driver
(`akaoVersionFamily`), never of the model:

* `effectKindName(kind, EffectNameFamily)` answers **"Reverb"** for the PlayStation family and **"Echo"** for
  the Super Famicom family; the one-argument form is the model's home format (Reverb).
* The effect rack (tabs, lane labels, page headers), the View menu's effect item, the Songs tab's effect
  card, Preferences' wet-level row, the preset dialog title and the instrument strip's REVERB/ECHO column
  all take the word from the running driver.
* The locale keys are unchanged (they are persisted identifiers, not values); the values carry `{effect}`,
  filled from the new `effect.name.psx`/`effect.name.snes` keys (plus `.upper` for the column captions).
* `--selftest-ui` compares EVERY rack tab and the View menu item against the session family's name, and runs
  in both modes: `--output-driver ff4` reports `session hardware=SNES effect name='Echo'`, the default
  reports `PSX`/`'Reverb'`.
* The About credits say "SPU **reverb** DSP … PeOPS reverb implementation" for the PS1 unit and "S-DSP
  **echo** unit" for the SNES one, which is what each of them is.

## 5. What "baked in" means for FF4 (the user's point 2) — what was built

FF4 has no ADSR command and no slur/legato command (`docs/77` §1: FF4's ADSR row is "no ADSR command — ADSR1/2
are fixed per instrument, volume comes from GAIN + the `$DC` level program"; slur is "—"). An FF7-shaped
model can carry `0xAD`–`0xB2` ADSR commands and `0xCC`/`0xCD` slur spans, so the FF4 encoder **bakes**:

* **release (`0xB2`)** → `$DD` GainRelease at the GAIN rate whose MEASURED -60 dB time in `docs/45` §2 is
  closest in ratio to the model release's measured PSX time; the test computes the same rate independently
  from the embedded table and a mutation control proves a wrong operand is rejected;
* **decay (`0xAE`/`0xB0`)** → the same measured fit plus the driver's instant-to-GAIN `$DC` program
  (`docs/45` §4.2) so the decay applies while the note is held;
* **sustain (`0xB1`)** → the inverse of the converter's own fit, only where the base cannot supply the rate;
* **attack (`0xAD`)** and intermediate sustain levels/modes are COUNTED and named per track — no silent
  drop, and no invented precision (the bake's diagnostic prints the measured table it fitted against);
* **an unedited model restores the base's own `$DD`/`$DC`/`$F3` operands at the same tick**, which is why
  its command-aligned fidelity is 95.8% (Prelude) / 85.2% (Final Battle);
* **slur/legato** cannot survive V1 (`docs/24`: "V1 has no slur or legato command"), so a slur span is
  re-articulated or carried as a tie where the span is contiguous, and the loss is named.

FF5 keeps ties as its slur mechanism (`docs/44` §4 — the index-12 held note suppresses key-off) and FF6 has
a real `$E4` slur (`docs/55`), so those two carry slur spans; each encoder's report says which classes it
converted, folded and dropped.

Two document conflicts the FF4 work measured and resolved in the code's favour, recorded so they are not
re-derived: `docs/77` §3.8's "SNES has no pan" is false for the AKAO drivers (FF4 `$F3`, FF5 `$D4`, FF6
`$C6` are all written and carried — the earlier shared `noPanLine()` helper was removed); and `docs/45` §2's
GAIN table disagrees with `docs/24` §12 at the fastest rates (the bake uses docs/45, whose measurement the
round brief named, and prints the table).

## 6. Verification — what this round measured

### 6.1 The gates

| Gate | What it asserts | Result |
|---|---|---|
| `tests/ff4_spc_export.cpp` | round trip on Prelude + Final Battle through the project's importer (track/note/span/tempo/loops/programs/echo cues identical); base driver/sample-bank/DSP/PC byte-identity; edited model; the ADSR→GAIN bake + mutation control; echo-provenance branches; 8-voice + overrun refusals; a 5-song sweep; honest fidelity numbers | **220 checks, 0 failures** |
| `tests/ff5_spc_export.cpp` | 6 real snapshots (101, 104, 107, 116, 218, 221): tracks/notes/key/tick/duration/opcode identical on re-import; tempo exact; every ARAM byte outside the song region identical; edited transpose/tempo/echo/maxTracks/cross-base; determinism; named refusals | **455 checks, 0 failures**; opt-in corpus run: **67/67 songs note-identical, 0 refused** |
| `tests/ff6_spc_export.cpp` | the ARAM snapshot reader/probe (V4 ladder + header anchors, FF5 refused); ROM-vs-snapshot model equality (998 events, 0 differences); export + exact note/tempo re-import; byte-identity of driver/zero page/sample dir/sample bank/DSP; echo trust both ways; capacity refusal + 8-channel cut | **73 checks, 0 failures**; corpus: **38 of 71 songs fit their snapshot region**, 33 refused with byte counts named |
| `tests/spc_output_driver.cpp` (integration) | all three ids through `driver::outputDriverById()->encode()` exactly as the shell calls them: registered, base required, `OutputForm::SpcSnapshot`, container size, title, base PC survives, output re-imports to the same tracks/notes | **46 checks, 0 failures** (FF4 8t/873n, FF5 8t/1600n, FF6 8t/657n) |
| Full suite | `ctest --test-dir build-lead -j 8` | **109/109 passed, 0 failed** |

### 6.2 The shipped path, measured end to end

* **FF5 song → `.spc` with no flags.** `--spc "FF5SNES/101 Ahead on our Way.spc" --export-psf <out>.spc`:
  exit 0, **65,920-byte** file, report `driver=ff5 form=spc`, `events: converted=1346 dropped=2`, base
  "the loaded snapshot (66,156 bytes)". Re-opening the exported file gives **8 tracks / 1,600 notes**, the
  same counts as the source (the per-note equality is the FF5 gate's assertion, not inferred from totals).
* **A 13-track FF7 song → the FF5 writer with `--driver-base`.** Exit 0, 65,920-byte file, report
  "8 track(s), 238 note(s)", **"5 track(s) dropped: the SNES S-DSP has eight voices and this song has
  more"** plus 12 events dropped by named class — the user's "only take the first 8 tracks", with the loss
  counted rather than silent. A cross-system diagnostic names that the snapshot's sample slots may not
  match another bank's instruments.
* **An explicit base is honoured**: `--spc <FF5 song> --output-driver ff4 --driver-base "FF4SNES/01 The
  Prelude.spc"` reaches the FF4 writer (the pre-encoder refusal was replaced by the real message chain).

### 6.3 The UI, looked at

`docs/images/ff5-target-hardware-limits.png` — an FF7 song with the FF5 target: `ARAM SNES/SFC 487K / 64K
(761%)` with the used figure and percentage red and the limit normal, and VU strips 9–24 red while 1–8
stay grey. `docs/images/snes-export-limit-modal.png` — the warning modal: "Cannot export this song as it is", the
8-channel/16-track sentence, the over-budget 487K/64K sentence, and the default-off consolidate option.
`scratch/shots/ui-limits-*.png` (ui-limits workstream) add the real `.spc` load path, the Songs-tab card and the
yellow near-limit state. The Echo rename is looked at in `docs/images/echo-preset-en.png` / `echo-preset-ja.png`
("Echo preset" / "エコー プリセット").

### 6.4 Honest limits

1. **Structural validity and re-importability only — no emulator playback was launched** (AGENTS.md §7: a
   SmartScreen prompt needs a human). The claim is that the exported file is a valid snapshot of the same
   driver whose song re-imports exactly; whether an emulator resumes it identically is not claimed.
2. **The base must be the user's own snapshot of the same game**, and `wantsDriverBase()` enforces it. The
   `.spc` open route exists for FF5 only; FF4 and FF6 snapshots are still refused by the Open card (FF4 by
   name, to avoid decoding without a song table; FF6 because there is no snapshot import path). An FF4/FF6
   song opened from its ROM therefore needs its own `.spc` chosen in the export dialog (`--driver-base`
   headlessly). Enabling FF4/FF6 `.spc` import is the obvious next reachability step and is not done here.
3. **Raw byte fidelity is low and reported, not gated.** The encoders reconstruct from the converted model,
   so prologue/ordering differ (FF5: e.g. 1,714 of 1,746 bytes differ; FF4 command-aligned 95.8%/85.2%,
   positional 4.7%/5.8%). What is asserted is exact note/tempo re-import and byte-identity of every region
   the writer must not touch.
4. **FF6 corpus fit is 38 of 71** (songs with an `ff6-*.spc` fixture); 33 refuse with the byte counts named,
   30 of them because the importer unrolls counted loops into bodies that are not replay-safe (slur/legato
   state, `$F5` breaks, differing passes). Nothing is silently truncated; a refusal names bytes.
5. **FF5 loops are re-compressed** (the importer's unrolling is inverted) where the repeated passes are byte-
   equal; a loop whose boundary crosses an FF7 slur span is left linear and said so.
6. **The SNES echo trust rule**: a model whose `SnesEchoState.source` is a SNAPSHOT capture is written into
   the exported DSP block; a model whose state is corpus defaults (the FF4/FF6 ROM paths and FF5's shipped
   converter) makes the writer KEEP the base snapshot's whole DSP block and say why — a default EFB/FIR
   never overwrites the user's measured echo. The FIR is the weakest parameter on non-snapshot paths.
7. **The exported file is the 0x10180-byte container**; a base file's extended ID666 (xid6) trailer is not
   carried.
8. **Program space**: the converters keep the game's own program numbers when no mapping was applied; a
   model imported through the mapping modal carries FF7 numbers and the shell passes the inverse map via
   `OutputRequest::programMap`. A cross-system export (FF7 song → FF5 writer) has no such map and warns.
9. **Echo FIR order**: `SnesEchoState::fir[0]` is register `$0F` (`docs/31` §2 prints "coeff 7..0"); the
   shared reader fills it in register order and the tests pin it.

### 6.5 The packaged binary

`tools/package_dist.ps1 -BuildDir build-ui` rebuilt, re-ran the bar against the archive contents and
packaged **`dist/8Cetra-1b6414e-win64.zip`** (SHA-256
`90C1C0124E0E113AA9706F52091961880BCEA51B6FA467B2488B40CDA74079E1`); the package built when this round
first landed was `dist/8Cetra-4904c9b-win64.zip` (SHA-256
`A4196CD3404DAB5D392A1AB02BAF0A026CB6C6623EDD93CF8EF943F714C19903`). On the second packaging the user's
own `build-ui\ui\akseq-qt.exe` was running, so its link was held (LNK1104, correctly not "fixed" by killing
it); the package was taken from the **`build-lead`** tree instead — the script rebuilds that tree from the
current sources, fingerprints them before and after, refuses a tree whose Qt kit differs, and records the
provenance sidecar, so the artifact is verified rather than copied.

The **shipped** `dist/8Cetra/8Cetra.exe` was then driven directly, not the build tree:

* `--spc "FF5SNES/101 Ahead on our Way.spc" --export-psf <out>.spc` → exit 0, a **65,920-byte** file,
  report `driver=ff5 form=spc` / "8 track(s), 1600 note(s), built on the 66,156-byte unedited snapshot
  (driver and samples kept)".
* `--selftest-songlist-preview` → exit 0; FF4/FF5/FF6 each report
  `snesEcho[present,enabled,steps=63999,audible≈58–61k] … PASS: the SNES preview plays the song's S-DSP
  echo` (§7.2's fix), and FF7/FF8/FF9 report `snesEcho[absent] psxReverb[enabled,songOn=1]`.
* `--rom FF4… --snes-song 1 --report` → `snes-mapping: skipped: FF4 -> FF4 needs no translation (PASS)`
  (§7.1's fix); `--rom FF6… --selftest-snes-modal` → `mapping latch check: PASS`.
* The packager's own bar: `--locale en|ja --ui-strings` 65 of 65 both, `--selftest-ui` PASS.

Earlier in the same round, `build-ui` itself (the binary the development tree runs) measured: full ctest
**110/110 passed, 0 failed**, **zero warnings**, `tools/selftests_all.ps1` **10 run, 0 failed, 0 skipped**;
the corrections in §7 were re-verified on `build-lead` with the same counts before packaging.

## 7. Corrections after the user's review (2026-10-18, same day)

### 7.1 A same-system import must not open the mapping modal — FF4/FF5/FF6 included

The user, after the round: *"why is the map modal popping up when an input and output driver match? it
doesn't do that for FF7, it shouldn't do that for FF4/5/6/8/9."*

**FF8/FF9 already did this** (`docs/86` §3.0's translation controller: `sourceMatchesTarget` ⇒ skip; measured
in this build: `mapping modal: skipped: FF8 -> FF8 needs no translation (PASS)` and the same for FF9). The
SNES modal is a DIFFERENT dialog and asked unconditionally; it now takes the same decision through ONE
predicate, `MainWindow::snesImportNeedsInstrumentMapping(source)`, which asks the registry's own rule
(`outputTargetForLoadedSong(source) != source`). All three import paths use it, and when it is skipped the
import keeps the song's own program numbers AND its own bank — that IS "no translation", and it is what makes
the exported `.spc` address the right sample slots.

Measured headlessly (`--report` prints the decision; `--selftest-snes-modal` asserts it):

| Input | Target | Decision | Where |
|---|---|---|---|
| FF5 `.spc` | ff5 (own writer) | `spc-mapping: skipped: FF5 -> FF5 needs no translation (PASS)` | `--spc FF5SNES/101… --report` |
| FF4 ROM | ff4 | `snes-mapping: skipped: FF4 -> FF4 needs no translation (PASS)` | `--rom FF4… --snes-song 1 --report` |
| FF6 ROM | ff6 | `snes-mapping: skipped: FF6 -> FF6 needs no translation (PASS)` | `--rom FF6… --snes-song 0 --report` |
| FF4 ROM, forced `--output-driver ff7` | ff7 | `shown: cross-system translation to ff7 needs instrument mapping` | same, plus the flag |
| FF8 PSF / FF9 PSF | ff8/ff9 | `skipped: FF8/FF9 -> … needs no translation (PASS)` | `--selftest-ui` |

`--selftest-snes-modal` was rewritten to the new rule and passes on both the FF4 and FF6 ROMs: **same-system
imports asked 0 times, forced cross-system imports asked exactly once per import, with an empty mapping at
each ask** (`mapping latch check: same-system asks per import: 0 0; cross-system asks per import: 1 1; … PASS`).

### 7.2 The FF5 preview sandbox's echo was wired but silent

The user: *"the preview sandbox for the song info is not playing the echo."* The Song List's preview branches
are Players the shell builds, so a check now prints BOTH the audio peak and the Player's own effect account
(`Player::effectsDebugSummary`): is an S-DSP echo present/enabled, and did it ever produce a NON-ZERO wet
sample (`SnesEcho::audibleSteps`)? Measured before the fix:

```
songlist preview ff4: peak=19355 effects snesEcho[present,enabled,steps=63999,audible=61403,volume=70] PASS
songlist preview ff5: peak= 5581 effects snesEcho[present,enabled,steps=63999,audible=0,volume=50]  FAIL
songlist preview ff6: peak= 5534 effects snesEcho[present,enabled,steps=63999,audible=61330,volume=50] PASS
```

**Cause, measured:** the FF5 ROM import synthesises its snapshot with `buildFf5SpcFromRom`, which wrote
EDL/EVOL/EON/EFB but left the eight **FIR registers zeroed** — and an all-zero FIR multiplies the echo buffer
by zero, so the unit ran for every step and returned silence. The fix writes the identity FIR
(`7F 00 …`, the set docs/44 §5.2.1 selects in 56 of 56 songs; the same fallback the converted path already
carries). After it: `ff5 … audible=58005 … PASS: the SNES preview plays the song's S-DSP echo`, and all four
preview branches pass (`--selftest-songlist-preview`). FF7/FF8/FF9 previews report
`snesEcho[absent] psxReverb[enabled,songOn=1]` — their effect is the PS1 reverb, which is what the rename
calls Echo.

The same change retags the FF5 ROM route's `SnesEchoState.source` (it was borrowing the *"FF5 snapshot DSP
registers"* provenance of a real `.spc`): the output encoder's echo-trust rule would otherwise have written a
synthesised identity FIR over the user's own snapshot's measured filter during an export. A ROM import now
keeps the base snapshot's DSP block on export, as §6.4 (6) requires.

**Verification after both corrections:** full ctest still **110/110 passed**, `tools/selftests_all.ps1`
**10 run, 0 failed, 0 skipped** (the extended preview check included), and the two headless report lines above.
