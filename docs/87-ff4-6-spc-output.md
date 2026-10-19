# 87 — The FF4/FF5/FF6 SPC output drivers, the hardware-limit displays and SNES echo

**Status:** the design of record for the 2026-10-18 round. The research it stands on is already in the
tree — `docs/24` (FF4), `docs/44`/`docs/58` (FF5), `docs/49`/`docs/50`/`docs/51`/`docs/55` (FF6),
`docs/27`/`docs/31`/`docs/45`/`docs/46` (FF4 envelopes and echo), `docs/32` (modulators), and
`docs/77-driver-effect-matrix.md` — **the cross-driver chart** the user named as the reason these writers
should now be possible. The plugin contract is `docs/83`/`docs/84`; the previous output round is
`docs/85`/`docs/86`.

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
| Container written | PSF (`_lib`) / self-contained | a `.spc` snapshot (`0x10200` bytes) |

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
* every user-visible **"Reverb"** label in both locales becomes **"Echo"** (the key names stay; the
  Japanese catalogue says エコー, not リバーブ), and the About screen credits the open documentation the
  S-DSP echo arithmetic is taken from.

## 5. What "baked in" means for FF4 (the user's point 2)

FF4 has no ADSR command and no slur/legato command (`docs/77` §1: FF4's ADSR row is "no ADSR command — ADSR1/2
are fixed per instrument, volume comes from GAIN + the `$DC` level program"; slur is "—"). An FF7-shaped
model can carry `0xAD`–`0xB2` ADSR commands and `0xCC`/`0xCD` slur spans, so the FF4 encoder must **bake**:

* **release** → `$DD` GainRelease (the one ADSR field FF4 exposes per note);
* **attack/decay/sustain** → the target instrument's own ADSR1/2 plus its GAIN byte; where the model's
  envelope differs from the base instrument's, the encoder clones/fits the instrument table entry the
  sequence selects (`$DB` program change) and records what could not be represented;
* **slur/legato** → V1 cannot hold a voice across a note boundary (`docs/24`: "V1 has no slur or legato
  command"), so a slur span becomes re-articulation (or a tie where the span is exactly contiguous) and the
  loss is counted in the report.

FF5 keeps ties as its slur mechanism (`docs/44` §4 — the index-12 held note suppresses key-off) and FF6 has
a real `$E4` slur (`docs/55`), so those two carry slur spans losslessly; the encoder's report says which.

## 6. Verification

The bar is AGENTS.md §7, plus this round's own gates:

1. **Round trip through the project's own importer.** Import a real fixture → edit/encode → export → read
   the exported `.spc` back with the same driver's importer and compare tracks, notes (key/tick/duration),
   tempo and note count. Fixtures absent → the test exits 3 (CTest SKIP_RETURN_CODE), as every
   fixture-backed test here does.
2. **The exported file is still the same driver.** The base's probe (`probeFf5Spc().isFf5`, FF4's
   `$2000` header shape, FF6's V4 ladder) must still hold on the exported bytes; PC, register block,
   driver image and sample area must be byte-identical to the base.
3. **What the user looks at.** `--screenshot` captures with `--exit-after` of the red channel strip, the
   red/yellow ARAM readout and the export modal, looked at — not inferred from a passing test.
4. **Honest limits.** Emulator playback is not launched from this round (AGENTS.md §7: a SmartScreen
   prompt needs a human); the file's *structural* validity and re-importability are what is claimed.
