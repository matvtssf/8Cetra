# 251 — Sonic family ROM / disc research notes

Status: the ROM/ISO original-driver paths are landed (see `docs/250`); the VGM path
remains an explicit-import/test oracle.  The decomps below are reference material,
not code copied into 8Cetra.

**The source rule (2026-12-27):** a game ROM/ISO is played from its own driver, sequence
bytes, sample tables and sample bytes.  VGM/VGZ is read only when the user explicitly
opens one (or a test uses it as an oracle); it must never define game playback.

## 251.1 The fixture set

`Sonic123Gen/` contains five families:

* `s1/` — Sonic 1 `.md` (524,288 bytes, serial GM 00004049-01): SMPS 68k driver; 19
  music pointers, 49 SFX pointers, 9 PSG envelopes.  The decomp's `s1_music.py` names
  `0x071A9C` as the music index pointer table and `0x78C08` as the first song in this
  dump.  Song header: big-endian voice-table offset at +0, `nfm` +2, `npsg` +3, tempo
  divider +4, tempo +5, then channel entries (4-byte FM/DAC, 6-byte PSG).
* `s2/` — Sonic 2 `.md` (1 MiB, serial GM 00001051-00): SMPS Z80 with a Saxman-compressed
  sound driver; music/SFX banks at `0x0F0000`/`0x0F8000`, SFX pointer list `0x0FEE91`.
  Song data and instruments are Z80-window addresses; the bank list at Z80 `0x11F5`
  selects the 32 KiB bank and compressed/uncompressed pointer slot.  Decomp facts:
  `sonic2_sound_assets.c` (bank switching, Saxman decode, 25-byte voice records, 7 DAC
  samples) and `game/music/sonic2_vgm.c` (the shipped VGM transport's 59.92 Hz tick).
* `s3/` — Sonic 3 `.md` (2 MiB, USA, serial GM MK-1079-00): SMPS Z80 Type 2 / S3K.
  Decomp facts: bank list `0x0E6B48`, music pointer list `0x0E761A`, SFX list
  `0x0E767E`, global instrument data `0x0E77D8`, DAC bank list `0x0E60DC`; the driver
  decompresses from `0x0E6000`.  `s1_music.py` documents the 68k→Z80 conversion
  differences (TL carrier bits from the algorithm, +12 PSG transpose, E5 divider).
* `kc/` — Knuckles' Chaotix `.32x` (3 MiB, JU): SMPS Z80 Type 2 with four PWM drum
  voices.  Bank list `0x076AC0`, music list `0x076AE9`, SFX list `0x076B3B`, PSG list
  `0x076C08`, PWM list `0x058000` (4 big-endian longs per sample: start, length, loop,
  rate), Z80 driver at `0x075B6A`.  The 32X SH-2 PWM player consumes four command
  channels (sample index + L/R volume); VGM logs their mixed 22,020 Hz stereo output
  as a compressed PWM data block plus DAC stream control.
* `scd/` — Sonic CD `.iso` (121,360,384 = 59,258 × 2048-byte sectors).  It is a
  MODE1/2048 data ISO (SEGADISCSYSTEM, ISO9660 `CD001` at sector 16), not a raw
  2352-byte mixed-mode image, so there are no in-ISO CD-DA sectors.  The folder's
  MP3 sides are the likely Red Book sides of the disc; a CUE/BIN or 2352-byte `.bin`
  input needs the same CDA row model.  The VGM captures for Sonic CD declare RF5C164
  (8-channel PCM) only; the Sega CD PSG is that chip in this user's terminology.  The
  ISO's root directory carries nine `SNCBNK*.BIN` SMPS-PCM banks: `1B` Palmtree Panic,
  `3B` Collision Chaos, `4B` Tidal Tempest, `5B` Quartz Quadrant, `6B` Wacky Workbench,
  `7B` Stardust Speedway, `8B` Metallic Madness, `B1` Boss, `B2` Final Boss.

## 251.2 SMPS facts to implement in the ROM reader

SMPS streams use bytes below `0xE0` as note/duration data and `0xE0..0xFF` as
coordination flags.  In the Sonic 1 68k dialect (from the decomp's
`s1_music.py` / `smps-rips/68k/Sonic The Hedgehog`):

* `0x80` starts a rest, `0x81..0xDF` a note; a following byte `<0x80` is its duration
  (several duration bytes may extend it).  Voices are 25 bytes: algorithm/feedback +
  four operator DT/MUL, TL, RS/AR, AM/DR, SR, SL/RR and SSG-EG fields in SMPS order.
* Flag parameter counts in Sonic 1:
  `E0:1,E1:1,E2:1,E3:0,E4:0,E5:1,E6:1,E7:0,E8:1,E9:1,EA:1,EB:1,EC:1,ED:0,EE:0,EF:1,
  F0:4,F1:0,F2:0,F3:1,F4:0,F5:1,F6:2,F7:4,F8:2,F9:0`.
  End flags are `E3,E4,EE,F2,F6`.  `F6`/`F8`/`F7` are relative jumps (the relative
  displacement is measured from the byte before the flag's following word).
* The PSG channel header is 6 bytes; the extra bytes carry the PSG pitch offset and
  noise setting.  PSG volume envelopes live at the game's envelope table; Sonic 1's
  nine envelopes in this dump are at `0x719CC, 0x719E3, 0x719EA, 0x719FB, 0x71A15,
  0x71A06, 0x71A3F, 0x71A5B, 0x71A83`.
* Z80 SMPS in Sonic 2/3/Chaotix uses little-endian Z80 addresses and banked 32 KiB
  windows; flags differ by game (S3K: `E0` pan, `E1` detune, `E2` comm, `E3`/`E4`
  silence/pan-anim, `E5` volume, `E6` FM volume, `E7` hold, `E8` timeout, `E9` LFO,
  `EA` DAC, `EB`/`ED`/`EE`/`EF`/`F0`… as documented by `smps-rips`).  The
  `DefCFlag.txt` files in `smps-rips` are the per-driver opcode ground truth; do not
  reuse Sonic 1's 68k flag lengths for a Z80 family.
* Sonic 2 uses Saxman (LZ77-like) compression for the Z80 driver and songs; Sonic 3
  uses Kosinski/Saxman for banks.  The decomp's `genesis_compression` /
  `sonic2_sound_assets.c` are the decode references.  Nothing in the ROM reader should
  assume fixed `0x8000` offsets until a bank list has been read.

Sound effects in these drivers are ordinary SMPS streams without a voice table: the
SFX pointer list gives the track root(s), and the driver uses its fixed drum/PSG
instrument set.  Scanning SFX therefore needs (a) the pointer count/address from the
per-game table, (b) a note-only SMPS walk (it does not need tempo for a catalog row), and
(c) the same SFX list exposed as catalogue kind Effects so selecting one opens the shared
player.  The unique `SourceSlot` handle can be the ROM address; the catalogue is pure
from ROM bytes.

## 251.3 Disc / streaming rules

CDA and streamed audio are modelled the way GameCube/Wii streams already are: a PCM
bank row plus a note/track or an audio row, not a fake instrument.  A 2352-byte BIN/CUE
track with a Red Book audio sector is read as interleaved 16-bit little-endian stereo
44,100 Hz; the ISO9660 directory is read for 2048-byte sector images.  Sonic CD's data
ISO carries no Red Book sectors, so a CDA entry is only created when a 2352 raw track
or a sidecar Red Book file is actually present.  Sega CD PCM streams are marked
`Streamed`; they are not mislabelled as CDA.  The MP3 sidecars beside the data ISO
are handled as CDA rows (one `kind=Cda` row, one long note); opening the data ISO
alone does not invent CD-DA rows because its 2048-byte sectors contain none.

## 251.4 Open questions measured next

* Exact song pointer tables in this Sonic 1 revision (the list at `0x071A9C` starts
  `0x745DC, 0x78C08`; voice pointers for the first song are at `0x78C08+0x16`).
* Which of Sonic 2's 31 music IDs are compressed at the `0x0F0000`/`0x0F8000` banks
  here, and the matching Saxman input lengths.
* Sonic 3 bank/music list entries and the S3K-specific flag table for the Z80 walk.
* Chaotix `.32x` PWM sample table entries and the ROM-to-SH2 offset stripping.
* ISO9660 file list for any streamed audio files in the Sonic CD data ISO.

These are measurements to make from the supplied ROMs and decomp tables; VGM is the
oracle for note/register output while the ROM reader is built.

## 251.5 Landed first extraction: Sonic 1 sound effects (2026-12-26)

`core/.../genesis/smps68k.h` now recognises the Sonic 1 sound pointer tables and
decodes its 49 SFX (48 ordinary plus the special entry at pointer `0x78C04`).  The
SFX header is not the music header: byte +3 is the **track count**, then each track
has a six-byte record: `[flags][id]`, a big-endian offset at bytes +2..3 (relative
to the SFX start), a signed PSG pitch offset at +4 and a PSG envelope byte at +5.
`id & 0x80` marks PSG; otherwise the track is FM.  The FM voice table pointer is
`sfx_start + (int16)word[0]`; each used voice is the same 25-byte SMPS 68k voice
record as music (`alg/fb`, operator DT/MUL, RS/AR, AM/DR, SR, SL/RR, TL).

Measured scan on `Sonic123Gen/s1/Sonic the Hedgehog.md`: **49/49 streams walk
cleanly**, 440 note events; SFX 1 duration is 26 source ticks.  The test also imports
SFX 5 (two tracks, two rows) through the hub and `GenesisRenderer` (peak 0.339 at
44.1 kHz) — so the scan is not just a count.  A source duration byte is treated as
one 60 Hz driver tick; the importer maps it to four canonical 240 ticks/s AKAO ticks.

Loop commands in this family use per-track 8-slot loop counters: `F7` operand 0 is
the loop id, operand 1 the count, operands 2..3 the big-endian relative jump.  This
was verified against SMPSPlay's `CF_LOOP` implementation and corrects the early
prototype that treated the first two bytes as one count word.

## 251.6 Original Sonic 1 driver, not the static walker, drives playback

The scan above remains useful for the catalogue rows (titles, addresses, counts),
but the app no longer pretends that a static walk is the driver.  A new
`sonic1_driver.cpp` executes the unmodified 68k SMPS driver from the ROM through a
MIT-licensed M68K interpreter (`genesis/m68k/`, from ChaotixRecompiled; its license
text is kept beside the sources).  It maps the ROM, 64 KiB work RAM, the YM2612
latch/data ports (`0xA04000..3`) and the SN76489 (`0xC00011`), returns zero for
hardware busy/status polls, and calls the driver's real entry points:
`StopAllSound` at `0x7259E` then `UpdateMusic` at `0x71B4C` once per 60 Hz frame.
The sound queue byte is written to the driver's own RAM at `0xFFFFF00A`.

Each hardware write gets a 44.1 kHz timestamp and is passed through the existing
VGM register-capture pipeline, producing the normal hub/renderer model.  No VGM
file is involved.  Measured first second (60 updates): 307 YM2612 writes, 41 PSG
writes, 5 tracks, 31 notes, 4 DAC triggers -> 2 true game sample rows.  The lead sequence from the driver is
`4:81 28:77 52:81 76:77 100:83 124:79 ...`, matching the VGM oracle's Green Hill
first notes at the same ticks; the other tracks line up as well.  A full queue-id
sweep executed all 68 IDs (19 music + 49 SFX), with 68 producing notes inside the
1 s window.  The Z80 DAC side is no longer stubbed: the 68k driver's writes to Z80
`$A01FFF` (and the timpani pitch byte `$A000EA`) are captured as DAC triggers, and
the true Kick/Snare/Timpani samples are decoded from the Kosinski-compressed Z80
driver at ROM `0x72E7C` (251.10).  The first second of Green Hill therefore has 5
tracks, 31 notes and 2 DAC rows (Kick 1700 frames @8201 Hz, Snare 3808 @23784).

Wired for `.md` opens: the catalogue now has **19 music rows + 49 SFX rows**; both
tabs preview through the same `previewPlaySong` slot (including the modal's
selected-row and one-shot SFX policy), and accepting a row adopts the
original-driver result.  A suppressed-dialog headless open now loads 12 s of Green
Hill from the driver (6 tracks, tick 0/2880, 10 VU cells).  The Sonic 2 Z80
driver is covered in 251.7, Sonic 3 in 251.8, Chaotix in 251.11 and Sonic CD's
ISO in 251.12.

## 251.7 Sonic 2 original Z80 driver execution

Sonic 2's sound driver is not 68k code: its 68k code uploads a SAX-compressed
Z80 program.  `sonic2_driver.cpp` finds that program at ROM `0xEC04A` (the same
signature the shared Sega Genesis recomp uses), decompresses it to 4872 bytes in
private 8 KiB Z80 RAM, and runs it with the MIT z80 interpreter (also from
ChaotixRecompiled, license beside `z80/`).  The hardware map is the Z80's:
`0x4000..3` YM2612, `0x7F11` PSG, `0x6000..0x60FF` the serial 9-bit bank register
(each write shifts in bit 0 of the byte), and `0x8000..0xFFFF` the banked 68k ROM
window.  The entry at 0 initialises the driver; the real IM1 vector at `0x0038`
is delivered once per 60 Hz frame with full per-frame T-state budgeting (a handler
may take longer than a frame while it starts a song).  Music is queued in the
driver's own `zAbsVar.QueueToPlay` at `0x1B88` using native ids `0x81..0x9F`;
SFX use `0xA0..0xF0`.

Measured 4 s run of id `0x81`: 31,015 YM2612 writes, 323 PSG writes, 9 tracks,
101 notes, 17 DAC triggers mapped to only 2 true game sample rows.  The Z80 DAC
sample bytes are not decoded from YM2612 `0x2A` traffic on this path: the driver's
own `zCurDAC` / `SavedDAC` ids select the game's seven JMan-packed samples and the
17-entry playlist's rate (251.10).  The ROM now
loads through the Sonic 2 catalogue (31 music + 81 SFX rows) with modal preview
through the same `previewPlaySong` path.  Sonic 3 is covered in 251.8, Chaotix in
251.11 and Sonic CD's ISO in 251.12.

## 251.8 Sonic 3's literal Z80 Type 2 driver

Sonic 3's 68k sound init does not use Sonic 2's SAX upload: it copies the
driver's complete Z80 image literally from ROM `0xE6000`, `0x1BFF` bytes, into
Z80 RAM at 0 and writes the zero-filled variable block at `zDataStart=0x1C00`.
`sonic3_driver.cpp` performs that same image load, maps the YM2612 at
`0x4000..3`, PSG at `0x7F11`, the serial nine-bit bank register at
`0x6000..0x60FF`, and the banked ROM window at `0x8000`, runs entry 0, and
delivers the real IM1 vector at `0x0038` once per 60 Hz frame with a full
3,579,545/60 T-state budget.  Native music ids are `0x01..0x32` (50 rows,
queued at `zMusicNumber=0x1C0A`); SFX ids are `0x33..0xDB` (169 rows, filled
into the two SFX queue slots).  Its DAC triggers (`zDACIndex=0x1C30`) are captured
and select the game's banked sample records (251.10).

Measured 2 s of music id 0x01: 120 VBlank updates, 13,761 YM2612 writes, 1,030
PSG writes, 9 tracks, 179 notes, 13 DAC triggers and 4 true DAC rows.  The Sonic 3
`.md` detection (2 MiB image with `F3 F3 ED 56` at `0xE6000`) now opens a picker
with 50 music + 169 SFX rows, previewing through `previewPlaySong` and the
original driver.  A headless app open of the USA cartridge shows nine tracks
(FM 1-5, PSG tone/noise, DAC) under the Genesis YM2612 + PSG target.

## 251.9 Why a Sonic picker row played Final Fantasy 6

The Sonic pickers used `SongListDialog::Mode::Rom`, the same mode as the SNES
catalogue.  With no SNES catalogue loaded, `previewPlaySongImpl` fell through to
its Folder-mode path, which did `folderSongPaths()[row]`.  While the Sonic
picker was open, the session's `songFolder_` was still the previous document's
folder.  After an FF6 SPC session that folder is `FF6SNES`: Sonic's music row 0
opened the first FF6 SPC and auditioned it through the S-DSP snapshot engine.
The `.md` branch was never reached.  That is why FF6 appeared "randomly" even
though FF6 was not currently loaded; the stale folder and catalogue were left
over from the earlier session.

`SongListDialog::setCatalogSongs` now carries the source file path, and its
`catalogDriverId()` distinguishes the Mega Drive catalogue from the SNES one.
The preview resolves a Mega Drive row directly from that dialog source and its
`sourceIndex` before any session-shaped or Folder-mode branch.  Non-SNES
documents loaded through `adoptImportedSong` also clear the prior ROM
catalogue, resident effects and SPC snapshot.  Pinned by the
`--selftest-songlist-preview` case `sonic-after-ff6`: an FF6 SPC session leaves
an SPC folder row behind, and a real Sonic `Mode::Rom` dialog now reports
renderer `Genesis YM2612 + PSG engine (preview)` and PASS; the old Folder
dispatch reported the S-DSP snapshot engine.

## 251.10 True game DAC samples, not YM2612 traffic (Sonic 1/2/3)

The driver register capture no longer turns YM2612 DAC playback writes into samples.
For a game-driver import the YM2612's raw DAC data writes are not converted to clips
(`includeDacStreams=false`); instead the original driver's own DAC-trigger writes are
captured and select complete samples from the game's ROM:

* **Sonic 1.** The 68k driver writes the full id `$81/$82/$83` to Z80 `$A01FFF`; the
  `$88..$8D` timpani variants arrive as a pitch byte at Z80 `$A000EA` followed by
  `$A01FFF=$83`.  The Z80 DAC program is Kosinski-compressed at ROM `0x72E7C`.
  Decompressing it gives the delta table at `0x22` and a three-entry (start,size,pitch)
  sample table at `0xD6`: Kick 850 packed bytes = 1700 frames, Snare 1904 = 3808,
  Timpani 4118 = 8236.  Pitch counter → rate is
  `3579545 / (150.5 + 13*(counter-1))`.  The disassembly's WAV files use the nominal
  sample rates 8250/24000 Hz, but the driver's integer counter (23 for Kick, 1 for
  Snare) actually plays 8201/23784 Hz; the test checks frames and these rates.
  Names Kick/Snare/Timpani are the disassembly labels (`zDAC_Kick` ...), not ROM text.
* **Sonic 2.** `zCurDAC` at Z80 `0x12FF` with bit 7 is the queued trigger; the DAC
  track's `SavedDAC` at `0x1BA5` holds the sequence id `0x81..0x91`.  The decompressed
  driver holds the delta table at `0x1B3`, the seven base-sample (pointer,length)
  pairs at `0x1233 + 4*i` and `zDACMasterPlaylist` at `0x124F` (17 pairs of sample
  index + delay).  Sample bytes are ROM `0xE8000 + (ptr & 0x7FFF)`, JMan-packed,
  decoded to `(accumulator-128)*256`; rate is
  `2*3579545 / (295 + 26*(counter-1))`.  The seven names Kick, Snare, Clap, Scratch,
  Timpani, Tom, Bongo are the Sonic 2 disassembly's developer labels
  (`SndDAC_Kick` ...); they are not stored in the ROM.  4 s Green Hill: 17 triggers,
  rows Kick 1320 @8257 and Tom 3612 @13533.
* **Sonic 3.** Z80 `zDACIndex` writes `0x01..0x44` become ids `0x80+value` (sequence
  ids `81h..C4h`).  ROM `0xE60DC` is the 68-entry bank table; in bank N the per-id
  setup pointer is at `N*0x8000 + 2*(id-0x81)`, giving rate byte, length and sample
  pointer (all within the bank); the delta table is at `0xE6000+0x10EE`.  All 68 ids
  validate and share 47 unique blocks.  Rate is
  `3579545 / (151.5 + 13*(counter-1))`; ids are shown numerically
  (`Sonic 3 DAC 86`), since the ROM stores no names.  2 s id 0x01: 13 triggers,
  4 rows — 86 1438 @18790, 8C 192 @14761, 84 2266 @7512, 8A 704 @8983.

The test asserts the row frames/rates and that no more than the game's sample count is
produced (Sonic 2: 2 rows for 17 triggers; Sonic 3: 4 rows for 13 triggers), so a return
to per-write clips fails.  The VGM comparison of Green Hill's first notes remains only
an oracle for the FM/PSG sequence.

## 251.11 Chaotix: the game's own PWM samples and voice commands

The Z80 driver writes 16-bit commands for four PWM voices into Z80 `0x1BF8`; the word
at `0x1BF7` is a pending flag.  The 68k VBlank routine at ROM `0x7848` copies nine bytes
from `0x1BF7` and clears them (read into D1, write D0=0 back).  The importer reproduces
that read-and-clear every 60 Hz frame; a command seen in a frame is therefore a fresh
strike, and a frame with a zero flag produces no note.  This matters: reading the
mailbox without clearing it repeats the same held note every frame.

The slave SH-2 sample table at ROM `0x58000` has 16-byte big-endian records
(start in the `0x22000000` window, length, loop, step).  Entries 00..15h are used by
the music, with 15h the 64-byte silence; the table ends where the first sample's bytes
begin.  A command's low byte is the sample id and its high byte is L/R volume
(top/bottom nibble, each `(n*2+2)/32`).  The driver rate is the 32X PWM interrupt rate
at the game's cycle 1047 and timer clamped to 2: `SH2Clock/(1047-1)/2 = 11,000 Hz`,
times `min(step,0x800)/0x800`.  Every sample plays at its own table pitch; the table's
lower-rate variants (04-06, 0F-10, 11-12, 13-14 etc.) are separate sample-table
entries, not notes transposed by the importer.

The importer creates one `kind=Pwm` sample row per used table entry (unsigned 8-bit
bytes → `(byte-128)*256` int16, at the computed rate), and four `32X PWM n` sequence
tracks whose notes carry the original sample id and per-voice volume/pan.  In 4 s of id
0x01 the driver gives 16 sequence notes over 3 rows: samples 00 (2168 frames), 01
(3584), 09 (2080), all at 11000 Hz.  The renderer's PWM pool is four stereo voices, so
the 32X VU budget is 6 FM + 4 PSG + 4 PWM = 14 cells.  The old mixed 22,020 Hz L/R
stream is not created on the ROM path (it remains the explicit VGM-import format, where
the mix cannot be un-mixed).

## 251.12 Sonic CD ISO: the banks' original SMPS-PCM driver and UI

The ISO carries nine `SNCBNK*.BIN` files: 1B Palmtree Panic, 3B Collision Chaos, 4B Tidal
Tempest, 5B Quartz Quadrant, 6B Wacky Workbench, 7B Stardust Speedway, 8B Metallic
Madness, B1 Boss, B2 Final Boss.  `sonic_cd_pcm_driver.cpp` loads a bank to sub-CPU
PRGRAM `0x40000`; the 68k driver entry is `0x40010` and runs at the Sega CD sub-CPU
timer rate `12.5 MHz / 384 / 256 / 2 = 63.578 Hz`.  The driver queue is at
`variables+0x0A` (four bytes; `pdrvSndPlay` is the preceding +0x09), and the SFX-mode
byte is `variables+0x0E`.  Correcting those two offsets from the earlier +9/+13 is what
made SFX import work: `trackForChannel` must search the SFX-track table (not the song
table) while the driver updates SFX tracks.

Music is one song per bank at id `0x81`.  Each pair of bank bytes carries its own
`SFXIndex`; the `DriverInfo` record at the end of `GetPointers` points at it and its
`PCMS_START`/`PCMDrvOrigin` fields (`0xB0`, `0x40010`) identify the record.  Each SFX
header has the number of tracks at +3 and the first track's relative data pointer at
+6; the first track byte `0xF2` (Stop) means a blank effect and `0xFE` is the driver's
`TrkCmd_Invalid` ("Unknown" placeholder).  Those rows are omitted.  Every real SFX row
is imported through the bank's own driver: on the supplied disc **9/9 banks import
music and 70/70 real SFX rows import**.  The 1 s Palmtree music test gives 64 timer
updates, 329 RF5C164 writes, 3 full sample rows and 15 notes; the supplied VGM (used
only as an oracle) has the same 15 notes aligned within 2 ticks.

The UI claims a Sonic CD image at the top of `openIsoDisc` (all nine bank names are
probed before the PSX FF7/SNTp scanners), builds a `Mode::Rom` picker with catalog
driver `segacd`, and encodes a row as `(bankIndex<<8)|soundId`: music 0x81 or a real
PCM SFX id.  The modal's music and SFX tabs preview via `previewPlaySong` and the
`segacd` Genesis-family preview engine; the SFX tab uses the common one-shot policy.
`--selftest-songlist-preview` reports `sonic-cd-iso music` (peak 32767) and
`sonic-cd-iso sfx` (peak 24074), both target `segacd`; a headless positional open of
the ISO loads seven tracks under the title "Sonic CD.iso".  Bank/stage titles come from
the game/disassembly names; sample rows are numbered (`Sonic CD PCM nn`), because the
bank stores no names.

## 251.13 Full-song loop capture, meter default and the SN76489 decode (2026-12-27)

**Durations were the UI budget, not the music.**  The Sonic loaders passed 12 s for a
load and 8 s for a preview, and every driver's `maxSeconds > 60` guard reset larger
values to 4 s; the importer then clamped `totalTick` to that budget.  That is why every
track ended at 12 s.  Music imports now use a 300 s detection budget (the drivers' hard
guard is 600 s) and SFX remain at 4 s.

Each driver now exposes its music-track state after every driver frame: data pointer,
playback flag, stack pointer and the loop-counter/call-stack bytes.  The shared
`driver_loop.h` tracker stops at the first repeat of that full state at least 4 s after
the earlier occurrence and records the earlier frame as the loop start.  All tracks
stopping after playback is recognised as a jingle end (with a 0.25 s release tail).
The importer sets the VGM-capture header's loop region from the tracker, so
`Builder::finish` writes real 0xC8/0xCA loop markers into the sequence.  Measured
loops: Sonic 1 GHZ 14.45..91.25 s (76.8 s, two 38.45 s passes); Sonic 2 id 0x81
23.72..65.07 s (41.35 s, the "2P results" track); Sonic 3 id 0x03 (Hydrocity Act 1)
18.95..75.77 s (56.82 s, VGM 57 s); Chaotix id 0x01 (Door Into Summer)
67.33..134.67 s (67.33 s, exactly the VGM loop length); Sonic CD bank 1B
2.03..86.59 s (84.56 s vs VGM 84.23 s).  A pointer-only signature had cut Chaotix into a
false 15 s internal repeat; adding stack/loop state fixed it, at the cost of an extra
identical pass before the loop region in some songs.  The loop length is correct and
the song never ends at the old budget.  `testSonicLoopCaptures` pins all five
(looped, end > 12 s, loop length >= 20 s, loop events and meter present).

**Meter.**  `Builder::finish` now inserts `0xFD TimeSignature {48,4}` and
`0xFE Measure {1,0}` at tick 0 on the first kept track for every Genesis import,
including explicit VGM imports (the drivers have no meter command).  The headless Sonic
CD app open shows 4/4 in the top bar with a 01:26.59 sequence and one loop region; the
Sonic 1 GHZ open shows 4/4, a loop region, and 9 tracks (5 FM, 2 PSG tone, PSG noise,
Kick).

**SN76489 decode and noise tuning.**  The PSG capture's latch interpretation was
wrong: real SN76489 latch bytes are bit 7 = 1, bits 6-5 = channel (0..3), bit 4 =
type (0 frequency/noise control, 1 volume), bits 3-0 = low nibble; non-latched data
bytes carry the high frequency bits.  The old `(value >> 4) & 7` channel mapping made
volume writes (`0x9F/0xBF/0xDF/0xFF`) alter tone periods, made `0xB?` channel-1
volumes set noise control, and made the noise channel start from bogus pitches — the
reported bad PSG noise and high-pitched tones.  The replacement implements the true
latch map.  Noise clocks are now the hardware rates: NF 0..2 = `clock/(512 << NF)`;
NF=3 follows tone 3's `clock/(32*period)` (period 0 → 0x400).  The renderer uses a
phase scale of 8 for the stored coarse NF 0..2 pitch and 1 for NF=3; tone-3 period
writes retune/retrigger an active NF=3 noise note.  `testSn76489RegisterDecode` pins
the latch sequence with keys 69 (tone 0x100), 69 (NF3 following tone 3), 81 (NF0
stored /8 → true 6991 Hz).  The real Green Hill VGM now gives 5 FM + 3 PSG tracks;
short driver captures: Sonic 1 5 tracks/31 notes, Sonic 2 9/101, Sonic 3 9/179,
Chaotix 10/259 (PWM notes still 16 over 3 whole samples), Sonic CD 5/15.

## 251.14 Sonic 1 SFX pitch bends (2026-12-27)

The user report "the slurs are working but ... some pitch bends not working in the
sound effects in Sonic 1" points at the original-driver capture, not the static walker
(the app's SFX rows execute the ROM's own 68k driver).  The driver writes pitch
continuously: `E1` adds a signed 8-bit detune to the frequency register word (FM
fnum/block or PSG period), `E9` adds to the track transpose (cumulative, not an
absolute set), and `F0 ww xx yy zz` installs modulation with wait/speed/delta/steps;
every 60 Hz track update may write a new frequency.  The `s1disasm`
`s1.sounddriver.asm` and `sound/_smps2asm_inc.asm` plus the SMPS-rips
`DefCFlag.txt` were the semantics used here.

The importer's segmented-note writer had a 32-canonical-tick stability filter so
Green Hill's music vibrato would not become thousands of notes.  SFX bends land every
4 ticks (one driver update), so the filter discarded them: the rising-transpose SFX
`0xA8` imported as a single 35.00 note, and only 6 of 49 SFX had any slurred retune.
`GenesisImportOptions::captureFastPitchChanges` (enabled for SFX by the Sonic
1/2/3, Chaotix and Sonic CD driver loaders) keeps each change as a slurred retune.
Measured after the fix: 27 of 49 SFX have slurred retunes (1,223 segments); `0xA8` is
39 notes / 38 slurred, pitches 33.00–105.00, rendered as one attack (`started=1`) with
every continuation retuning the same voice.  `testSonic1SfxPitchBends` in
`tests/genesis_render.cpp` pins this; the music capture path and its slur count are
unchanged.
