# 129 — FF4 sound effects as `.spc`, and the pitch-ceiling measurement

**Status: the export exists and the artifacts were delivered (2026-10-22). The pitch ceiling is measured, not
yet fixed.** Follow-up to docs/128 and docs/127.

## 129.1 The request and what was delivered

The user, after the noise-clock fix: *"as a scratch tester are you able to export the detected FF4 sound
effects into a folder and make them all SPC? then we can test them in a hardware accurate emulator"*, then
*"can you export them to `I:\music work\SPC\ff4\sfx`?"*.

Delivered: **126 files** `ff4_sfx_001.spc` … `ff4_sfx_126.spc` (65,920 bytes each, a complete standard `.spc`
snapshot) plus `manifest.tsv` in `I:\music work\SPC\ff4\sfx`. Each file is the decoded effect written into the
app's supplied FF4 reference snapshot (`suppliedSnesExportBase("ff4")`) by `exportSnesSpc`, so it runs the
cartridge's own driver on a hardware-accurate SPC player. All 126 re-import through this project's own FF4
importer with the same track/note counts they were written from; a byte-for-byte SHA-256 comparison of the
copied set against the export is clean (126/126).

**What these files are, and are not.** They are our converted *model* of each effect played by the real FF4
driver - not the game's SFX trigger routine. So:
* a difference between an `.spc` in the emulator and the same effect in 8Cetra is a **player/bank** difference;
* a difference between the `.spc` and the original game's effect is a **decode/model** difference.
That split is the point of the comparison the user wants to do.

One environment note: the app could not create files on the user's `I:`/`F:` volumes ("Work Drive", NTFS,
full user ACL) - a freshly built unsigned native executable is refused by the machine here while PowerShell,
`cmd.exe` and `certutil` write fine (measured with `std::ofstream`, raw `CreateFileW` with every share mode,
and a .NET control). The export was therefore written under `scratch/lead/ff4-sfx-spc/` and copied to the
user's folder with PowerShell; the files are identical either way. The product side of this is not fixed and
is not a drive-permission problem the app can solve from inside.

## 129.2 How to produce them again

The export is a headless CLI mode, no file dialog:

```
akseq-qt.exe --rom "FF4SNES\Final Fantasy IV (Japan).sfc" --snes-effects <folder> --exit-after 3000
```

It decodes every effect through the same driver entry the Effects tab uses, writes
`<driver>_sfx_<NNN>.spc` + `manifest.tsv`, prints one `ok:` line per effect (tracks, notes, writer-dropped
events, re-import result) and a summary; a `FAIL` line makes the run exit 1. The writer drops 2 events per
effect (252 total - the model's song-level echo/anchor events that a one-shot effect has no use for) and every
file still re-imports with its notes.

## 129.3 The pitch ceiling the user suspected is real, and it is localised

The user: *"I think one of the issues with the sound effects not sounding correct is the samples on SNES are
able to go higher pitch but we're clamping pitch at a certain frequency and the notes don't go that high."*

Measured over all 126 FF4 effects (scratch/lead/ff4_sfx_pitch_probe.cpp, decoded through the shipping driver):

* **12 of 126 effects carry notes above key 96**, **144 notes in total**, with models reaching key 102-191.
  The 12, by effect index / title / file:
  | idx | title | file | max key | notes |
  |---:|---|---|---:|---:|
  | 52 | Sound Effect 34 | `ff4_sfx_052.spc` | 191 | 23 |
  | 45 | Sound Effect 2D | `ff4_sfx_045.spc` | 168 | 5 |
  | 57 | Sound Effect 39 | `ff4_sfx_057.spc` | 129 | 18 |
  | 38 | Sound Effect 26 | `ff4_sfx_038.spc` | 121 | 39 |
  | 126 | Sound Effect 7E | `ff4_sfx_126.spc` | 121 | 11 |
  | 98 | Sound Effect 62 | `ff4_sfx_098.spc` | 120 | 120 |
  | 51 | Sound Effect 33 | `ff4_sfx_051.spc` | 116 | 30 |
  | 25 | Sound Effect 19 | `ff4_sfx_025.spc` | 114 | 9 |
  | 107 | Sound Effect 6B | `ff4_sfx_107.spc` | 109 | 36 |
  | 121 | Sound Effect 79 | `ff4_sfx_121.spc` | 106 | 6 |
  | 74 | Sound Effect 4A | `ff4_sfx_074.spc` | 103 | 6 |
  | 122 | Sound Effect 7A | `ff4_sfx_122.spc` | 98 | 8 |
* The clamp is the pitch register: `chip::spu::kPitchUnity = 0x1000`, `kPitchMax = 0x4000`, and
  `AkaoBank::pitchFor` clamps `value >= kPitchMax` to `kPitchMax - 1`. That is **4x** the sample's rate, i.e.
  key = unity + 24 semitones (about key 92 for the four resident rows whose unity key is 68, about key 104 for
  the two whose unity key is 80; the bank's rows are stored at 56000/28000 Hz with the rate folded into
  `unityKey`). Every note past that point plays at 4x instead of the pitch the source asked for. On the S-DSP
  the same 4x ceiling exists (`FLG`/`PITCH` is 14-bit), but the *driver's* base for those notes differs:
  this is what the emulator comparison has to settle.
* For scale: effect 52's model swings from key 14 to 191 - a full-register sweep, so it is a certain
  audible case to compare against the exported SPC.

**Where a fix would go.** The user's own proposal - *"duplicate the samples and decimate the higher notes if
that will help, and bake them into the sequence"* - is the right shape for the model/PSF side if the SPC also
sounds clamped: a sample copy stored at a higher rate (so the same musical pitch needs a smaller register
step) plus the affected notes transposed down and baked into the sequence. For in-app playback the same idea
would need an extra articulation row per duplicate and a player-side choice, which is why the emulator SPC is
the first measurement: it tells us whether the ceiling is ours or the format's. The export test
(`tests/ff4_sfx_spc_export.cpp`, 639 checks) pins effect 52 at key 191 so the extreme case cannot disappear
from the corpus silently.

## 129.4 Tests

`tests/ff4_sfx_spc_export.cpp` (`ff4_sfx_spc_export`, fixture-gated, SKIP=3 without the FF4 ROM): 126/126
effects decode, write a full-size SPC, and re-import with tracks and notes (639 checks, 0 failures). It also
pins the 126-row effect list, the 2 dropped writer events per effect path, and effect 52's key-191 model so
the pitch case above is exercised by the suite rather than by a one-off probe.

## 129.5 STRAIGHT FROM THE ROM (2026-10-22, added after the first delivery)

The first files were produced through the converted model (`exportSnesSpc`), which re-encodes the effect
into FF4 commands from our FF7-shaped sequence. The user heard the difference in Chipsynth SFC and asked
for the effects extracted **straight from the ROM**. The exporter now does that for FF4:
`core/src/codec/snes/ff4_sfx_raw_spc.cpp` reads the effect table (`0x0239CC`) and the command bank
(`0x022258`, copied to ARAM `$B300`), walks each voice stream only far enough to find its own End, writes
the bytes **verbatim** into the supplied snapshot (ARAM `$2100+`) and sets the eight track pointers at
`$2000`. The model export is still what builds the container, the supplied base and the driver's song-start
loader (`SPC700 PC`), so the file is a valid `.spc`; the bytes it executes are the cartridge's.

Measured for effect 108 (Sound Effect 6C): 47 + 34 byte streams, header pointers `$2100`/`$212F`, both
streams and the whole `$1700`-byte bank byte-identical to the ROM (checked in
`tests/ff4_sfx_spc_export.cpp`, 654 checks). This preserves `$DC`, `$D6`, pan fades and the GAIN-mode
envelope the model path cannot represent. It does NOT run the game's `$15AD` effect-start routine (which
also sets driver flags and the EON/NON/PMON shadows); that is the remaining known difference from an
in-game trigger and is stated in the header.

The delivered folder `I:\music work\SPC\ff4\sfx` was overwritten with these raw-stream files (126/126).
## 129.6 The raw streams need a tempo (2026-10-22, after the "1% speed" report)

The first raw-stream files played at a crawl: effect streams carry no tempo command, and through the
song-start loader the driver keeps whatever mid-song tempo state the supplied capture happened to hold. The
model exporter always wrote a tempo event (`$D2 00 00 6F`, FF4's instant tempo set, 120 BPM), which is why
the model files ran at a sane speed and the raw ones did not. The raw patch now prefixes the first stream
with `$D2 00 00 6F` (length 0 = instant set, docs/24 section 2), so the file runs at the same 120 BPM the
model path used instead of an inherited capture artefact. Effect 108's header stream now begins
`D2 00 00 6F F2 00 00 FF ...`; the structural test pins the prefix.

Still not run: the game's `$15AD` effect-start routine (flags and EON/NON/PMON shadows). If a tempo is ever
measured to be wrong for gameplay, the byte is the one to change; it is a single constant in
`ff4_sfx_raw_spc.cpp`.
