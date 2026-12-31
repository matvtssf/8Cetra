# 253 — Streets of Rage 1–3 original-driver ROM support

Status: the three Mega Drive ROMs in `SoR123/` open through their original
sound drivers for both music and game sound effects.  The ROM is the only
source used for playback: no VGM is read for a ROM row.

## 253.1 ROMs, dispatch and catalogues

The loaders use these ROM signatures and driver entry points:

| Game | ROM in `SoR123/` | Driver | Identification | Music | SFX |
|---|---|---|---|---|---|
| Streets of Rage / Bare Knuckle | `1/...World...Rev A.md` | MUCOM 68000, `StopAllSound@0x72F8A`, `UpdateMusic@0x72914` | unique command-dispatcher byte sequence in the 512 KiB image | 17 rows, `0x81..0x91` | 60 rows, `0xA0..0xCF` and `0xD0..0xDB` |
| Streets of Rage 2 | `2/Streets of Rage 2 (USA).md` | Mucom-MD 0.85, `Init@0x4000C`, `Update@0x40000/0x40004`, `SoundCommand@0x40008` | `MUSIC DRIVER  Mucom-MD` at `0x40000` | 26 rows, `0x100..0x11B` except the game's empty `0x10C` and `0x110` blocks | 107 rows: DAC `0x200..0x234`, FM `0x420..0x44B`, FM `0x450..0x454`/`0x456`, PSG `0x74C..0x74F` |
| Streets of Rage 3 | `3/Streets of Rage 3 (USA).md` | Ancient Music Driver 1.00, `Update@0x1A8000`, `SoundCommand@0x1A8004`, `Init@0x1A8008` | `Ancient Music   Driver -MD-` at `0x1A8000` | 36 rows, `0x100..0x123` | 136 rows: DAC `0x200..0x251` (valid banks), FM `0x340..0x395`, PSG `0x4A0..0x4A5` |

The game's own sound-test tables define the catalogue IDs; no names are
embedded in the ROMs.  The Open dialog therefore shows generated numeric rows
("Streets of Rage 2 Music 01 (0x100)", "… SFX 01 (0x200)") and routes both
Music and Effects, plus the modal Preview button, through the same original
driver loader.  `previewPlaySongImpl` resolves the row's game and sound ID from
the picked `.md`, so a previous session's folder cannot stand in for it.

The three loaders share the Genesis performance importer: the executed driver's
YM2612 and SN76489 writes become a performance, then the normal hub projection,
schedule and Genesis renderer produce the editable song.  No input-to-output
shortcut is added for these games.  The importer also fills
`Sequence::noteCount` from the emitted note events, so the editor's status bar
reports the real note total instead of zero.

## 253.2 Driver execution

* **SoR1.** The 68k core runs the unchanged 512 KiB ROM driver at 60 Hz.  Its
  `0xD0..0xDB` commands reach a Kosinski-compressed Z80 DAC player at
  `0x795A2`; the loader decompresses and executes it, observes its sample
  triggers, and decodes the 9 internal plus 8 banked MUCOM DPCM entries at Z80
  table `0x19B` and ROM `0x78000` (17 rows total).
* **SoR2.** The 68k core executes the Mucom-MD interface and uploads the Z80
  image at `0x559C2` (0x2000 bytes).  DAC sample tables are the Z80-internal
  table at `0x1BF` and the 53 banked entries in ROM banks 12–15
  (`0x60000..0x7FFFF`); bank-relative sample offsets are honoured.
* **SoR3.** The 68k sequence side and the Z80 YM/PCM side are both executed.
  The Z80 image comes from `0x1A9FAE`; PCM triggers select ROM banks 58–63
  (`0x1D0000..0x1FFFFF`) and the driver's fixed delta table at **10,000 Hz**
  (~358 T-states @ 3.58 MHz, matching the 27 reference VGMs).  The driver tick
  cadence is **60 Hz** (NTSC calls `0x1A8000` once per 60 Hz VBlank; PAL
  compensates six updates per five 50 Hz frames to yield 60 Hz).  After
  `SoundCommand`, the Z80 is allowed to drain its `0x83` reset request on
  `$A00003` before update 0 fills `$A00017`, preventing frame-0 FM patches,
  notes, and DAC triggers from being wiped.  Loop tracking includes the 9th
  music channel (`0xFFA43E`, DAC rhythm).

All three capture full-song loops from the driver's own loop state.  The loop
snapshot includes the channel sequence pointer and the driver's loop flags and
counters, but not per-frame expression/volume state that would prevent a
steady-state match.

## 253.3 Software and hardware LFOs

The games' own pitch modulation is preserved as hub vibrato, not flattened into
thousands of fast pitch-change notes:

* The MUCOM-style software LFO is observed while the ROM driver runs.  Its
  delay, speed, depth, form and step/accumulator state are captured per native
  channel.  YM2612 channel IDs use the `0x28` encoding `{0,1,2,4,5,6}`; the
  loader maps these to the six mixer channels `{0,1,2,3,4,5}`.
* Events become the central `Vibrato` (`0xB4`, delay/rate/form), `VibratoDepth`
  (`0xB5`, cents) and `VibratoOff` (`0xB6`) controls.  The rate code follows
  the Player's 243.75 Hz LFO clock and the selected form's loop length; depth
  is converted at the note's base F-number for FM, or period for PSG, because
  the drivers add raw register units.
* `GenesisRenderer` consumes the hub vibrato lane for both YM2612 FM and SN76489
  PSG voices.  This closes the previous gap where the lane existed but neither
  voice family audibly applied it.
* The YM2612's hardware LFO is independent of the driver software LFO.  The
  renderer now advances its phase at the chip's LFO rate and applies PMS to
  FM frequency and AMS to operator level; the synthetic hardware-LFO gate
  distinguishes a fixed-pitch render from one with the phase active.

## 253.4 Pitch bends and volume automation

The original drivers also express their expression as raw register writes,
not only as note commands.  Two gaps were closed after the first ROM pass:

* **YM2612 volume.**  Operator total-level writes used to update the stored
  patch without producing a hub control point.  The importer now gives the
  carriers relative TLs inside the patch and puts their common attenuation in
  the hub Volume lane at the YM2612's 0.75 dB per TL step.  A TL write during
  a held note emits a volume point immediately, and a write before key-on
  becomes the note's starting level.  This handles both attenuation and
  release of attenuation; all 79 music rows and 194 effect rows now carry
  volume automation where the driver writes it.  (The existing PSG path
  already carried its 4-bit volume writes.)
* **Software LFO depth & vibrato separation.**  SoR2 (`0x41EF4`) and SoR3
  (`0x1A9484`) store `$80(a6)` (`depth`) as a big-endian 16-bit word.  Only
  fast bounded oscillations (`active`, `step != 0`, `depth` in `[2, 32]`,
  `rateHz` in `[2.0, 25.0]`) are emitted as `GenesisSoftwareLfo::Arm` vibrato
  (with real `delaySeconds` from the driver update rate); slower or wider
  sweeps flow through YM2612/PSG register capture as `SourcePitchSlide` bends.
* **Dynamic FM panning & PSG ordering.**  `captureFm` emits `Pan` (`0xAA`) at
  every note onset and on every `0xB4..0xB6` pan change (keeping L=0/R=0 as
  muted gain rather than center pan).  `capturePsg` starts a note when period
  becomes non-zero after volume was already unmuted, and restarts noise notes
  when periodic/white mode flips.
* **Per-song BPM estimation.**  Instead of a hardcoded 300 BPM across Genesis
  drivers, the importer timestamps events at 44100 Hz and estimates BPM from
  note-onset circular resultant coherence (`r1`, `r2`, `r4`, falling back to
  120 BPM when unconfident).
* **Pitch bends.**  A driver pitch-register change while a key is held is
  captured as an absolute, fractional `SourcePitchSlide` (tick, duration,
  sounding MIDI pitch, track) rather than being filtered by the 32-tick
  "new note" stability rule or approximated by whole-semitone `0xA4`
  gestures.  The hub projection copies these points into `HubTrack::slides`;
  `GenesisRenderer` applies that lane to FM, PSG and sample pitch alongside
  vibrato.  The piano-roll layout and hub-driven effect rack show the same
  points, including the bent-note drawing.  Source slides are saved and
  loaded in project format v5.

`sor_driver` removes the volume lane and the pitch-slide lane from otherwise
identical hub plans and requires the rendered audio to change, so a lane
that exists only as metadata cannot satisfy the test.  The sweep also counts
the source bend points: 23 music rows carry bends (for example SoR1 music
`0x83` has 65 points), and SoR1 SFX `0xA0` carries 9.

## 253.5 Verification

`tests/sor_driver.cpp` (target `sor_driver`) checks detection, all three
loaders, music and effect playback, LFO event projection, loop capture and
renderer pitch modulation:

* `sor_driver` — 118/118 checks passed, including the volume- and
  pitch-lane audio-removal checks and the bent piano-roll layout.
* `AKSEQ_SOR_SWEEP=music` — 79/79 rows imported with notes or DAC samples.
* `AKSEQ_SOR_SWEEP=sfx` — 303/303 rows imported with notes or DAC samples.
* `AKSEQ_SOR_LOOP=300` — full-song loop found for the first music row of every
  game: SoR1 59.75–67.22 s, SoR2 59.75–149.35 s, SoR3 0.92–120.03 s.
* `--selftest-songlist-preview` — exit 0; the eight SoR preview cases cover
  SoR1 FM/DAC, SoR2 FM/DAC/PSG and SoR3 FM/DAC/PSG, each starting the original
  driver and producing non-zero audio at the output rate.
* The packaged `dist/8Cetra/8Cetra.exe` (clean commit `3f751962`) opens each
  ROM with its original music listed, its tracks present and its loop region
  shown: SoR1 9 tracks incl. PSG/DAC, SoR2 9 tracks incl. PSG/DAC, SoR3 5 FM
  tracks.  Its full `--selftest-songlist-preview` exits 0 with all eight SoR
  FM/PSG/DAC preview rows passing.  The SoR3 full-song preview reports 304
  bent notes across the song; its track 1 effect rack offers 7 tabs and
  reports 4 active lanes.  The screenshots and the
  packaged-run reports are under `scratch/sor_ref/`.

## 253.6 VGM input parity (2026-12-30)

Explicit `.vgm` imports now follow the same music the SoR ROM drivers play:

* Fast pitch-register writes (the 60 Hz MUCOM software LFO and bend traffic)
  are preserved as source pitch slides inside the held note instead of being
  dropped by the 133 ms slur filter.  The note structure stays the slow-retune
  segmentation.
* YM2612 DAC traffic is rebuilt on the VGM's 44.1 kHz sample grid rather than
  averaging each contiguous burst into one sample rate, so mixed MUCOM DPCM
  rates are not warped.
* `tests/sor_driver.cpp` now renders SoR1 "The Street of Rage" and SoR2
  "Go Straight" from both their VGM and their original ROM driver and checks
  the hub slide lane and 4 s RMS: measured VGM/ROM RMS 0.02323/0.02307 (0.7%)
  and 0.05196/0.05194 (0.04%).
