# 144 — FFX / PS2-SPU2 support: the implementation record

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Executed plan: docs/122-ps2-spu2-support-plan.md (P0–P5).** P0's research report is
docs/123-ffx-square-ps2-format.md. This document records what the implementation phases landed, the
measured evidence for each, and the named limits that remain. docs/STATE.md carries the one-page round
summary.

Evidence tags follow docs/123: **[M]** measured through the PSF-SPU-Player oracle, **[C]** confirmed in
code/corpus, **[U]** unresolved.

## 144.1 The shape that landed

The user's 2026-10-21 request: a PS2/SPU2 hardware profile (48 voices = 2 cores × 24, 2 MB sample RAM,
48 kHz, two cores), a 64-track model ceiling, bank numbers, more effects where the PS2 driver has them,
the VU meter split for the second 24 channels, and FFX input through the PSF-SPU-Player oracle — plus
the same-day decision change that **PS2 is a real output target** (an FF10 import exports PSF2 via an
`ffx` driver whose driver binary is the user's own `ffx.psf2lib`). All of that landed:

| Item | Where | Evidence |
|---|---|---|
| `HardwareProfile` (PS1/PS2/SFC), 48 voices, 2 cores, 2 MB ARAM, VU view triplet | `core/include/akseq/config/driver.h`; `core/src/play/player.cpp`; `ui/shell.cpp` | `player_dynamic_alloc` 300/300 checks; 48-voice session test (commit `472452a`) |
| 64-track model ceiling (`trackBits` → `uint64_t`) | `core/include/akseq/codec/akao/akao_seq.h` | commits `ce5ca62`, `8323526` |
| Bank numbers (`AkaoBank::id`; FFX = WD id) | `core/include/akseq/play/akao_bank.h`; `core/src/codec/ps2/square_ps2_import.cpp` | commit `5837b3b`; corpus check `bank.id == WD id` 92/92 |
| PS2 chip label + SFC/PSX/PS2 system-mode buttons (8/24/48 VU cells, ARAM limit/label, Player ceiling) | `ui/shell.cpp`, `ui/song_panel.cpp`, `locales/{en,ja}.txt` | commit `cec3e48`; `chip="PS2 SPU2" arch="PlayStation 2"` for an FFX song; screenshotted |
| PS2 sample memory: ARAM pane 2048 KiB, import budget | `ui/aram_pane`, `ui/song_panel.cpp` | screenshot: `470K / 2048K (22%)`, WITHIN BUDGET |
| 48 kHz decision | `config/driver.h` `HardwareProfile::dacRate` comment | "the MIX stays at the session's output rate"; SPU pitch unit is 44100-referenced on both chips, so native-48k mixing was measured to change nothing audible; pinned by `player_dynamic_alloc` |
| PSF2 container (version 0x02, reserved-area filesystem) | `core/src/psf/psf_file.cpp` | commit `ff1fd87`; `psf2_container` suite |
| FFX input: SquarePS2 BGM + WD, `ffx` registry row, open/Song List wiring | `core/src/codec/ps2/square_ps2_import.cpp`; `core/src/driver/builtin_inputs.cpp`; `ui/shell.cpp` | commit `c0bdfed`; 92/92 corpus import |
| `ffx` PSF2 output writer (BGM + WD + container, user-supplied `ffx.psf2lib`) | `core/src/codec/ps2/square_ps2_export.cpp`; `core/src/driver/builtin_outputs.cpp` | commit `bb421c0`; `ffx_export` suite incl. the oracle playing the exported file |
| FFX → ff9 24-voice downsize with a per-song loss ledger and the 448 KiB bank fit | `core/src/play/akao_bank.cpp` (`fitBankToSampleBudget`), `core/src/driver/psf_writer.cpp`; `tests/ffx_hardening.cpp` | this round; §144.5 |
| SPU2 per-core reverb (PCSX2 port, measured register dump) with the per-core wet split | `core/include/akseq/chip/spu2_reverb.h`; `core/src/chip/spu_voice.cpp`; `core/src/play/player.cpp` | commit `17bbfe0` (the unit) + this round (the split); §144.4 |
| P3 effects: sustain pedal and the LFO/vibrato family mapped, the rest classified by measurement | `core/src/codec/ps2/square_ps2_import.cpp`; `tests/ffx_effects.cpp` | this round; §144.4 |
| Performance/memory (P5) | `tests/ffx_hardening.cpp` | this round; §144.6 |

## 144.2 P2 — input: what the loader/decoder guarantees

* **PSF2 container [C]**: `"PSF"` + version `0x02`, reserved size, `N = 0` compressed program, the
  filesystem in the reserved area — u32 count + 48-byte dirents (`name[36]`, `offs`, `uncomp`, `bsize`),
  `uncomp==0 && bsize==0` = subdirectory, every `offs` relative to the FS root, file data =
  `ceil(uncomp/bsize)` u32 zlib-block sizes then blocks. `_lib=ffx.psf2lib` in the tag area; `psf2.ini`
  is the IRX load order (its last line names the music number).
* **BGM [C]**: `"BGM "` header, id at +4, associated WD id at +6 (equals +4 and WD+2 on 92/92 songs),
  track count at +8, PPQN 48 at +0xE, score length at +0x10 (92/92 == computed end); tracks are
  sequential sized blocks at +0x20; events are varlen delta + opcode + operands with the docs/123 §123.3
  width table; every track ends in `0x00`. **All 1105 tracks parse to exact payload boundaries with no
  desync [C].**
* **WD bank [C]**: header, instrument pointer table, 0x20-byte regions (sample offset/loop, ADSR1/2,
  finetune, unity, key-high, attenuation, pan; stereo-pair first/last/raw-byte key-range law), sample
  section = raw SPU-ADPCM streams separated by 16 zero bytes, loop start from the region.
* **Decoder [M/C]**: notes pair into model `Note` events with durations (polyphonic: one open slot per
  key); `0x08` tempo → `0xE8` period; `0x20/0x22/0x24/0x26` → `0xA1/0xA3/0xA8/0xAA`; `0x02/0x03` →
  loop markers; `0x5C/0x5D` → measured-bend-slope `0xA4`/`0xD8` reconstruction; every kept track opens
  with one `0xC2` reverb send; WD regions become `AkaoBank` articulations with `bank.id = WD id`.
* **Corpus exit (P2)**: **92/92 fixtures import**; `tests/ffx_import.cpp` 37/37 at the P2 exit (the
  suite has grown since with the P3 work); 109 Battle renders non-silent through the real Player;
  track counts match BGM+8 (109 Battle = 20, max song 105a Other World = 37, corpus span 2..37).
* **Open/list**: `.minipsf2`/`.psf2` are in the Open filter and folder whitelist; the Song List, the
  preview and the info row route PSF2 chains around `flatten()` (a PSF2 has no PS-X EXE program) through
  `importSquarePs2`; `driver.title.ffx` exists in en+ja; an FFX import targets the `ffx` writer by the
  same-id rule.

## 144.3 P1 — the session profile and its UI

The profile drives voice arrays, ARAM budget, audio-rate handling, the VU strip and the tests; an FFX
import switches the session to PS2 and the SFC/PSX/PS2 buttons switch it by hand. The 48-voice proof: a
30-part test bank sounds on voices 24+ (`tests/player_dynamic_alloc.cpp`, commit `472452a`), and a PS1
session is byte-identical to before by construction (the SPU2 units and the second send bus are only
configured/passed for `useSpu2Reverb` sessions).

Measured surfaces (screenshots looked at, `scratch/lead/shots/`):
`ffx_sequencer.png` — 109 Battle, 20 tracks / 2856 notes, VU 1–24 over 25–48 with PS2 highlighted,
`ARAM PS2 470K / 2048K (23%)`; `ffx_info.png` — P2 SAMPLE MEMORY card `470 KiB / 2048 KiB`, WITHIN
BUDGET, driver `SQUARE PS2 (FFX)`, `chip="PS2 SPU2"`.

## 144.4 P3 — fidelity

1. **Pitch bends [M]** (commit `6f3bb88`, completed by this round): the driver's law
   `value = b0 + (b1<<7) − 0x2000`, applied as `a1 = (value × sensitivity) >> 5`, is carried into the model
   as `0xA4` PitchSlide steps plus the `0xD8` Tuning residual. **The exact law was measured this round: an
   offset is `a1/16` sixteenths, and `0xD8` spans one octave over 128, i.e. 1.5 sixteenths per unit** — the
   first implementation's 0.001888 slope and raw-sixteenth `0xD8` were low ((1024,16) measured 32, old code
   39; 308 Pursuit's worst bend (−8192, sens 24) measured −384, old −373), and the `0x5D` sensitivity change
   now rescales a live bend (4 corpus cases). **docs/123 §123.4/§123.9 item 6's "1493 vs 1625 divergence" is
   CLOSED as a UNIT MIX-UP, not two pitch paths [M]**: raw PITCH at 44.1 kHz = 1493 with no bend and with
   `0x5C (0,64)` before/mid/after a note; 1625 is the oracle's voice table value, which PeOPS2
   `SetPitch()` scales by 48000/44100 (the MCP provider's table is 48 kHz), and this build's 44.1k Player
   value 1625 corresponds to the driver's 1493 at 48k. Corpus: `0x5C/0x5D` left the dropped set; the new
   bend-law checks fail on the pre-fix importer (**47 passed / 10 failed** with HEAD's importer and the
   final tests; **60 / 1** with the importer fixed but the old Player, the failure being the same-frame
   articulation/pan case in item 5).
2. **Reverb send [M]** — the P3 implementation was CORRECTED this round, and the correction is the
   point: FFX **does** have reverb-send commands. 0x60 (940 events in 77 songs) and 0x61 (44 in 18)
   are the per-track send, measured synthetically through the oracle: with no event a voice's
   VMIXEL/VMIXER are 0 (**DRY**); 0x60 sets both sends for subsequent key-ons AND flips a sounding voice
   at the event tick (dry at 0.178 s, wet from tick 24 in the mid-note trace); 0x61 clears them. The
   earlier model (`6f3bb88`: "no reverb opcode, the send is a driver default, one 0xC2 per track at tick
   0") was wrong and over-sent reverb on every track; the importer now maps 0x60 → 0xC2 ReverbOn and
   0x61 → 0xC3 ReverbOff at the event tick (a track with no 0x60 stays dry), and the `ffx` writer maps
   C2/C3 back to 0x60/0x61 so an export keeps the sends. The FFX driver's own room was measured from the
   register dump: **two independent SPU2 units**, one per 24-voice core, each a 14,320-halfword
   (28,640 B) area window at the top of the 2 MB, coefficients byte-identical to the shipped "Studio
   Large" PSX preset, EVOLL/EVOLR = 0x2800. The Player runs a PCSX2 port of `V_Core::DoReverb` for those
   sessions (`core/include/akseq/chip/spu2_reverb.h`), and both the reverb modal and the Song-tab DSP
   card print the measured per-core parameters.
3. **Per-core wet split** (this round; the named follow-up of `17bbfe0`): the chip gained a second,
   optional wet send bus (voices 24..47; gated on the pointer so every PS1 call site is bit-identical),
   the Player runs two units fed by their own core's sends, and the two wets are summed. Evidence:
   oracle per-core VMIXEL/VMIXER masks + EVOLL; app per-core wet energy (final importer, 3 s) —
   109 Battle **4160.2 / 0.0** (its core-1 mask is cleared), 110 Victory! **6675.2 / 1872.8**, 221 at 5 s
   **4417.8 / 753.7** (its core-1 entrance is at 3.79 s, matching the oracle), 412 Darkness
   **3738.9 / 808.4**. 109's whole-song routing A/B was checked against the pre-change baseline at the
   time of the split (identical, because 109 is core-0-only). **Named limit: exact wet-AUDIO parity is not
   measurable with this oracle** — the tracer logs registers/snapshots, not PCM — and the import's "0xC2 on
   every track" approximates the driver's per-voice masks (109's final core-0 mask is 0x0EFFFF, one voice
   off), so the claim is structural per-core parity, not bit-identical wet audio.
4. **Sustain pedal (0x3C), LFO/vibrato family (0x40/0x41/0x47, 0x50), ADSR fields (0x31/0x34/0x35) and
   the remaining effect candidates** — measured and mapped this round: sustain is baked into note
   durations, LFO #1 → `0xB4/0xB5/0xDD/0xB6` vibrato, LFO #2 → `0xBC/0xBD` pan LFO, 0x31/0x34/0x35 →
   `0xAD/0xB1/0xB2`, and the rest classified report-only with the measurement cited. Full laws, corpus
   counts and the mapped/report-only split are in §144.7.
5. **Polyphony and per-note identity**: FFX tracks are polyphonic (the oracle shows many voices ringing
   at once), so the model keeps one open note slot per key (`b2f11bb`), the writer emits one on/off pair
   per Note from the event's own duration (`7382500`), every note carries its own articulation to its own
   close (`ac92a40`, the chord-wrong-notes fix), and per-note velocity is threaded end to end
   (`169bf27`, lane-gated to FFX/IT targets by `5381a4b`). **This round made the per-note identity
   actually AUDIBLE**: the cue list sorted Program before NoteOn, so two same-tick notes on one track both
   resolved to the last `0xA1` (measured: a stereo pair rendered both halves on the right channel,
   `sum|L| = 0`). The Player now carries an additive `Cue::art = -1` filled only when a `0xA1` immediately
   precedes a same-tick Note, and NoteOn uses it when set (the old path is untouched otherwise). Verified
   by `tests/ffx_import.cpp` [10]: one note → two notes / two arts / pans 0 & 127 / different samples, and
   a render with two voices whose L and R channels are both non-silent and distinct; reverting only the
   Player yields exactly that one failure (60/1).
6. **Importer details measured against the oracle**: the `f()` volume/velocity/expression scalar and its
   triple product, the asymmetric pan law (centre = byte 63), the pitch law `4096·2^((key−unity)/12)`
   verified to 1 LSB, the tick law (≈0.956× the nominal 48-PPQN value), per-program sample selection,
   the WD loop field as the sample sustain point (`6e271f8`), and the meter formula (`f119bda`).
7. **Stereo-pair LAYERS are two voices [M] (this round).** One note-on under an instrument whose resolved
   region carries `bStereoRegion` keys TWO voices: KEYON mask 0x3, voice0 = the resolved region's sample
   with VOLL 4863 / VOLR 0, voice1 = the NEXT region's sample with VOLL 0 / VOLR 4863, each with its own
   region pitch (the pair's finetune bytes differ: key 69 → PITCH 3448 vs 3437). The trigger is the
   resolved region's flag, not the region count: 219 Djose Temple has the flag on the first half only and
   still gets two voices; 106 Hurry!!'s pair halves even have different adjusted key ranges and still
   pair. Non-stereo overlapping region chains (109 Battle instr 5, 211 instr 4, 210 instr 5) key ONE
   voice. Corpus: **159 pair-left regions / 44 songs / 5,847 notes ×2**. The importer now emits the second
   note (same tick/key, articulation + 1, per-row pans: 128 = hard L, 0 = hard R, 127 as measured) and the
   Player learned to attach a note's own `0xA1` to its NoteOn cue for SAME-FRAME notes on one track (the
   cue sort put Program before NoteOn, so both halves resolved to the last program — which is also why
   `ac92a40`'s chord-art fix was not audible for same-frame chords until now).

## 144.5 P4 — output

* **`ffx` PSF2 writer (the user's decision)** [C/M]: model → SquarePS2 BGM (the inverse of every P2/P3
  mapping, over the docs/123 opcode table: off-before-on ordering, `0xA1/A3/A8/AA` → `0x20/22/24/26`,
  `0xE8` period → `0x08` BPM, loop markers → `0x02/0x03`, bend reconstruction → `0x5D/0x5C`), model → WD
  bank (one full-range region per articulation, ADSR/unity/finetune through the shared
  `square_ps2_wd_law.h` so encoder and decoder cannot drift), and the PSF2 filesystem/container
  (2 KB-padded members, `psf2.ini`, `_lib=ffx.psf2lib`). **The driver binary is never emitted**: the
  export names the user's own `ffx.psf2lib` resolved beside the source/configured path (the FF8
  data-only precedent), and `canEncode` parses `ffxpatch.irx` out of it.
* **ffx → ff9 downsize (24 lanes) with a loss ledger** [M/C]: `consolidateTracks` merges the source
  lanes onto 24 and the consolidation report is a per-song ledger (kept/merged/dropped notes, control
  writes, program inserts); the write path then trims the bank to the plan's **448 KiB usable sample
  profile** (§144.7) and reports every dropped articulation / re-pointed note. Measured over the 92-song
  corpus through the real `writePsf` + FF9PSF base: **92/92 import, 77 written and parsed, 15 refused by
  name** (their single largest sample alone exceeds 448 KiB — 12 Hymns ~460–500 KiB, 105c 794,336 B,
  902 478,544 B, 903 867,280 B), fit applied to **76**, **0 written collections over 448 KiB**. Totals:
  sample bytes 54,379,584 B → 41,282,736 B; articulations dropped 121 unused / 323 used (by
  least-usage); **2,009 notes re-pointed**, 334 program numbers remapped. Per-song examples: 105a
  37→24 lanes, 3,156 notes kept (303 merged), bank 933,376 → 416,400 B, 54 arts, 125 notes re-pointed;
  110 Victory! bank 502,032 → 451,376 B, renders at 24 voices with 5 polyphony drops; 221 fits its bank
  unchanged (377,264 B); 412 bank 499,568 → 440,640 B. **Before the fit**: 76/92 exceeded the 448 KiB
  profile, 24/92 exceeded even the full 512 KiB ARAM (max 1,003,904 B = 980.4 KiB), and 10/92 wrote PSF1s
  this project could not re-read (its decompressor bound). The test pins all of that shut and names the
  15 refusals rather than writing a file that cannot load.
* Verification: `tests/ffx_export.cpp` round trips ffx → PSF2 → ffx (109 Battle 20 tracks / 2856 notes /
  bank bytes / `0xA4` counts preserved; the bendy 410 Challenge keeps all 20 pitch-slide events) and the
  oracle plays the exported `.minipsf2` (exit 0, non-zero envelopes). The ff9 path re-imports through
  the ff9 reader and renders non-silent at ≤24 voices (105a after fit: 24 tracks / 15,226 notes /
  54 arts, peak 17,148).

## 144.6 P5 — hardening

Performance and memory, measured on this host (x64 MSVC, Release, one build) by
`tests/ffx_hardening.cpp` (795 checks, 0 failed); "realtime" means the render ran faster than the audio
it produced. The host was shared with up to three other agents building, so the wall times vary
(8–26×); the assertions use the plan's >1.0× bar with the host caveat printed:

* densest song **105a Other World** (37 tracks, 3156 notes) on the PS2 profile (48 voices, 2 MB, 48 kHz
  session rate, per-core reverb, polyphonic, dynamic allocation): **10.0 s of audio in 0.52–0.66 s wall =
  15–19× realtime**, peak 14 voices of 48, 0 drops.
* 48-voice synthetic worst case (48 tracks × 1 held note): **10.0 s in 0.90–1.20 s = 8–11× realtime**, all
  48 voices sounding, 0 drops.
* Memory: the densest WD bank is **933,376 B = 911.5 KiB = 44.51 %** of the 2 MB PS2 budget (1,163,776 B
  headroom); the chip's RAM vector is exactly 2 MB; `sizeof(Voice)` = 312 B → 48 voices = 14,976 B of
  voice state; the SPU2 reverb windows are 28,640 B per core. **The two per-core reverb units are
  heap-allocated and exist only for an SPU2 session** (a `std::unique_ptr` member): two units are ~2.2 KB,
  and carrying them inline made every `play::Player` that large — which overflowed the 1 MB thread stack of
  `tests/playback_window.cpp` (dozens of Players in one frame) and showed up as a `STATUS_STACK_OVERFLOW`
  segfault at 0.03 s with no output. Moving the units off the object fixed the test (`playback_window`
  124/124) and is the right accounting: a PS1/SNES/IT song does not pay for rooms it never runs.
* The ff9 target's budget is the PS1's 512 KiB ARAM / 24 lanes; the plan's **448 KiB usable sample
  profile** is `kFf9UsableSampleBudgetBytes`, and the downsize ledger + bank fit are what make the
  psf2→ff9 route honest (76 of 92 FFX banks exceed even 448 KiB and are trimmed; 61 land inside the
  profile, 15 cannot and fail by name).

## 144.7 Measured effect laws and the mapped/report-only split (P3 completion)

Every law below was measured with synthetic BGMs through the PSF-SPU-Player oracle (probe
`scratch/ps2/effects_probe.py`; raw traces `scratch/ps2/effects/`; per-feature statistics
`scratch/ps2/effects/*.json`), then mapped through the model vocabulary the Player already renders.
The mapping is the P3 row's deliverable; the corpus counts are from the 92-song census.

| source | measured law | model representation | corpus |
|---|---|---|---|
| 0x3C sustain pedal | per-track pedal; a note-off while the pedal is down is **deferred** to the pedal-up tick (all held notes released together) or the track-end tick if never raised; pedal-up before note-off releases at note-off; a re-strike while held keys a second voice and both release at pedal-up | note durations baked (note-off ignored while held, extended to the measured release tick) | 524 sites; 1,086 note-offs deferred; **1,480 model notes held**; 102 t1 = 762 notes, 746 in 44 pedal-up groups (key 88 tick0 duration 26→**153**); 212 t12 = 569 notes, 441 in 41 groups |
| 0x40 / 0x47 / 0x41 LFO #1 (pitch vibrato) | peak positive PITCH delta = base·(2^(A/3072)−1) (i.e. **A·0.390625 cents**), A = 2·(depth+1) for depth<128 else 24·((depth&0x7F)+1); the negative half is **halved**; period = **rateByte/62.5 s** exactly (1/2/4/8/16/32/64 → 0.0159/0.0319/0.0640/0.1277/0.2560/0.5111/1.0226 s); the shape table at 0x174C0 is a table of shape **functions** — 0 = sine (512-entry table at 0x16CC0), 1 = triangle, and the corpus uses only those two; 0x47 byte0 = LFO start **delay in ticks** (127 → 127.6 measured), byte1 = depth **fade-in** (~0.256·b1 s at rate 16; docs/123's "two amplitudes" is wrong) | 0xB4 Vibrato(delay ticks, rate code, shape) + 0xB5 VibratoDepth (+0xDD fade) / 0xB6 off; depth inverse = round(2184.533·(2^(cents/1200)−1)), rate code = nearest 243.75/(code·loop) | 17/17/2 sites; worst rendered-rate error **2.5%**; 10 arms named as approximations (5 rate-grid fallbacks to the square form, 2 triangle→sine at the same rate grid, 3 fade-length clamps) |
| 0x50 LFO #2 | **pan/balance LFO**, not volume or pitch: VOLL falls while VOLR rises, PITCH untouched; left swing fraction = depth/64 (8/16/32/64 → 0.143/0.269/0.517/1.0); same rate law; corpus shape 0 sine, shape 4 stepped | 0xBC PanLfo + 0xBD PanLfoDepth (panDepth = clamp(round(128·min(1,depth/64)),0,127)) | 11 sites, **0 approximations** |
| 0x31 / 0x34 / 0x35 ADSR fields | 0x31 = ADSR1 **attack rate** bits 8–14 (measured ADSR1 0x00FF→0x7FFF for byte 0x7F, envx stays 0 = slow attack); 0x34 = ADSR2 **sustain rate** bits 6–12 (0x5FC8→0x4008 for byte 0); 0x35 = ADSR2 **release rate** bits 0–4 (0x5FC8→0x5FC0) — this corrects docs/123's "field A/B" naming | 0xAD AttackRate / 0xB1 SustainRate / 0xB2 ReleaseRate | 13 / 13 / 33 sites, **0 approximations** |
| 0x60 / 0x61 reverb send | no event → VMIXEL/VMIXER = 0 (**DRY**); 0x60 sets the wet send for later key-ons AND flips a sounding voice at the event tick (dry 0.178 s → wet at tick 24 in the mid-note trace); 0x61 clears it | 0xC2 ReverbOn / 0xC3 ReverbOff at the event tick; the blanket tick-0 0xC2 was deleted | 940 / 44 sites in 77 / 18 songs; 968 of 1105 tracks send, **137 dry** |
| report-only (no model representative, no silent drop) | 0x0A tick-inert (re-measured: no ticks alone; beside 0x08 the key-on time is identical for operands 30 and 250); 0x0D inert on single-WD containers (SSA 69632 / pitch 1625 for slots 0/1/15/16/31 and omitted); 0x3E = note-slot pool selector in the shared note-on routine (ctx+0x180 vs +0x300, register-identical A/B — audible only through the source allocator); 0x28/0x29 unread scratch store; 0x7F documented no-op | diagnostics only; the importer's report-only set is asserted exactly `{0x0A, 0x0D, 0x28, 0x29, 0x3E, 0x7F}` | **0 "dropped" diagnostics** for the corpus |

VERIFIED: `tests/ffx_effects.cpp` NEW **53/53**; `ffx_import` **69/69**; `ffx_export` **35/35** (the
bendy round trip restored to 400 vs 400, and C2/C3 ↔ 0x60/0x61 send round trips 109 Battle 19 vs 19,
102 In Zanarkand 2 vs 2 with the on/off split preserved); `ffx_hardening` 795/795; `ctest -R ffx_` 4/4.
Revert evidence: removing the sustain bake leaves 102's key-88 note at 26 ticks instead of 153 and no
pedal-up groups; removing the LFO/ADSR/send mappings fails the corpus totals 17/11/13/13/33 and
940/44; reverting the writer inverse puts `ffx_export` back at 34/1. Named residual: the `ffx` writer
has no BGM encoder yet for 0xB4/0xB5/0xAD/0xB1/0xB2/0xBC/0xBD/0xDD, so a re-imported ffx export loses
those effects — each is named per event in `result.diagnostics` (109 Battle: 4 events, 102: 0). That is
P4 inverse work, recorded in §144.8.

## 144.8 Named limits and residuals

1. **No reverb wet-audio parity claim.** The oracle traces registers/snapshots, not PCM; the per-core
   split is verified structurally on both sides (oracle masks/EVOL vs app per-core wet energy). A
   future round with a PCM-rendering oracle could tighten this.
2. **Loop internals [U].** FFX `0x02` loop count (the special-path varlen read) is still [U]; the import
   carries loop markers (`0xC8/0xCA`), which is what the music needs; FFX never uses `0x04–0x06` frames.
3. **FFX-unused opcode bodies [U]** (docs/123 §123.3 second table): widths measured for the full 128
   opcode space, bodies not read for the opcodes the corpus never emits. Not import-blocking.
4. **~~`0x13E4` pitch-path divergence~~ — CLOSED, it was a unit mix-up, not a divergence.** Raw PITCH
   register at 44.1 kHz is 1493 with no bend and with a zero bend before/mid/after a note; the oracle's
   voice-table 1625 is 1493 × 48000/44100 because the MCP provider's `SetPitch()` scales by the host rate.
   The exact bend law (a1 = (value×sens)>>5, sixteenths = a1/16, `0xD8` at 1.5 sixteenths/unit) is in
   §144.4 item 1 and is pinned by `tests/ffx_import.cpp`'s bend-law checks (which fail on the pre-fix
   importer).
5. **PS2 output is data-only and user-based.** `ffx.psf2lib` is never emitted or committed (D9); an
   export without it is refused by name ("FFX output needs your own ffx.psf2lib").
6. **Downsize losses are named, not hidden.** The ff9 target carries 24 lanes / 448 KiB samples; every
   song that needs lane merging, sample dropping or program re-pointing gets its ledger line in the
   export report (110 Victory!, 221 Ride ze Shoopuf and 412 Darkness are the cross-core cases; the
   at-24 songs are 221/412).
7. **Region resolution for FLAT overlapping chains is a named residual [U].** Stereo pairs are matched
   (the resolved region's `bStereoRegion` flag -> the next region's record), but for instruments whose
   regions overlap without the flag the driver's choice differs from the importer's first-covering
   nearest-key resolve in three measured cases (210 prog5 key20 -> the driver resolves art9, 211 prog4
   key20 -> art19, 106 Hurry!! keys 39-127 -> art8). The music plays the right instrument family; a
   future round can pin the driver's exact search order.
8. **No XA/CD streamed audio, no 2SF-style ARM/IOP code execution** (docs/122 §122.7 non-goals): the
   app decodes data, it does not run the game.
9. **The `ffx` writer has no BGM encoder yet for the P3 effect events** (`0xB4/0xB5/0xAD/0xB1/0xB2/0xBC/
   0xBD/0xDD`). A re-imported ffx export therefore loses those effects — but not silently: each event is
   named in `result.diagnostics` (109 Battle: 4 events; 102 In Zanarkand: 0), and the C2/C3 ↔ 0x60/0x61
   send round trip and the bend round trip are exact. P4 inverse work.
10. **LFO #1 approximations are counted, not hidden**: 10 of the 17 corpus arms carry a named
    approximation (5 rate-grid fallbacks to the square form, 2 triangle→sine at the same rate grid, 3
    fade-length clamps), worst rendered-rate error 2.5%. LFO #2 and the ADSR fields have none.

## 144.9 Verification record

Executed 2026-10-24 ~20:20-20:40 on this tree, re-run on the settled canonical tree (`build-ui`) after the
parallel Snap-pane work landed.

* **Build.** `build-ui` reconfigured from scratch and fully built (1136 targets): **exit 0, zero warnings
  in `ui/`**. The tree's only compiler warnings are pre-existing other rounds' files
  (`core/src/codec/snes/ninspc_rom.cpp` C4189 x3, `tests/sd2_suzuki_export.cpp` C4996,
  `tests/nes_sfx.cpp` C4456). Mid-round the app link was refused with `LNK1104` while one unrelated
  `akseq-qt.exe` instance held the file; per AGENTS.md §7 it was reported rather than killed, and the app
  was verified from a temporary second tree for that window. The instance exited on its own, the canonical
  link then succeeded (20:33:55), the whole tree rebuilt clean, and the temporary tree was deleted — the
  tree ends with one build tree, `build-ui`, one `akseq-qt.exe`.
* **`ctest`: 170/170 passed, 0 failed** (`ctest --test-dir build-ui -j 4`, exit 0). Every `gate_` test
  green. The FFX gates in that run: `ffx_import` 69, `ffx_export` 35, `ffx_effects` 53, `ffx_hardening`
  795, `psf_writer` 25, `spu_reverb` 142. (Mid-round the full tree was 169/170: `playback_window`
  segfaulted with STATUS_STACK_OVERFLOW. Root cause was this round's own commit `ea5ff7d`: two inline
  `Spu2Reverb` units grew every `play::Player` by ~2.2 KB and the test's ~1 MB main frame (dozens of
  Players in one frame) crossed the limit. The units are now heap-allocated only for an SPU2 session;
  `playback_window` 124/124, and the suites that exercise the split were re-run: `spu_reverb` 142/0,
  `ffx_import` 69/0, `ffx_export` 35/0, `ffx_effects` 53/0, `ffx_hardening` 795/0,
  `player_dynamic_alloc` 300/0.)
* **`tools/selftests_all.ps1 -BuildDir build-ui`: 16 run, 0 failed, 0 skipped** (every
  `--selftest-*` flag exits 0, including `--selftest-ui`).
* **`--ui-strings` en and ja: unresolved = 0** (loc_catalog 11585/0; locgen reports 1652 keys, "en and ja
  complete"). The FFX Song tab's headless readback is `chip="PS2 SPU2" arch="PlayStation 2"`.
* **Screenshots looked at** (`scratch/lead/shots/`, gitignored; the last set is from the settled
  `build-ui`/verification binary of the same sources): `final_info2.png` - FFX 109 Battle on the Info
  tab: `SQUARE PS2 (FFX) PS2 SPU2`, PLAYSTATION 2 driver, `ARAM PS2 470K/2048K`, DSP card "Studio Large
  (SPU2 core 0 + core 1)", "14320 halfwords / core", "57280 Bytes (2 x 28640)", "Per-core SPU2 Hardware
  Reverb"; `final_instruments.png` - bank-labelled rows (`000 WD 16 region 0 (instr 0)`, ...);
  `reverb.png` - the dialog lists both measured cores (ESA 0x000FC810 and 0x000C810, 14,320 halfwords
  each); `ffx_seq_final.png` / `final_sequencer.png` - 48 VU cells in two rows (1-24 over 25-48) with the
  PS2 highlighter lit and the ARAM 2048K card.
* **Named disclosure, not this round's**: `--selftest-ui` WITH a song loaded fails its effect-rack pane
  checks ("a blank header bar", the node move and the switch-node gestures), and an FF7 song fails
  identically - it is a pre-existing effect-rack/test mismatch from an earlier round, while the canonical
  no-song `--selftest-ui` gate is PASS.
* **Tree state at the end**: no stray processes of this round's; one other workstream's uncommitted IT
  files were present in the shared working tree and were deliberately left alone.

## 144.10 Reproducing

```text
build-ui\ui\akseq-qt.exe "FFXPS2\109 Battle.minipsf2" --screenshot <png> --exit-after 5000
build-ui\ui\akseq-qt.exe "FFXPS2\109 Battle.minipsf2" --rail 2 --selftest-ui --exit-after 8000
build-ui\tests\ffx_import.exe
build-ui\tests\ffx_export.exe
build-ui\tests\ffx_hardening.exe
build-ui\tests\ffx_effects.exe
```
Oracle: `C:/AI_Work/PSF-SPU-Player` tracer + MCP (§123.10); probes under `scratch/ps2/`.

## 144.11 The song's own reverb room: the driver picks a preset per song (Hall)

**The defect the user heard.** "The reverb on this song should be longer (hall maybe?)" - and they were
right: 102 In Zanarkand does not use the room 109 Battle starts with. Until this section the Player
configured BOTH SPU2 units with the single Studio Large window measured from 109 Battle for every FFX
song, so To Zanarkand played the battle room.

**Measured.** The driver writes the standard PSX preset from `libsd.irx`, scaling every area offset by 4
(Studio Large `mLSAME` 0x0DFB lands as 0x37EC) and sizing the area window from the largest offset:
`span = align16(4 * (maxOffsetUnit + 1))` halfwords, core 0 at `ESA = 0x100000 - span`, core 1 with the
same span at `ESA = 0x10000 - span`. Two presets appear across the 92 fixtures:

| room | type | core 0 window | core 1 window | span | songs |
|---|---|---|---|---|---|
| Studio Large (startup default) | 3 | ESA 0x000FC810 / EEA 0x000FFFFF | ESA 0x0000C810 / EEA 0x0000FFFF | 0x37F0 hw (14,320) | 68 |
| Hall | 4 | ESA 0x000FA910 / EEA 0x000FFFFF | ESA 0x0000A910 / EEA 0x0000FFFF | 0x56F0 hw (22,256) | 24 |

102 In Zanarkand (music id 130) re-writes its whole area with the Hall coefficient set at 0.172 s - after
the driver's startup Studio Large write at 0.116 s and before the first note. The Hall register dump is
in `scratch/ps2/zan/102_4s.jsonl`; the per-song classification script is `scratch/ps2/zan/songs.py`.

**The selection is not in the data.** No BGM header byte, WD header byte, or music-id formula separates
the two groups (checked byte-by-byte over the corpus), and no plain music-id table exists in
`ffxpatch.irx`/`ffx.irx` (the selector is computed in the driver's code). So the 24 Hall music ids are
stored as the measured corpus law in `core/include/akseq/codec/ps2/square_ps2_reverb.h`, and any other
music id keeps the driver's startup default (Studio Large).

**What changed.** `chip/spu2_reverb.h` gained `spu2ReverbConfigForPreset(type, core)`, which reproduces
the two measured windows FIELD FOR FIELD from the standard preset table (asserted by `spu_reverb`); the
FFX import stores the measured preset in `Sequence::reverbType` (it used to hard-code Hall, which the
Player ignored); and `Player` builds its two units from that field, so the room is a property of the song.
The DSP card and the reverb dialog now name the song's room and print its generated window
(Hall: `89,024 Bytes (2 x 44,512)`; Studio Large: `57,280 Bytes (2 x 28,640)`) instead of retyping the
battle room. `--report`, the card text and the unit tests all read the same generated configuration.

**Verification.** `tests/spu_reverb.cpp` now checks the generator against BOTH measured configs (all 35
fields each, core 0 and core 1), the Hall constants from 102's trace, the 24-id table, and Player-level
windows for a Hall song and a Studio Large song: **159/159**. A caveat, named per section 5 of
AGENTS.md: the card/modal text change is verified through those generated values and the code path, not
by a screenshot in this increment.

## 144.12 The Sustain tab, and the pedal as a first-class model event

**The user's ask:** "because FF10 supports Sustain we should probably make a new tab for that (on/off),
especially since MIDI import should support it too" - and, asked whether To Zanarkand actually uses the
pedal, "when I convert it to MIDI with VGMTrans it does." It does: the measured corpus carries 524 pedal
sites, and 102 In Zanarkand alone has 176 (88 down / 88 up on tracks 1-2; the first cycle runs tick
12..153, so the first note's own off at tick 26 is held to 153).

**Why the model needed a new event.** Until now the FFX import BAKED the pedal into note durations (the
P3 law: a note-off under the pedal is deferred to the pedal-up). That reproduced the driver's audio but
threw the information away - the pedal could not be shown, switched, exported back, or fed by MIDI. The
model now carries the pedal itself: opcode `0xFB` (NOT `0x3C`, which is a note byte in the AKAO model,
and not `0xE0`, which the shell's add-effect list already writes for its Volume insert; the FFX writer maps
`0xFB` back to the driver's `0x3C`, and an AKAO encoder must drop it by name because AKAO has no pedal
opcode). Operand 1 = down / 0 = up, category Control,
mnemonic `SustainPedal`, constant + helper in `akao_seq.h`.

**Playback.** `play::Player` carries the pedal as a cue (`CueKind::SustainPedal`, ordered BEFORE the note
kinds so a same-frame pedal change lands before the release). A NoteOff whose frame is under the pedal
does not key the voice off: the voice is moved to the track's held list and released by the pedal-up cue
(or by the ordinary end-of-track release if the pedal is never raised). `PlayerOptions::sustainEnabled`
(default true) and the live `Player::setSustainEnabled(bool)` gate the hold, so the switch changes the
SCHEDULE without rebuilding the Player - after a first attempt that rebuilt the Player from the click slot
was MEASURED to wedge the window (Responding=false, every later MCP call timing out), the live hold
replaced it. `Player::sustainDeferredOffs()` reports how many note-offs the pedal held, which is the
check's observable.

**The tab lives in the EFFECT RACK, with all the other effect tabs** (the user's correction, 2026-10-24:
"why did you think making a sustain tab in the sidebar was what I meant? I wanted the sustain tab in the
EFFECT pane with ALL the other tabs"). The pedal is `EffectKind::Sustain` in `core/edit/effect_lanes`: a
SWITCH page exactly like the Echo/Reverb tab, so the rack's Main page gains a Sustain lane (one point per
model event, ON/OFF step shape) and the tab strip gains **Sustain** beside Volume/Reverb with its own ON/OFF
lane and switch page (pedal diagram, explanation, ON/OFF state) in both locales; "Add Effect" offers
Sustain too, so a track with no pedal can be given one. Verified by screenshot on 102 track 1: Main shows
`Sustain 88 pts` and the tab strip is `Main | Tempo | Markers | Volume | Reverb | Sustain`, and the Sustain
page shows the pedal lane with its ON stretches and OFF gaps. `ffx_effects` asserts the rack row is `inUse`,
the end state equals the model's last event, and the lane has one point per event (60/60).
The switch page's LEFT PANE carries the same **ON / OFF** legend the lanes draw (the user, 2026-10-24:
"ensure you add the on / off labels in the left pane of the effect pane like the others"): the labels
sit against the schematic's right edge, ON above OFF, faint until a node is selected and then highlighting
that node's state; this is generic for every switch page, not special-cased for Sustain. Screenshot:
`scratch/lead/shots/sustain_labels_check.png` (Sustain page, labels present in the left pane).

**The import/export round trip.** The importer emits the event at the source tick and keeps the source's
own note lengths (the measured ledger still counts 524 sites / 1,086 deferred note-offs / 1,480 model
notes); the FFX writer maps `0xFB` back to `0x3C` at the same tick. `ffx_import` 69/69, `ffx_effects`
60/60 (pedal sites, note durations, Player hold ON=44 vs OFF=0 in the first 6 s of 102, the effect rack's
Sustain row/lane), `ffx_export` 35/35 (the pedal bytes survive import -> export -> re-import).

**MIDI.** A MIDI importer landed in a parallel round (docs/143) and currently BAKES CC64 into note
durations, the way the FFX import used to. The Sustain lane is the model path it should feed instead
(CC64 -> the same `0xFB` SustainPedal events at the CC's own tick), after which the Player, the rack page
and the FFX writer work unchanged; switching the MIDI importer over is recorded here as the remaining
follow-up rather than claimed.

## 144.13 The Song List preview was half-stereo: the sandbox Player was missing the source material flags

**The report:** "might want to check FFX import songlist music previewing, all I can hear is the right
channel with reverb."

**The cause, measured.** `MainWindow::previewPlaySong` builds its own sandbox `Player`, and the shared
branch for the non-AKAO sources (`isFf8 || isFf9 || isPsxSony || isPsxSntp || isXg || isNds || isFfx`)
called `applyPreviewOutputTarget` (the TARGET's allocator, voice ceiling and pitch policy) but never set
the two options `Playback::load` derives from the **SOURCE**:

  * `polyphonicTracks` - false for a Square-PS2 import, so the stereo pair's same-tick second note re-keys
    the left half's voice away (PS1 monophonic track behaviour) and only the hard-RIGHT half survives;
  * `useSpu2Reverb` - false, so the PS1 reverb ran instead of the song's own SPU2 room (Hall).

Audibly those two are exactly the report: right channel only, with reverb. A fresh session is ff7, and
the `.minipsf2`/`.psf2` row also had no same-id default target, so an FFX row auditioned through the PS1
target as well (one-to-one allocation, 24-voice profile); the FFX target is its own writer, like the
PSX/SNES families already got.

**The fix.** The FFX preview branch now derives its session options the way the load path does:
`polyphonicTracks = true`, `useSpu2Reverb = true`, the 48-voice PS2 profile, the velocity lane when the
target is ffx/it (the load path's rule), and the session's sustain switch; `.minipsf2`/`.psf2` rows
default their preview target to their own ffx writer through the same same-id rule the `.spc` rows use.

**The check, and its falsification.** `--selftest-songlist-preview` gained an FFX fixture case
(`FFXPS2/102 In Zanarkand.minipsf2`, fixture-gated) and, for it, renders the sandbox and measures BOTH
channels plus the session flags from the Player itself (new `Player::polyphonicTracksEnabled` /
`spu2ReverbActive`, `Playback::debugRenderSandboxChannels` / `debugSandboxSession`). The check was run
BEFORE the fix (material flags temporarily disabled) and failed with the report's own numbers:

      songlist preview ffx: session polyphonic=0 spu2=0 voices=3 L=2650624 R=12357764 (L/R=0.21)
      FAIL: the preview lost the source material flags (polyphonic/SPU2) or one channel

and after it:

      songlist preview ffx: session polyphonic=1 spu2=1 voices=3 L=14643390 R=20931893 (L/R=0.70)
      PASS: the preview keeps the stereo pair and runs the SPU2 rooms

The whole `--selftest-songlist-preview` suite (ff7/ff8/ff9, the non-AKAO PSX sets, DS, the SPC
families, the target-change cases and the ROM previews) stays green, and the peak check for the FFX row
now runs on a preview that is actually stereo. This is the same class of defect as §144.3's "preview
through a different import path": a preview must be the SAME Player the open path builds.

## 144.14 The Instruments tab lists the WD bank as ONE instrument with its regions (the user, 2026-10-24)

The user's report, in their words: *"fix the way these instruments are parsed. We need them parsed properly,
not 20 different regions in the list.. it should be one piano instrument with all samples assigned to it (and
if it's a stereo pair, the samples should be listed in rows hard panned left and right like they should be)."*

**What was wrong was the MODEL the pane was given, not the WD parser.** `102 In Zanarkand` had always been
imported correctly: one WD instrument, ten stereo regions = twenty region records, and the flat
`AkaoBank` carries one articulation per region because the PLAYER needs that (a note sounds one region; the
second half of a stereo pair is the next region's articulation). But the Instruments tab built its model with
`config::modelFromBank`, whose contract was "one instrument per program, one sample each" - FF4-FF7's shape.
Read against FFX it turned one instrument into twenty rows named `WD 130 region N (instr 0)`.

**The fix is a grouping the SOURCE declares, carried to the model.**
`core/include/akseq/config/instrument_layout.h` adds `BankInstrumentLayout` (a name and an ordered list of
`BankRegionLayout`: articulation/sample id, key range, the region's key-on pan in the player's 0..127 units,
and the raw source pan byte). `AkaoBank::instrumentLayout` carries it; the FFX importer fills it during the
SAME region walk that builds the articulations, using the walk's own `keyLow`/`keyHigh`/`voicePan` values, so a
row cannot show a pan the note will not sound. `modelFromBank` gained a layout overload: non-empty layout ->
ONE `Instrument` per source instrument, its 20 regions on `Instrument::regions`, all 20 samples on
`Instrument::samples`; empty layout -> the exact old 1:1 model from the same code path, which is what every PSF
bank and every cartridge build still gets. The instrument is honestly named `WD 130 instrument 0` because the
WD format carries no program names (it does not invent "Piano").

**What the user sees on 102 now** (screenshot `scratch/lead/shots/instruments_grouped2.png`, taken from the
same objects as the packaged build): the Instruments tab reads `INSTRUMENTS (1)` with the row
`000 WD 130 instrument 0`; its detail page shows the KEY MAP REGIONS table with 20 rows and the PAN column
alternating `0` / `127` - hard LEFT / hard RIGHT for the ten stereo pairs - with sample 000..019, ascending key
ranges (0-36, 0-36, 37-42, 37-42, ...) and the envelope preview `R1 SAMPLE 0 KEYS 0-36`. The Samples tab is
still the 20 samples it always was.

**Playback, export and every other format are untouched:** the Player resolves programs through
`articulations`/`programMap` as before; `instrumentLayout` is a description for the interface and the model
builder only. The FF7 `instruments.json` catalogue is deliberately NOT applied over a bank that declares its own
instruments (it would re-add 127 invented rows and rename the piano with FF7's "Sine Wave Mid" - measured), so
the pane shows the source document's own records.

**Verification.** `ffx_import` 90/90 (including the new grouping assertions on the corpus), `instrument_model`
400 checks including the grouped-model and empty-layout-equivalence cases, `instrument_standard` 330,
`ffx_hardening` 795/795; FF7's 93-articulation model shape asserted unchanged. The screenshot was looked at, not
just the tests.

