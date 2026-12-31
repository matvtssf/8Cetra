# 250 — Genesis / Mega Drive, Sega CD and 32X: VGM input, FM instruments and the native renderer

Status: **ROM original-driver support and VGM import landed** (2026-12-27).  This
document records what the code does now and, separately, what is deliberately still
open.  `docs/STATE.md` and the tests are authoritative if either disagrees with this
file.

## 250.1 Sources and format facts

The local Sonic123Gen set contains:

* Sonic 1, Sonic 2 and Sonic 3 `.md` ROMs (plus VGM/VGZ captures for every tune);
* Knuckles' Chaotix `.32x` ROM and VGZ captures whose header declares YM2612, SN76489
  and the 32X PWM chip;
* the Sonic CD `.iso` plus VGZ captures whose header declares RF5C164 only;
* one metadata `.txt` per VGM package and `.m3u` playlists.

The captures are VGM 1.51/1.71 files: the header clocks are the identification, not the
filename.  VGZ is an ordinary gzip stream around that file.  VGM data-block `0x67` is
compressed when its type is in `0x40..0x7E`; the Chaotix PWM bank is type `0x43`
(base type 3, PWM data) with n-bit compression.  Its ten-byte compression header has
`bd=12`, `bc=10`, subtype 0, unpacked size `0x64a488` in "Door Into Summer"; the
decompressor reads bits MSB-first and rebuilds 16-bit little-endian values.  It is not a
raw byte bank.

For a game ROM or ISO, the game's own sequence bytes, sample banks, rate/setup tables and
original driver are the source of playback.  VGM/VGZ captures are an oracle for checking
those imports, not playback state: only an explicit VGM/VGZ file open is imported as VGM.

VGM register facts used by the importer:

* YM2612 port 0 carries channels 1–3 and port 1 channels 4–6.  Operator register slots
  are `S1,S3,S2,S4`; the stored `FmOperator` array is logical `S1,S2,S3,S4`.
* `0x28` is key on/off (`bits 4..7` operators, `bit 2` selects channels 4–6, bits 0..1
  the channel); `0x22` is LFO enable/rate; `0xB0..B2` feedback/algorithm and
  `0xB4..B6` stereo/AMS/PMS on each port; `0x30..0x9F` are the per-operator fields.
* SN76489 bytes use the latch bit 7, channel bits 6..5, type bit 4 and data nibble.
  Sonic 1/2/3 VGMs also stream percussion through the YM2612 channel-6 8-bit DAC using
  `0x8n` commands; DAC seeks (`0xE0`) and `0x2A` data writes are kept, then grouped into
  one-shot PCM clips.
* RF5C164 (Sega CD) has 8 PCM channels, 64 KiB of RAM in 4 KiB banks, and registers
  `0x00` envelope, `0x01` L/R pan (high/low nibble), `0x02/03` address increment,
  `0x04/05` loop address, `0x06` start address high byte, `0x07` control
  (`bit 7` master enable, `bit 6` channel select, low nibble bank), and `0x08` active
  low channel enable.  `0x68` copies a data-block range into RAM; the destination is
  ORed with the current 4 KiB bank.  Samples are sign-magnitude bytes and `0xFF` is the
  end-of-sample loop marker.  The chip's native clock is clock/384, 32552 Hz at 12.5 MHz.
* 32X PWM: the VGM captures use stream control (`0x90..0x95`) to write the mixed stereo
  stream produced by the game's four software PWM voices at 22,020 Hz in Chaotix.  The
  data block stores pairs of 2-byte DAC-stream commands, each carrying a 12-bit unsigned
  PWM duty value (the high byte's top nibble is not sample data), centred on
  `cycle/2 + 1` from the `0xB2` port-1 cycle register.  For an explicit VGM/VGZ import
  the importer exposes left/right PCM rows rather than pretending it can recover the
  four pre-mix voices from their sum.
  The fixed conversion reads the 12-bit value, subtracts that centre, and scales to
  signed 16-bit PCM at one quarter of full scale for mix headroom.  For Chaotix "Door
  Into Summer" the centred row is -8,176..7,785 (mean -575): previously the whole
  16-bit word was taken as a positive-only sample and the drums were effectively absent
  beside the FM mix.  The 3 s Chaotix render RMS consequently moves from 0.206 to 0.327.

For the ROM side, the linked decompilations were consulted for facts only:
[Sonic 1](https://github.com/mstan/SonicTheHedgehogRecomp),
[Sonic 2](https://github.com/mstan/SonicTheHedgehog2Recomp),
[Sonic 3 & Knuckles](https://github.com/mstan/sonic3andknucklesrecomp),
[Sonic CD](https://github.com/mstan/SonicCDRecomp) and
[Chaotix](https://github.com/YuutaTsubasa/ChaotixRecompiled).  Their sound drivers give
the SMPS opcode sets and the ROM tables; the VGM captures are the oracle for note and
register timing.  See `docs/251`.

## 250.2 The FM voice and TFI

`config::FmPatch` (core/include/akseq/config/fm_patch.h) is the one stored voice:

* four `FmOperator` values with `mul`, `detune` (YM 3-bit encoding), `totalLevel`,
  `rateScaling`, `attackRate`, `decayRate`, `sustainRate`, `releaseRate`,
  `sustainLevel`, `ssgEg`, and `amplitudeModulation`;
* `algorithm`, `feedback`, `lfoEnabled`, `lfoRate`, `ams`, `pms`.

TFI is exactly 42 bytes: algorithm, feedback, then four 10-byte records in register
(`S1,S3,S2,S4`) order: MUL, DT, TL, RS, AR, DR, SR, RR, SL, SSG-EG.  TFI detune 0..6 means
-3..+3 and is converted to/from the YM encoding at the boundary.  TFI has no LFO fields;
import preserves the chip's previous LFO fields (the parser starts them off), export
writes the 42 TFI bytes and leaves AMS/PMS/LFO out because the format has no place for
them.  VGI is 43 bytes (same as TFI plus AMS/PMS after feedback) and is documented but
not yet exposed as a separate import/export in the UI.

The Instruments tab shows the YM2612 panel when the selected instrument has an FM patch
or the running output target is `genesis`, `segacd` or `genesis32x`.  The panel has
editable fields for all four operators and algorithm, feedback, LFO enable/rate, AMS and
PMS, plus Import TFI / Export TFI buttons.  This is the `InstrumentPanel::fmSectionSummary`
readback used by tests.

## 250.3 Native renderer (not an emulator)

`play::GenesisRenderer` consumes the ordinary hub plan + `AkaoBank`:

* **YM2612** — four operators, all eight algorithms, feedback, LFO PM/AM, detune, charge-
  scaling and the documented envelope-rate table.  Phases are double-precision cycles and
  the whole FM path is oversampled (2× default, up to 4×) before decimation.  It does not
  reproduce the 9-bit output DAC.
* **SN76489** — three band-limited (polyBLEP) square tone channels and one LFSR noise
  channel, with 2 dB/two-stage volume attenuation matching the PSG scale.
* **RF5C164** — eight cubic-interpolated PCM channels with loop handling, per-track
  gain and pan.  The importer synthesises note events from the banked register traffic.
* **32X PWM** — VGM imports play the imported left and right streams as interpolated
  PCM; ROM loads (Chaotix) play the game's individual PWM sample-table rows on four
  hardware voices, with notes, per-voice volume and pan from the driver's commands.
* **YM2612 DAC** — VGM imports play grouped stream clips; ROM loads (Sonic 1/2/3) play
  the games' real DAC samples on one-shot notes triggered from the original driver.

The VU cells are the hardware profile, not the number of model tracks:

| target | cells |
|---|---:|
| `genesis` | 6 FM + 4 PSG = 10 |
| `segacd` | 6 FM + 4 PSG + 8 RF5C164 = 18 |
| `genesis32x` | 6 FM + 4 PSG + 4 PWM = 14 |

`SpuChannelStrip::setCellCount` and the preview profiles were changed to accept these
exact counts (the old 8/16/24 buckets snapped 10, 14 and 18).  `voiceView(0..N-1)` on
the renderer uses the same exposed order.

## 250.4 What passed on 2026-12-26

* `genesis_vgm` — synthetic VGM + TFI checks; real Green Hill, Sonic 2 Title, Chaotix
  ("Door Into Summer", compressed PWM block) and Sonic CD ("Palmtree Panic P' Mix")
  parses.  It validates the n-bit block decompressor and TFI round trip.
* `genesis_render` — Green Hill -> hub -> `GenesisRenderer`, 48 kHz, oversampling 2×,
  finite non-silent output (RMS about 0.48, peak 1.0 in the first second).  Chaotix imports
  6 FM + PSG + 2 PWM tracks and Sonic CD imports 7 RF5C164 channels / 125 clips; both
  render finite audio.
* `genesis_render` includes VGM export round-trips: a 2.5 s Green Hill import is exported
  as VGM 1.71, parsed again and re-imported; a 1.0 s Sonic CD RF5C164 import is exported
  with a type-2 data block, a `0x68` 64 KiB RAM copy and the per-channel RF5C164
  register traffic, then re-imports to 5 RF5C tracks / 10 clips.  A 1.0 s Chaotix
  import now also exports both 32X PWM streams as a type-3 DAC data block plus
  `0x90..0x95` stream control and PWM cycle/control registers; it re-imports to
  2 PWM tracks and 6 FM tracks (`pwmNotes=2`, `skippedNotes=0`).  The writer emits
  YM2612 FM/DAC, SN76489 PSG, RF5C164 PCM and 32X PWM.  The Green Hill round-trip now
  writes 7 DAC notes as 27,206 `0x2A` sample writes with `0x2B` bit 7 enabled and
  re-imports them as DAC clips.
* Project save/load (v4) carries the Genesis voice rows (`genesisPatches`), source PCM
  (`sourcePcm`) and each instrument's FM patch/hasFm bit; a v2/v3 header with the
  unchanged old layout is still accepted.
* **CDA sidecars** — the 34 `Sonic CD NN.mp3` files are Red Book/CD-DA tracks, not
  RF5C164 captures.  Opening one (or picking it in a folder list) decodes it through
  the existing vetted MPEG Layer III reader, adds one `kind=Cda` row with its source
  PCM, and emits a single long-note track at `rootKey=69`.  The renderer's hidden
  streaming pair (the two slots after the 18 exposed Sega CD cells) plays it at the
  source rate; the 18-card VU strip is unchanged.  The first sidecar test (`Sonic CD
  02.mp3`, 0.75 s cap) decoded 44,100 Hz / 33,075 frames to 180 ticks and produced
  peak 0.453 through `GenesisRenderer`.  The data ISO holds no raw 2352-byte sectors;
  no CDA rows are invented for it.
* **WAV sample import** — the existing Samples-tab WAV importer now also appends
  a Genesis bank row: a `kind=Dac` sourcePcm row at the WAV's rate/root key plus a
  fresh program in the editable instrument model, then reloads the native renderer
  so the sample the waveform pane shows is the sample that plays.  Non-Genesis
  sessions keep the previous model-only import path.
* **WAV is sample material, not a Streamed track** — the earlier `.wav` open route
  (which turned a WAV into one long `kind=Stream` note) has been withdrawn after the
  user's correction.  The Samples-tab import remains the WAV path and creates a
  sample/program in the bank.  The `Stream` voice kind and its core importer remain
  available for genuinely streamed audio, but are no longer fed from `.wav` files.
  The supplied Sonic CD `.STM` files are movie-stream packets (tiles plus Ricoh PCM),
  not a plain audio stream, so they are not guessed into this path.
* **Sega CD PSG path** — a synthetic VGM 1.51 header around Green Hill's real
  YM2612/SN76489 writes (RF5C164 clock 12,500,000) detects as `segacd`, imports
  5 FM + 1 PSG track, allocates the full 18-cell strip and renders audibly.  This
  confirms the Sega CD family does not lose its PSG tracks when the RF5C164 clock
  is present (the supplied Sonic CD VGMs themselves contain RF5C164 only).

## 250.5 Still open / next named increments

1. The writer now encodes YM2612 FM and DAC.  DAC rows reverse the importer's
   `(value-128)*256` mapping to emit `0x52 0x2A value` on the 44.1 kHz grid, with
   `0x52 0x2B 0x80` enabling channel 6.  RF5C164 is written (one 64 KiB sign-magnitude
   bank, `0x68` copy and channel registers), and 32X PWM as two stereo DAC streams
   around the `0xB2` cycle register.  PWM export is one continuous stream started at
   the first PWM sample; it is not re-armed at a VGM loop point (a named diagnostic
   says so if a loop exists).  CDA and generic Stream rows remain skipped.
2. ROM input: Sonic 1 `.md` now executes its own SMPS 68k driver from the ROM
   (`core/src/codec/genesis/sonic1_driver.cpp`, with the MIT M68K interpreter in
   `core/src/codec/genesis/m68k/`).  The catalogue has 19 music rows and 49 SFX rows;
   the original `StopAllSound@0x7259E` and `UpdateMusic@0x71B4C` code is executed
   once per 60 Hz frame.  Its YM2612/PSG writes are captured and fed through the
   existing register-capture pipeline into the ordinary hub/renderer model.  First
   Green Hill run: 60 updates -> 307 YM2612 + 41 PSG writes, 5 tracks, 31 notes,
   4 DAC triggers -> 2 real game sample rows (Kick 1700 frames, Snare 3808 frames),
   with tick 4:81 / 28:77 / 52:81 matching the VGM oracle.  A 68-id sweep (19 music +
   49 SFX) executed all 68; all 68 began emitting notes within 1 s.  The catalogue dialog now drives
   the normal `previewPlaySong`/one-shot SFX-policy preview slot and includes music
   rows too.
   `sonic2_driver.cpp` now also opens the supplied Sonic 2 1 MiB ROM: it SAX-unpacks
   the original Z80 high-level driver from `0xEC04A` into a private 8 KiB Z80 RAM,
   maps the serial nine-bit bank register (`0x6000-0x60FF`), the ROM window at
   `0x8000`, YM2612 latch/data and PSG, executes entry 0 and delivers the 0x38 IM1
   handler every 60 Hz frame.  The driver's own queue at `zAbsVar` (`0x1B80`) accepts
   native music `0x81..0x9F` and SFX `0xA0..0xF0`.  Four seconds of id 0x81 produced
   31,015 YM2612 + 323 PSG writes, 9 tracks and 101 notes; 17 DAC triggers map to two
   game sample rows (Kick 1320 frames, Tom 3612 frames), not per-write clips.
   `sonic3_driver.cpp` loads the literal, uncompressed Z80 SMPS Type 2 DAC driver
   image from ROM `0xE6000` (0x1BFF bytes) into private Z80 RAM, boots entry 0
   and delivers the IM1 `0x38` handler every 60 Hz frame with full T-state
   budgeting.  The driver's own `zMusicNumber` at `0x1C0A` accepts music
   `0x01..0x32`; SFX use `0x33..0xDB`.  Two seconds of id 0x01 produced 13,761
   YM2612 + 1,030 PSG writes, 9 tracks and 179 notes; 13 DAC triggers map to four
   game sample rows.  A headless UI open shows nine tracks (FM 1-5, PSG
   tone/noise, DAC) and the Genesis renderer.
   Knuckles' Chaotix's literal Z80 driver and its companion block run with the 68k
   VBlank read-and-clear of the PWM mailbox at Z80 `0x1BF7` reproduced; its 4 s
   id 0x01 run has 16 PWM notes over 3 real table samples (2168/3584/2080 frames at
   11000 Hz) on the four PWM voices, not a mixed stereo stream.  Sonic CD's SNCBNK
   banks execute their original 68k SMPS-PCM driver: the supplied ISO's nine banks
   all import music, and 70/70 real SFX rows import from their own bank; blank/placeholder
   rows are omitted by the bank's SFXIndex track data.  See 250.7 for the measured
   source/extraction details and the UI route.
3. FM-to-sample baking for non-FM target drivers is landed.  `bakeFmPatchToSample`
   renders one patch/key; `bakeGenesisBankForSampledTarget` (fm_bake.h) walks a
   Genesis bank, bakes every FM row at its unity key into `sourcePcm` and marks the
   copied row as a Dac sample, leaving the original operator bank untouched. It also
   materializes the same PCM as a real PS1 SPU-ADPCM sample section (`bank.samples`,
   articulation `spuStart`/`spuLoop`, 44.1 kHz, loops block-aligned with the shared
   hardware aligner; a row with no PCM gets a valid silent placeholder), so writers
   that read a sample bank rather than `sourcePcm` can carry the conversion too.
   `MainWindow::hubMaterialBankForExport` now takes this branch for Genesis-family
   sessions before the GC-material path, so the IT/sampled-target writer receives
   the same YM2612 state the editor plays; `Playback::load` does the same for a
   non-Genesis target engine.  Tested through `exportItFile`: Green
   Hill's 25 FM rows produced 177 IT samples / 1,228,132 sample bytes; the real
   `--export-it` headless UI path printed the bake report and wrote a 5,119,335-byte
   module.  The FM patch remains the native representation for the Genesis target;
   baking happens only when a sampled target is chosen.  A Genesis bank on the FF7
   host-image path is fitted to the host's sample-section size (the Prelude host is
   483,216 bytes; Green Hill's 1,173,568-byte bake became 467,968 bytes / 18 of 38
   articulations, 20 dropped and 137 notes repointed) with the full fit ledger in the
   export report; FF8/FF9 already fit in `psf_writer`.  A Genesis import is image-less
   (`Sequence::length` is the AKAO byte length, left 0); the old importer copied a tick
   count into it and made PSF export skip `layoutImageLessSequence`, failing with
   "size field (0) implies a length of 16".
4. Per-voice reconstruction from an arbitrary mixed 32X VGM stream remains open (it is
   a sum, so the pre-mix voices cannot be recovered from it).  This no longer affects
   the Chaotix ROM: its loader uses the game's original four-voice commands and
   individual PWM sample table.  Explicit VGM imports keep the faithful stereo rows;
   PWM export is landed as described above.
5. CDA sidecars and PCM `Stream` rows are landed.  A 2352-byte CUE/BIN track reader
   for raw mixed-mode images is still open (the supplied ISO is 2048-byte MODE1 data);
   Sonic CD's `.STM` movie packets are not a pure audio stream.

## 250.6 FM operator patch -> sample: the conversion design

An NES/PSX/software-mixer target cannot execute four YM2612 operators.  Its equivalent
of a Genesis instrument is a PCM sample, so the conversion is **an offline synthesis
job, not a lossy waveform copy**.  The renderer is already the authoritative sound of
the hub's plan, so the bake must call that renderer rather than introduce a second FM
implementation (docs/16: hub in, output out; no input->output shortcut).

**Unit of work.** Bake one `(FmPatch, note key)` pair for each distinct pair the song
actually uses, at the target's sample rate.  Key matters because key scaling and
detune/env rate are key-dependent; baking a single middle-key sample and pitch-shifting
it would lose the YM2612's key-scaled envelope and operator beating.  A program that
only ever plays, say, four keys gets four short samples.  Deduplicate exact
`(patch bytes, key)` pairs.  For a multi-key program the alternative is one sample per
region (e.g. three-semitone bands) with the region's centre key rendered, but that is a
second, documented quality step, not the default.

**Render.** Build a temporary `HubSchedule` with one track, one note at the requested
key, velocity 1, tempo 120 (any tempo; the bake measures frames directly), duration
long enough for attack plus a stated sustain window (start with one second, then the
patch's full decay to the sustain level).  Populate a temporary `AkaoBank` with the
real `FmPatch` row and a `programMap` entry 0 -> row 0, configure
`GenesisRenderer` with the target sample rate and oversampling 2 (4 for a quality
export), then render the note plus a release tail.  Trim the attack-to-sustain part
into a `AkaoBank::SourcePcm` row:

* `rootKey` = the baked key;
* `sampleRate` = the target rate;
* `loopStart` after the attack has reached the sustain portion, `loopEnd` = the end of
  the sustain window, `looped=true` for a held note; bake a one-shot variant when the
  target cannot loop or the patch is used for a drum hit;
* level-normalise **per patch** by one documented constant (not per note) so the set
  keeps the relative velocity of the FM voice; the target's NES/PSX mixer then applies
  its own volume lane.

**Where it lands.** Put the baked rows into `AkaoBank::sourcePcm` (already the exact
source-domain PCM carrier) and map the original program to those rows in the target
bank's `programMap`.  `GenesisVoiceKind::BakedFm` is the row tag.  The same renderer
path is used for SNES BRR/PSX ADPCM recoding downstream; no new FM implementation is
introduced.  The human-readable report for the conversion should state how many
patches were baked, the sample count/bytes, and that looped NES one-shot constraints
can make a held FM note decay as a sample (the NES has no sample loop).

**Things the conversion deliberately does not promise.** Feedback/algorithm nuances
above the rendered sampling rate, the 9-bit YM DAC, sub-frame LFO phase and key-scaled
envelopes across keys outside the baked set are not recoverable from one PCM clip.
The native Genesis target never pays this loss: it keeps the four-operator patch and
the `hasFm` bit.

## 250.7 Original-driver game loads: true samples, names and the VGM rule (2026-12-27)

**The rule.**  Opening a Sonic-family `.md`, `.32x` or Sonic CD `.iso` uses the game's own
driver, sequence bytes, sample pointers/lengths/rates and sample bytes.  VGM/VGZ is never
read on those paths; it is imported only when the user explicitly opens a VGM/VGZ (or
when a test compares it as an oracle).  The old raw YM2612 `0x2A`/`0x2B` capture path
remains for explicit VGM imports but is disabled for game-driver loads
(`GenesisImportOptions::includeDacStreams=false`).

**Sonic 1 DAC.**  The 68k SMPS driver writes `$81/$82/$83` to Z80 `$A01FFF` (and the
`$88..$8D` timpani variants as a pitch byte at `$A000EA` then `$83`).  Those writes are
captured as triggers.  The real samples live in the Kosinski-compressed Z80 DAC driver
at ROM `0x72E7C`: the decompressed image holds a three-entry (start,size,pitch) table at
`0xD6` and the JMan delta table at `0x22`.  Kick/Snare/Timpani decode to 1700/3808/8236
frames.  The rate is `3579545 / (150.5 + 13*(counter-1))` — the driver's counter 23
plays Kick at 8201 Hz and counter 1 plays Snare at 23784 Hz (the disassembly's WAV
exports use the nominal 8250/24000 Hz, but the hardware plays the integer counter).
One second of Green Hill: 4 triggers -> Kick+Snare, 31 notes, 5 tracks.  Boss's
timpani variant test maps Timpani's 8236-frame row.

**Sonic 2 DAC.**  The Z80 driver's `zCurDAC` (`0x12FF`) trigger flag and the DAC track's
`SavedDAC` (`0x1BA5`, sequence ids `0x81..0x91`) are captured.  The driver image at
`0x1B3` holds the delta table; the seven base samples are at `0x1233 + 4*i` (ROM
`0xE8000 + (ptr & 0x7FFF)`, JMan packed) and the 17-entry playlist at `0x124F` chooses
the base sample and rate.  The rate is `2*3579545 / (295 + 26*(counter-1))`.  The names
Kick, Snare, Clap, Scratch, Timpani, Tom, Bongo are the Sonic 2 disassembly's developer
 labels (`SndDAC_Kick`, ...), not strings stored in the ROM.  4 s of id 0x81 (the
 2-player results screen):
17 triggers -> 2 used rows (Kick 1320 frames @8257 Hz, Tom 3612 @13533).  (The
first music id 0x81 in this disassembly is the 2-player results screen; Green Hill
is id 0x82.)

**Sonic 3 DAC.**  The Z80 `zDACIndex` (`0x1C30`) writes `0x01..0x44` become DAC ids
`0x80 + value`.  The bank table at ROM `0xE60DC`, per-bank setup pointer tables and the
delta table at `0xE6000+0x10EE` give each id's sample pointer, length and rate byte
(`3579545 / (151.5 + 13*(counter-1))`); all 68 ids validate (47 unique blocks).  Rows
use the game's numeric ids (e.g. `Sonic 3 DAC 86`), because the ROM stores no names.
2 s of id 0x01: 13 triggers -> 4 rows (86 1438 @18790 Hz, 8C 192 @14761, 84 2266 @7512,
8A 704 @8983).

**Chaotix PWM.**  The 32X's slave SH-2 table is at ROM `0x58000` (big-endian start,
length, loop, step per 16-byte entry; start masked with `0x1FFFFF`).  Each voice's
command is a 16-bit word left in Z80 RAM `0x1BF8`: low byte = sample id (`0x15` is the
64-byte silent sample), high byte = L/R volume nibbles.  The 68k VBlank routine at ROM
`0x7848` copies the nine mailbox bytes starting at `0x1BF7` and writes zeros back; the
importer reproduces that read-and-clear, so every surviving command is a real strike
frame (the previous code read stale held words).  The rate is the game's 11,000
interrupts/s (PWM cycle 1047, timer clamped to 2) times `min(step, 0x800)/0x800`; all
table steps are 0x800 or lower prescaled values (0x659/0x4C2/0x5FE).  Four s of id 0x01
gives 16 sequence notes mapped
to whole table samples 00 (2168 frames), 01 (3584) and 09 (2080) at 11000 Hz, on the
used PWM voice tracks; the renderer now exposes 6 FM + 4 PSG + 4 PWM = 14 cells.  No
mixed drum-loop or stereo stream row is created on the ROM path.

**Sonic CD SMPS-PCM.**  The ISO's nine `SNCBNK*.BIN` files (`1B,3B,4B,5B,6B,7B,8B,B1,B2`)
are loaded to sub-CPU PRGRAM `0x40000`; the original 68k driver is called at
`0x40010` at its Sega CD timer rate (`12.5 MHz / 384 / 256 / 2 = 63.578 Hz`).  The
driver's song queue is `variables+0x0A` (four slots; `pdrvSndPlay` is +0x09) and its
mode byte is `variables+0x0E`; those offsets matter — with the mode byte wrong the SFX
tracks are searched in the song-track table and no notes are produced.  Music is id
`0x81` (one per bank).  Each bank's `SFXIndex` is found through its `DriverInfo`
(fields: `PCMS_START=0xB0`, `PCMDrvOrigin=0x40010`); rows whose first track byte is
`0xF2` (Stop, blank effects) or `0xFE` (`TrkCmd_Invalid`, the "Unknown" placeholder) are
omitted.  The seven zone banks and two boss banks are all imported: 9/9 music and
70/70 real SFX rows.  Palmtree's 1 s music: 64 timer updates, 329 RF5C164 writes, 3
full sample rows, 15 notes; the VGM "Palmtree Panic 'P' Mix" reference has the same 15
notes aligned within 2 ticks.  Sample names are numeric (`Sonic CD PCM nn`), with the
bank/stage titles coming from the game/disassembly labels, not the ROM.

**UI.**  A Sonic CD `.iso` (or any `SNCBNK*.BIN`-carrying image) is claimed at the top of
`openIsoDisc` before the PlayStation FF7/SNTp scanners.  The Modal (Mode::Rom, catalog
driver `segacd`, source path = the ISO) lists each bank's music and its real PCM SFX
rows; the catalog source index encodes `bankIndex<<8 | soundId`.  Both music and SFX
rows run through the same `previewPlaySong`/one-shot path and the `segacd` Sega CD
preview engine.  `--selftest-songlist-preview` passes `sonic-cd-iso music` (peak 32767)
and `sonic-cd-iso sfx` (peak 24074), both target `segacd`.  A headless open of the
supplied ISO loads "Sonic CD.iso" with seven tracks.  The Open dialog's existing disc
image filter already lists `.iso`; no `.iso` file is copied into the build.

## 250.8 Full-song capture, meters and the SN76489 latch decode (2026-12-27)

**Songs ended at 12 s, not at the driver's loop.** The UI passed 8 s for a preview and
12 s for an open (`music ? 8.0/12.0 : 4.0`), and every Sonic importer rejected a
`maxSeconds` over 60 and fell back to 4 s.  Every music import therefore ended after
12 s of sequence regardless of the driver.  The UI now gives music a 300 s detection
budget and SFX the old 4 s; the importers accept up to 600 s.

Each Sonic driver now exposes its music-track state once per driver frame.  The shared
`core/src/codec/genesis/driver_loop.h` (`DriverLoopTracker`) records the full state —
track data pointers, playback flags, stack pointers and the loop-counter / call-stack
bytes — and stops when the same state occurs again at least 4 s later.  The earlier
occurrence is the loop start and the current frame the loop end; the sequence therefore
carries real loop markers and a loop region.  If all music tracks stop first, the import
recognises a non-looping jingle and stops there (with a 0.25 s tail for the note
release).  A pointer-only signature found a 15 s internal repeat in Chaotix's "Door Into
Summer"; including the stack/loop counters rejects that and finds the real 67.33 s
cycle.  Measured first detected loops (`tests/genesis_render.cpp`):

| driver / id | loop start..end (s) | loop length |
|---|---:|---:|
| Sonic 1, 0x81 Green Hill | 14.45..91.25 | 76.80 s |
| Sonic 2, 0x81 (2P results) | 23.72..65.07 | 41.35 s |
| Sonic 3, 0x03 Hydrocity Act 1 | 18.95..75.77 | 56.82 s |
| Chaotix, 0x01 Door Into Summer | 67.33..134.67 | 67.33 s |
| Sonic CD, bank 1B Palmtree Panic | 2.03..86.59 | 84.56 s |

The loop lengths match the VGM oracle where the oracle states one (Sonic 1 GHZ 38.45 s
VGM loop vs a 76.8 s captured two-pass cycle; Chaotix 67.33 s equals the VGM loop
exactly; Sonic CD 84.23 s VGM loop vs 84.56 s).  The exact loop-start sample differs
when the driver's loop counters need an extra pass before the state repeats; the
captured loop region is still a faithful complete cycle and never cuts the song at the
old 12 s point.  The test asserts both `end > 12 s` and a loop at least 20 s long.

**Meters.**  The SMPS 68k, SMPS Z80 Type 2 and SMPS-PCM drivers have no meter command.
Like the GC/N64/SFC importers, `Builder::finish` now states the default 4/4 explicitly:
`0xFD TimeSignature (48 ticks/beat, 4 beats/measure)` and `0xFE Measure (1,0)` at tick 0
on the first kept track, for game and explicit-VGM Genesis imports.  The notation ruler
and Tempo/meter tab therefore have a meter instead of "none".  A headless Sonic CD open
shows **4/4**, **300.00 BPM**, **00:00.00 / 01:26.59**, tick 0 / 20781, and one loop
region ("T1 loop") in the shipped app.

**SN76489 register decode.**  The old PSG capture decoded the latch byte as
`(value >> 4) & 7` and used that number as a channel index (0..2 tones, 3 noise, 4..7
volumes).  That is not the SN76489 register map.  A real latch byte is bit 7 = 1,
bits 6-5 = channel (0..3), bit 4 = 0 for tone/noise frequency (or noise control) / 1
for volume, bits 3-0 = low data nibble; a following byte with bit 7 clear continues
that latched register with the high six frequency bits.  So in the supplied Green Hill
VGM, `0x9F/0xBF/0xDF/0xFF` are the four volume-off writes, `0xE7` is noise control
(NF=3, white), `0xF3` is the noise volume (3), `0xC0 0x00` is tone-3's period, etc.
The old decoder turned those into bogus tone periods, noise control values and
volumes — the source of the untuned PSG noise and piercing tones.

The new decode implements the actual latch map.  Noise tuning is now the hardware
formula: NF 0..2 shift at `clock/(512 << NF)` (`0x10 << NF` tone-counter ticks), and
NF=3 follows tone-3's `clock/(32*period)` (period 0 read as 0x400).  The renderer's
PSG noise phase uses a scale of 8 for the stored coarse NF 0..2 pitch and 1 for NF=3;
tone-3 period changes retune/retrigger an active NF=3 noise note.  The synthetic test
`testSn76489RegisterDecode` builds the exact latch sequence and asserts three notes
with keys **69, 69, 81**: tone period 0x100 = 437.1 Hz (69), noise NF3 on tone 3
(69), and noise NF0 stored as `clock/(512*8)` = 873.9 Hz (81) → rendered at the true
6991 Hz shift clock.  The real Green Hill VGM now imports 5 FM + 3 PSG tracks (was 1
PSG track), and the 1 s Sonic 1 driver capture is 5 tracks / 31 notes; the 4 s Sonic 2
run is 9 tracks / 101 notes; the 2 s Sonic 3 run is 9 tracks / 179 notes.  The game
driver captures are in `tests/genesis_render.cpp`, and the SN76489 synthetic register
test is in the same executable.

## 250.9 SFX pitch bends are fast pitch writes (2026-12-27)

The Sonic 1 SFX rows in the app are not produced by the static SMPS walker
(`smps68k.cpp`); `loadSonic1DriverSound` executes the ROM's original 68k driver and
hands its register trace to `importGenesisPerformance`.  `Builder`'s segmented-note
writer treated any pitch change held for fewer than 32 canonical ticks as music
vibrato and dropped it.  A driver update is 1/60 s = 4 canonical ticks, so an SFX
detune (`E1`), modulation (`F0`, with the driver's wait/speed/delta/steps law) or
relative transpose (`E9`) bend changes pitch every 4–16 ticks and vanished: Sonic 1
SFX `0xA8` (the rising pitch sweep) imported as ONE 35.00 note, and only 6 of 49 SFX
had any slurred retune at all.

`GenesisImportOptions::captureFastPitchChanges` keeps every sustained pitch write as
a slurred retune (the existing `0xCC/0xCD` SlurOn/SlurOff model, no new synth path).
The Sonic 1/2/3, Chaotix and Sonic CD driver loaders enable it for SFX queue ids only;
music keeps the 32-tick filter that stops Green Hill's lead vibrato from becoming
thousands of notes.  Measured on the supplied Sonic 1 ROM: 27 of 49 SFX now carry
slurred retunes (1,223 segments total); `0xA8` is 39 notes / 38 slurred with 38 pitch
steps spanning 33.00–105.00, and the Genesis renderer reports `planned=39 started=1
ended=1` — one attack, all continuations retuning the same voice.  The regression
`testSonic1SfxPitchBends` pins the note count, pitch steps, pitch span and the
single-attack render path.

## 250.10 SN76489 noise tuning (2026-12-27)

The user asked to double-check the PSG noise tuning. The SN76489 noise generator is a 16-bit
shift register: NF 0..2 shift at `clock/(512 << NF)` (6991.3 / 3495.6 / 1747.8 Hz at
3.579545 MHz), NF=3 is shifted by tone generator 3's output frequency
`clock/(32*period)` (a zero period is the Sega PSG's maximum rate, not 0x400), and the
noise-control bit 2 selects white noise (1) or periodic
noise (0). The Sega VDP PSG's white-noise feedback taps are 0x0009 (bit 0 XOR bit 3) and
periodic noise rotates the register, emitting one pulse every 16 shifts.

`GenesisRenderer` was wrong on both details: it used a 15-bit LFSR with taps 0/1, and
periodic noise toggled bit 0 on every shift — a square at shift-rate/2 instead of
shift-rate/16, three octaves (8x) too high. `testPsgNoiseTuning` pins the rendered
transition rate: NF0 periodic measured **7,040.9 transitions/s before, 882/s after**
(the shift rate 6991.3/16 = 437 Hz pulse becomes 880/s on the AKAO semitone grid,
key 81 = 880 Hz, ×8 = 7040 Hz); NF3 periodic with tone-3 period 0x100 measured
**442.3/s before, 55.28/s after** (440/16 = 27.5 Hz pulse → 55 sign changes/s).
Every noise mode, NF3 included, stores one eighth of its shift clock and the renderer
multiplies the phase by 8: the two cancel, so the shift clock itself is correct (7040 Hz at key 81 is the
nearest semitone to the hardware 6991.3 Hz, a 12-cent AKAO note-grid quantisation,
not a rate error).

**Sonic 2 Song 2 hi-hat (added after the user's follow-up "the SMS noise is tuned wrong
still, it sounds very low pitched in that song than it should").** The raw PSG trace of
sound id `0x82` shows the driver writes tone-3 period `C0 00` (period 0), then `E7`
(NF3 white) and the noise volume envelope `F2..FA`; it writes no other tone-3 period.
The Sonic 2 disassembly's `zPSGFrequencies` last entry (target 223721.56 Hz) rounds to
period 0 and its comment says that is "the PSG's maximum frequency ... used by the
noise channel to create a sound similar to a hi-hat". On the Sega VDP PSG period 0 is
the maximum rate (equivalent to period 1, `clock/32` = 111,860 Hz). The importer's old
fallback `0 -> 0x400` therefore produced 109.34 Hz (AKAO key 45) instead of a hiss.
The fallback is now period 1, and NF3 noise uses the same stored `/8` pitch convention
as NF0..2; at maximum rate the key clamps to 127 and the renderer's ×8 phase gives
100.3 kHz (one LFSR shift per sample at 44.1 kHz). Song 2's noise notes now capture at
127.00; `testPsgNoiseTuning` measures the NF3 tone-3-period-0 case at **22,140.5 sign
transitions/s** (old rumble ~100/s), while NF3 with period 0x100 still gives 437 Hz /
55.28 transitions/s. `testSonic2Song2PsgLevel` still reports PSG/FM RMS 0.0619/0.2032.

**Noise level trim (after the user's "Noise is a bit too loud now").** At Song 2's
maximum NF3 rate the LFSR shifts at ~100 kHz, above our output sample rate. The real
chip's analog/anti-alias path retains only `sampleRate/shiftRate` of a white sequence's
power above Nyquist, so its RMS falls by `sqrt(sampleRate/shiftRate)`. Our state-per-
sample renderer was holding that fastest noise at full ±1, making it about 3.6 dB too
loud beside the tones. `psgSample` now applies exactly that band-limit gain when
`shiftHz = midiToHz(pitch) * 8 > sampleRate`: at 44.1 kHz and the key-127 max rate
(100.3 kHz) the gain is **0.663**. Measured left peaks: normal-rate NF3 noise
**0.397748**, max-rate noise **0.263673** (ratio 0.663). Song 2's PSG/FM solo RMS moves
**0.0619/0.2032 = 0.305 (−10.3 dB) → 0.0452/0.2025 = 0.223 (−13.0 dB)
over 4 s**, and **0.0953/0.1806 = 0.528 (−5.6 dB) → 0.0713/0.1806 = 0.395 (−8.1 dB)
over 8 s**; full-mix RMS 0.2305 → 0.2208 over 8 s. Normal-rate tone/noise levels and
the tone channels are untouched; `testPsgNoiseTuning` pins both peaks and the 0.663
ratio, and `testSonic2Song2PsgLevel` still passes (ratio > 0.20).

## 250.11 PSG volume and mix level (2026-12-27)

The user then reported "I can barely hear the PSG tones and noise". Two separate
gain errors caused it:

1. **Double channel gain.** `GenesisRenderer` put the track/velocity gain into each
   slot's `leftGain`/`rightGain` (`updateSlotGains`), then the PSG and sample branches
   also copied `effectiveGain` into their per-sample smoothed envelope and multiplied
   by both. Every PSG and sample channel gain was therefore squared: the chip's
   2 dB volume steps became 4 dB steps (volume 6 is 0.251, but 0.063 when squared;
   volume 12 is 0.063, but 0.004 when squared). The smoothed envelope is now a 0..1
   attack/release fade only; `leftGain` carries the channel gain exactly once.
2. **PSG box level.** FM is normalised by `1/8192` (the 14-bit YM2612 output), but
   PSG used an arbitrary `0.16` full-scale box. Picodrive's SN76496 core puts one
   PSG channel at volume 0 at `MAX_OUTPUT/4 = 4608` against the YM2612's 14-bit clip
   at 8191, so one PSG channel full-scale is `4608/8192 = 0.5625` of a full-scale
   FM channel. The old box was about 11 dB low. `psgBox` is now 0.5625.

`testPsgVolumeGain` pins both: a PSG tone and the noise channel at volume 0 peak at
0.3977 in the left channel (0.5625 × pan 0.7071 ≈ 0.398), and volume 6 is 0.251969×
volume 0 for both (the correct −12 dB step, not 0.0635×). Green Hill's 4 s render
measures PSG solo RMS 0.1976 vs FM solo RMS 0.3670 (**−5.4 dB**, up from −16.3 dB
after the one-gain fix alone), full-mix RMS 0.3923 → 0.4313, peak still 1.0; the
`genesis_render` Green Hill line is rms=0.443159 peak=1 active=6.

**Sonic 2 Song 2.** The follow-up report ("the psg in sonic 2 Song 2 is near
inaudible") is the app's second music row = original driver id `0x82`. Its PSG tone
rows run at register volumes 5–7 (about −14…−18 dB) and the noise row is the loudest
PSG part, so the old squared gain + 0.16 box buried it (a PSG solo some 28 dB below
the FM). On the fixed mixer the measured PSG/FM solo RMS is **0.0619 / 0.2032 =
0.305 (−10.3 dB) over the first 4 s**, and **0.0953 / 0.1806 = 0.528 (−5.6 dB) over
8 s**; full-mix RMS 0.2305 over 8 s. `testSonic2Song2PsgLevel` in
`tests/genesis_render.cpp` pins the first-4-s PSG RMS > 0.03 and PSG/FM > 0.20.
Note: the normal exe was still the 5:39 PM pre-fix link while the user's 17:51
session was running; it was relinked at 6:25 PM with both the noise and volume fixes.

## 250.12 Sonic CD FM sound effects and sequence tracks (2026-12-28)

The PCM banks were not the whole of Sonic CD's sound driver. The main-CPU boot
program `MDINIT.MMD` embeds the game's SMPS FM Z80 sound-effect driver and its
80-entry SFX index (`90h..DFh`). The driver image is located by its literal
68000 load sequence and executed at its native Z80 entry (including its own
YM2612 timer-B polling loop); it is not replaced by a static note table.

All 78 non-blank effects import through that driver. `A9h` and `ABh` are
immediate-stop placeholders in the original data and are omitted from the
catalogue, matching the PCM path's omission of blank/placeholder rows. Each
used FM channel becomes a normal sequence track with its own patch, notes,
effects and pitch-bend/slur data; SFX `91h`, for example, yields two FM tracks
and renders audibly through the `segacd` target (`testSonicCdFmOriginalDriver`,
rms 0.236 / peak 0.655 on its first second). The 78-effect sweep imports every
non-blank row with non-empty FM tracks.

The Sonic CD picker encodes FM rows with bit 16 of `sourceIndex` and reads
`MDINIT.MMD` from the user's ISO on demand. `--selftest-songlist-preview` now
checks the real catalogue has 78 FM rows, loads SFX `91h` through the original
driver, and previews both PCM and FM rows through the Sega CD preview engine.

## 250.13 VGM input parity with the ROM/ISO drivers (2026-12-30)

The explicit VGM/VGZ input path was importing register captures with three
approximations that did not survive an A/B against the original-driver paths:

* **YM2612 DAC (Sonic 1/2/3 and SoR DACs).**  `captureDac` grouped every
  contiguous stream of `0x2A` writes (any gap <= 64 samples) into one PCM clip
  and played it at a single average sample rate.  Sonic's Kick (8201 Hz) and
  Snare (23784 Hz) are written back-to-back with no silence gap, so both were
  warped to the mean rate (for Green Hill's first burst, 1700 + 3808 frames
  became one 14788 Hz clip).  The importer now rebuilds the DAC's actual
  44.1 kHz output: each `0x2A` byte is held until the next write and the whole
  contiguous run is a 44.1 kHz sample row, so every native rate is reproduced
  at its real timing.  Measured against the Sonic 1 ROM driver, the Green Hill
  DAC-only render moved from visibly different drum lengths to **RMS 0.0958 vs
  0.0940** over 4 s (peak 0.513 vs 0.502).
* **Fast pitch writes (SoR LFOs, bends and SMPS modulation).**  The shared
  `emitSegmentedNote` split stable pitch changes into slurred notes but threw
  away any change held for less than 133 ms.  SoR's 60 Hz software LFO and
  pitch bends are exactly those short writes, so the SoR VGM path lost its
  vibrato/bends while the ROM path (which passes `softwareLfos` and
  `pitchChangesAsSlides`) kept them.  The importer now keeps the slow-retune
  note segmentation but also emits every rejected intermediate pitch as a
  `SourcePitchSlide` inside its containing note.  The note structure is
  unchanged (Green Hill still has its 24 SMPS slur continuations), while the
  SoR VGM hub now carries the driver's modulation: SoR1 "The Street of Rage"
  4 s render **RMS 0.02323 vs ROM 0.02307 (0.7%)**, SoR2 "Go Straight"
  **0.05196 vs 0.05194 (0.04%)**; before the fix their hub slide lanes held
  8 points each instead of the captured trajectory.
* **RF5C164 (Sonic CD).**  `captureRf5c164` snapshotted the 64 KiB PCM RAM at
  each note-on and scanned to the first `0xFF` loop marker.  A Sonic CD VGM
  does not contain a static RAM image: the 68k driver streams 512-byte chunks
  from the VGM type-2/compressed data block into the chip's banked RAM
  (`0x68` copies through the `0x07` bank window) while the song plays.  At
  note-on only the first 512 bytes were resident for many voices, so real
  samples were truncated (Palmtree Panic's 37211-frame sample became a
  512-frame clip).  The VGM importer now runs a small RF5C164 playback model
  while walking the VGM event list: it applies the same banked memory copies,
  `0x02/03` step, `0x04/05` loop address, `0x06` start address, `0x07`
  master/channel/bank control, `0x08` active-low enables and `0xFF` loop
  markers at the chip's clock/384 rate, and records each sounding note's
  channel waveform into a sample row (deduplicated by content).  Original
  note pitch is preserved by compensating the row's stored rate, so the
  sequence's note tick/key/duration still aligns with the ISO driver while the
  PCM is the streamed waveform.  Palmtree Panic 1 s VGM vs ISO driver:
  **0.2083 vs 0.2082 RMS (0.08%)**; before the fix it was 0.2705 vs 0.2078.

Regression coverage:

* `genesis_vgm` — `testDacStreamKeepsExactTiming` pins a no-gap two-rate DAC
  stream to a 20-frame 44.1 kHz row with held writes (old code: one 6-frame
  averaged-rate row); `testFastPitchWritesBecomeSlides` pins fast held-note
  pitch writes reaching `sourcePitchSlides` without becoming new attacks (old
  code: zero slides).
* `sor_driver` — renders the SoR1/SoR2 VGM imports beside their original ROM
  driver imports and requires the slide lane to be present and the 4 s RMS to
  match within 8% (measured 0.7% and 0.04%).
* `genesis_render` — Green Hill VGM DAC rows must be on the 44.1 kHz grid
  (old code produced per-burst averaged rates), and the Palmtree Panic VGM
  render is compared with the ISO SMPS-PCM driver render within 10% (measured
  0.08%).
