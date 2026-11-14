# 187 — N64 reverb data, software channels, and the virtual-channel answer (2026-11-12, late round)

**Status: executed 2026-11-12 (late evening).** The user's three questions, verbatim:

> "Is it possible to update the N64 input drivers so that it gives us data regarding the reverb? right now it
> says reverb delay line - and delay line buffer size - (not very informative). I'm assuming the music
> streams have that data in it?
>
> Also I would like to know why in the open preview modal does it say "playable, 16 hardware channels; AKAO
> N64 MML (AudioSeq)"? Akao should not be used. Also technically the N64 has only 2 hardware output channels
> and everything's software processed so should we update that?
>
> And I would also like to know if the Zelda 64 / Majora's Mask / Mario 64 drivers actually only support 16
> channels or if they support more virtual channels? … how many virtual channels do these drivers actually
> support?"

---

## 187.1 The reverb data: half in the stream, half in the game's tables [C,M,V]

**The song stream carries the SENDS, not the room.** Measured in docs/166 §4.7/§5.2 and docs/165 §7.7:

* SM64: `chan_setreverb v` (0xD4) stores `reverbVol` (0–127), the per-note wet send
  (`internal.h SequenceChannel.reverbVol`, `effects.c:59-82`, `playback.c:743-750`); in sequence 0 the
  distance-dependent value arrives through I/O slot 5.
* OoT/MM: CHAN `reverb` (0xD4, amount 0–127; 715 sites in the OoT music corpus) and `reverbidx` (0xE5,
  the reverb-unit selector; 18 sites). The importer carries the send as the model's
  `0xC2`/`0xC3`/`0xEA` events; `reverbidx` has no model home and is counted (G3b).

**The delay line, feedback, filter and leak are NOT in the sequence** — they are the game's audio-session
tables, selected by game state, which this build already catalogues (`core/include/akseq/play/n64_reverb.h`,
from the decompiled data):

* SM64: `data.c` `gAudioSessionPresets` — 17 usable session presets; each row is
  `{frequency, reverbDownsampleRate, reverbWindowSize, reverbGain, …}`.
* Zelda64: `session_config.c` `sReverbSettings` (13 rows: the shared `DEFAULT_REVERB_SETTINGS` plus 12
  scene-specific second units) and `gAudioSpecs[18]`, which names 1–2 units per scene.

**What the Song Info card shows now** (previously `Delay line configuration —`, `Delay line buffer size —`,
and a one-line sentence):

* **Reverb preset** — the preset the Player is ACTUALLY running, named from the same catalogue the Player
  configures itself from (its tooltip cites the decompiled table and section).
* **Delay line configuration** — the ring length converted to time at the engine rate, with the sample count
  and rate: `96.0 ms (3072 samples @ 32000 Hz)` for the Zelda64 default unit.
* **Delay line buffer size** — the stereo 16-bit ring: `12.0 KiB (3072 frames, stereo 16-bit)`.
* **Processing mode** — the algorithm facts and the song's own stream: e.g.
  `Zelda64 AL aux bus: feedback 0.375 (-8.5 dB/pass); song stream: 12 send change(s), model depth 30..64`.

The preset is the engine's default row because *which scene preset a game selects is game state, not
sequence data*; the card says so by naming the mechanism, not by inventing a scene.

## 187.2 The open-preview note: "16 hardware channels; AKAO N64 MML" [C,M]

Two errors in one sentence:

1. **"AKAO"** — the N64's system is Nintendo's Audioseq interpreter / Music Macro Language. It is not an AKAO
   driver in either series (`core/include/akseq/config/driver.h`: "NOT an AKAO version in either series —
   family None"). The template was `Playable. {channels} hardware channels; AKAO {version}.` and it prepended
   AKAO to the BARE version name. The version name the registry exports already carries its own family —
   `AKAO VERSION_3_2`, `SNES AKAO V3`, `NES 2A03`, `N64 MML (AUDIOSEQ)`, `IMPULSE TRACKER IT2` — so the
   dialog now prints `akaoVersionDisplayName()` and the template has no AKAO prefix.
2. **"16 hardware channels"** — the N64 has **2 hardware output channels** (one stereo pair); its 16 are
   software channels. The user said it exactly: "technically the N64 has only 2 hardware output channels and
   everything's software processed". The registry now has the one authority
   (`driverChannelsAreSoftware` / `driverHardwareOutputChannels`), true for the N64 and Impulse Tracker rows
   (the two software mixers) and false for the console rows (which count hardware voices: SPU 24, S-DSP 8,
   2A03 5).

The modal now reads (screenshot-verified, en and ja catalogued):

> **PLAYABLE. 16 SOFTWARE CHANNELS OVER 2 HARDWARE OUTPUT CHANNELS; N64 MML (AUDIOSEQ).**

The same fact re-words the Song List details tile for those drivers (`SOFTWARE CHANNELS` instead of
`HARDWARE CHANNELS`) through the same registry helper.

## 187.3 How many virtual channels do the three drivers support? [V, decomp]

The "16" is **channels per sequence player**, not the total the engine can address. Measured from the
decompiled engines and their session tables:

| engine | channels/player | layers/channel | virtual lanes/player | sequence players | simultaneous notes (note pool) |
|---|---|---|---|---|---|
| SM64 | 16 (`CHANNELS_MAX`, `internal.h:23`) | 4 (`LAYERS_MAX`) | **64** | 3 (`SEQUENCE_PLAYERS`) | **16** (US audio spec: `data.c:63`, "frequency 32000, 16 notes") |
| OoT | 16 (`SequencePlayer.channels[16]`) | 4 | **64** | 4 (`gAudioSpecs[0].numSequencePlayers`) | **24** (`gAudioSpecs` rows; a few 22/23/28/16) |
| MM | 16 | 4 | **64** | **5** (`gAudioSpecs[21]`, most rows) | **24** (a few 28/22/16) |

So:

* **Virtual streams:** each layer is a monophonic note stream, so a player can address **64 virtual
  lanes**; with 3/4/5 players that is up to 192/256/320 lane scripts across the engine (SM64 additionally
  shares global pools `SEQUENCE_CHANNELS 32` / `SEQUENCE_LAYERS 52` across its players).
* **Sounding voices:** what the hardware can actually sound at once is the **note pool** — 16 notes in SM64,
  24 in OoT/MM (the engine steals by priority when the pool is empty; `notealloc`/`allocnotelist` set the
  policy and pool, and the `gAudioSpecs` digit is the pool size).
* **The layer policy imports every used (channel, layer) as a model track**, up to
  `kMaxModelTracks = 64` — so a 16-channel song with layers legitimately becomes 18–23 tracks, which is what
  the user saw as "Tracks 23 / 16".
* **The N64 WRITER** emits one channel + one layer per model track, so its output ceiling really is 16
  tracks; the registry row's 16 is that writer ceiling (plus the source's per-player channel count), not a
  claim that the source has 16 tracks. The row's comment now says all of this explicitly.
* Playback in this build happened through the PSX model (up to 24 SPU voices) — the 2026-11-12 state, before the
  N64 target got its own renderer (docs/189 §189.18) — so a 64-lane import is written to 64 model tracks and
  mixed by the Player's dynamic allocator — the same "more tracks than voices" situation the IT round
  documented.

The MM 5th sequence player and the 24-note pools are recorded here as the measured answer to "how many
virtual channels do these drivers actually support".

## 187.4 Verification

**Which binary.** Developed against `build-ui\ui\akseq-qt.exe`; the shipped claims below were re-checked on
the repackaged `dist\8Cetra\8Cetra.exe` (the file the user launches) — see the package paragraph.

**Build.** `cmake --build build-ui` exit 0, zero warnings in `ui/` and in this round's core header.

**Tests [M].**

* `driver_registry` — **all checks passed**, including the five new ones: the N64/IT rows answer
  `driverChannelsAreSoftware`; the PS1/S-DSP/2A03 rows do not; the software mixers name
  `driverHardwareOutputChannels == 2` (console rows 0); `akaoVersionDisplayName` for N64/IT/2A03 does not
  start with AKAO while the PS1 generation keeps "AKAO VERSION_1_0".
* `gate_song_info` — **PASS (20 checks)**, including the N64 badge/architecture laws from the previous round.
* `--selftest-n64` — exit 0, `n64 import self-test: PASS`, with three new rendered-readback lines:
  `OoT reverb: the Song Info delay/buffer rows are filled from the engine table [PASS]`,
  `OoT reverb: the processing-mode row names the AL aux bus [PASS]`, and
  `OoT channels: the Tracks tile says software channels [PASS]`. The checks read the RENDERED labels (the
  pane's `summary` carries `n64Reverb`, `n64Delay`, `n64Buffer` and `channelWord`); a build that put the dashes
  back or left the hardware word would fail them.
* `--locale ja --ui-strings` — 344 of 344 resolved PASS (the four new catalogue keys resolve in both
  languages; the modal note and the two Song Info labels are catalogued, not hardcoded).

**What the panes show [M, screenshots `scratch/n64/work/voicegate/rev_final.png`, `songlist.png`].** On the
extracted OoT set, `seq_3.aseq` (23 tracks from 12 channels):

* DSP Reverb card — preset `Zelda64 default reverb`; delay line `96.0 ms (3072 samples @ 32000 Hz)`; buffer
  `12.0 KiB (3072 frames, stereo 16-bit)`; processing mode `zelda64 AL aux bus: feedback 0.375 (-8.5 dB/pass);
  song stream: 23 send change(s), model depth 1296` (the song states one send, so the depth is a single
  value). The preset control's tooltip names the decompiled table (`DEFAULT_REVERB_SETTINGS` +
  `synthesis.c`).
* Tracks tile `23 / 16` with the subtitle **`Software channels allocated`**, and Playback & Loop structure
  row **`Software Polyphony` `23 of 16`** (the console rows keep the hardware words).
* Open preview modal (Song List) — the N64 row's details tile now reads **`SOFTWARE CHANNELS 16 of 16`**, and
  the target-driver note reads **`PLAYABLE. 16 SOFTWARE CHANNELS OVER 2 HARDWARE OUTPUT CHANNELS; N64 MML
  (AUDIOSEQ).`** (no AKAO prefix).

**Package.** `tools/package_dist.ps1 -BuildDir build-ui` exit 0 (rebuilt, deployed, in-package
`--selftest-ui` PASS), deployed [dist/8Cetra](../../dist/8Cetra) `8Cetra.exe` sha256
`6C3D808026E709770C113A739471CC32A9490D495AA1B85A0E97C38174EB7EF2`; zip
`dist\8Cetra-8867e119-win64.zip` sha256
`2A15FC3325EA491143B05B92DCD1F92FEE6965D0BA9A2C4B383FA093DB9ACB3E` (this checkout is shared: the package
builds the working tree at the round's commit, so it also carries the other active sessions' compiling
uncommitted work, as previous rounds' packages did). The DEPLOYED exe re-ran `--selftest-n64` (with
`AKSEQ_LIBRARY_DIR`/`AKSEQ_SETTINGS_FILE` pointed at scratch): exit 0, `n64 import self-test: PASS`, with the
three new PASS lines plus the voice-length line from docs/181 still PASS.

## 187.5 Open (`[?]`)

1. **Scene preset selection** — the engine picks its reverb row from game state (`gAudioSpecs`/session
   presets set by the game when a scene loads). A USF/ROM import cannot know which scene the song played in;
   the card names the default row and the stream's sends, and a future enhancement could let the user pick a
   scene row. Not guessed here.
2. **`reverbidx` sites** stay counted only (G3b): the model has no per-unit selector, and this build runs one
   reverb unit per session.
