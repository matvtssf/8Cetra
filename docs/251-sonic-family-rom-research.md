# 251 — Sonic family ROM / disc research notes

Status: research notes for the ROM and Sega CD ISO increments; the VGM path is the
first landed input (see `docs/250`).  The decomps below are reference material, not
code copied into 8Cetra.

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
  (8-channel PCM) only; the Sega CD PSG is that chip in this user's terminology.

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
writes, 4 tracks, 27 notes.  The lead sequence from the driver is
`4:81 28:77 52:81 76:77 100:83 124:79 ...`, matching the VGM oracle's Green Hill
first notes at the same ticks; the other tracks line up as well.  A full queue-id
sweep executed all 68 IDs (19 music + 49 SFX), with 65 producing notes inside the
1 s window.  The Z80 DAC side is still stubbed: the current Sonic 1 original-driver
path plays the driver's FM/PSG sequencer, not the Z80 per-sample DAC code.

Wired for `.md` opens: the catalogue now has **19 music rows + 49 SFX rows**; both
tabs preview through the same `previewPlaySong` slot (including the modal's
selected-row and one-shot SFX policy), and accepting a row adopts the
original-driver result.  A suppressed-dialog headless open now loads 12 s of Green
Hill from the driver (6 tracks, tick 0/2880, 10 VU cells).  The Sonic 2 Z80
driver is covered in 251.7 and Sonic 3 in 251.8; Chaotix and Sonic CD driver
paths are still open.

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

Measured 4 s run of id `0x81`: 31,015 YM2612 writes, 323 PSG writes, 8 tracks,
271 notes.  The 12 s headless UI open shows eight tracks (FM 1-5, PSG tone/noise,
DAC).  The Z80 DAC sample code is not executed/rendered yet, so the DAC track is
present in the capture only as written-sample/dispatch traffic.  The ROM now
loads through the Sonic 2 catalogue (31 music + 81 SFX rows) with modal preview
through the same `previewPlaySong` path.  Sonic 3 is covered in 251.8; Chaotix
and Sonic CD are still open.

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
into the two SFX queue slots).  The Z80 DAC part of the driver is still not
executed/rendered, as with Sonic 1 and 2.

Measured 2 s of music id 0x01: 120 VBlank updates, 13,761 YM2612 writes, 1,030
PSG writes, 9 tracks, 390 note events and 89 instrument rows.  The Sonic 3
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
