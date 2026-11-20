# 77 — Every sound command, every driver: the cross-driver effects matrix

**Purpose.** One place that answers "does driver X have effect Y, and what is its byte?". The project's
effects knowledge is spread over per-game references (`docs/24`, `docs/44`, `docs/49`, `docs/50`,
`docs/63`, `docs/71`, `docs/36`–`docs/38`); this document is the cross-driver view, and every cell is
traced to the line it came from.

**Drivers covered** (nine columns): NES — Final Fantasy 1, 2, 3; SNES — FF4 (AKAO v1), FF5 (AKAO v3),
FF6 (AKAO v4); PS1 — FF7 (`VERSION_1_0`), FF8 (`VERSION_3_1`), FF9 (`VERSION_3_2`).

**How to read a cell.** `opcode: operands — meaning (count)`. The opcode is `$NN` for the NES/SNES
drivers and `0xNN` (or `FE NN`) for the PS1 ones. `count` is the measured occurrence count in that
driver's retail corpus, present only where the corpus was counted. `-` means the driver has no such
command; `?` means the documents leave it open and the cell says what would settle it. Nothing is
guessed: where a driver's vocabulary was read from a disassembly rather than measured, the cell is
marked with the letter tag below.

| Tag | Meaning |
|---|---|
| **[M]** | measured over the retail corpus (counts quoted) |
| **[D]** | driver reading — the disassembly/doc of the driver's own code |
| **[C]** | this repository's code (the decoder/encoder as shipped) |
| **[U]** | unverified, named |

The corpora behind the counts: FF8 = 86 documents / 1,399 tracks / 198,564 events (`docs/63`); FF9 =
108 documents / 1,696 tracks (`docs/71` §6); FF7/FF4/FF5/FF6/FF1–3 = the counts in their reference
documents — where a count is absent the vocabulary is still attested, only not censused.

---

## 1. The matrix

Rows are musical purposes, not opcodes; one opcode can appear in several rows (e.g. `$F5` echo volume and
echo fade are different commands in different drivers). Operand counts are in parentheses where the
reference documents state them. `—` = the driver has no such command (a genuine absence, not "unknown").
`?` = attested/present but its exact opcode or semantics is not established by the cited source.

| Effect | FF1 (NES) | FF2 (NES) | FF3 (NES) | FF4 (SNES v1) | FF5 (SNES v3) | FF6 (SNES v4) | FF7 (PS1 v1_0) | FF8 (PS1 v3_1) | FF9 (PS1 v3_2) |
|---|---|---|---|---|---|---|---|---|---|
| Note (pitch + length) | `$00–$BF` high nibble pitch, low nibble length index | `$00–$BF` (pitch `k`, length `L`) | `$00–$BF` (or noise key / kick on the special channels) | `$00–$B3`: index = `op/15` pitch, `op%15` duration (15-duration ladder) | `$00–$B3`: same split, **different duration ladder** (non-monotone) | `$00–$A7`: index = `op/14`, duration `op%14` (14-duration ladder) | `$00–$83`: pitch `op/11`, duration `op%11` | same as FF7 (`$00–$83`) | same as FF7 |
| Tie | — (engine has neither) | `$D0–$DF` (`$dL`) | `$D0–$DF` (`$dL`) | index 13 (`$C3`–`$D1`) [D] | index 12 (`$B4`–`$C2`) *(label ? — inverse of FF4, docs/44 §3.2)* | `$A8–$B5` (index 12) | `$84–$8E` | `$84–$8E` + `$FC` explicit | same as FF8 |
| Rest | `$C0–$CF` — **squares don't silence** (sustain) | `$C0–$CF` (`$cL`) | `$C0–$CF` (`$cL`) | index 12 (`$B4`–`$C2`) [D] | index 13 (`$C3`–`$D1`) *(label ?)* | `$B6–$C3` (index 13) | `$8F–$99` | `$8F–$99` + `$FD` explicit | same as FF8 |
| Explicit-length note (length as its own operand) | — | — | — | — | — | — | — | `$F0–$FB` + 1-byte ticks | same |
| Override next note's length | — (length is in the note byte) | — | — | — | — | — | `$A2` (1) | `$A2` (1) | `$A2` |
| Fixed length delta | — | — | — | — | — | — | `$DC` (1, s8) | `$DC` | `$DC` |
| Track/channel volume | — (envelope pattern only) | `$E1–$EF` fixed level 1–15 | `$E1–$EE` level 2–15 | `$DC` volume-envelope preset (1); `$F2` volume fade (3) | `$D2` immediate volume (1); `$D3` volume fade (2) | `$C4` volume (1); `$C5` volume fade (2) | `$A3` master volume (1), `$A8` expression (1), `$A9` slide (2) | same as FF7 (`$A3`, `$A8` 29,383×, `$A9`) | same as FF8 |
| Song-wide master volume | — | — | — | — (no command) | `$F8` (1; chip-global, **0 sites** in the corpus) | `$F4` MasterVolume (1); `$FB` IgnoreMasterVolume (0) | — (the driver's volume is per channel) | — | — |
| Pan | — (2A03 has no pan) | — | — | `$F3` pan / pan fade (3; length 0 sets pan) | `$D4` pan (1) | `$C6` pan (1) | `$AA` pan (1; 64 = centre) | same (1,551 static) | same (2,457 [M]) |
| Pan fade / pan LFO | — | — | — | `$D9` PanLfoOnWithDelay (3) + `$E9` off; `$F3` pan fade | `$DB` pan LFO (2: rate, depth) + `$DC` off, **no delay**; `$D5` pan fade (2) | `$CD` pan slide (2) + `$CE` off, **no pan LFO**; `$C7` pan fade (2) | `$AB` pan slide (2); `$BC`/`$BD`/`$BE` pan LFO + depth + off | same as FF7 | same |
| Octave absolute / up / down | `$D8–$DB` select (4 octaves); `$DC–$DF` **bugged** select | `$F0–$F5` absolute 0–5 | `$EF–$F4` absolute 0–5 | `$DA` absolute (1); `$E1` up, `$E2` down (0) | `$E4` absolute; `$E5` up, `$E6` down | `$D6` absolute (1); `$D7` up, `$D8` down | `$A5` absolute (1), `$A6`/`$A7` up/down | same | same |
| Transpose | — (relative only via octave) | — | — | — (per-instrument only) | `$E7` absolute (1), `$E8` relative (1) | `$D9` absolute (1), `$DA` relative (1) | `$C0` absolute (s8), `$C1` relative (s8) | same | same |
| Fine tuning / detune | — | — | — | — (per-sample table at ARAM `$FF00`, uninterpreted) | `$E9` (1) — dropped by the converter | `$DB` (1) | `$D8`/`$D9` (1): playback multiplier `amount/128`, **not cents** | same opcode; tuning byte → pitch multiplier (213 static) | same |
| Pitch slide / portamento | — | via **pitch envelope** (a one-way ramp; 2 events, SFX only, docs/56) | `$F8` **hardware sweep** (`$4001`/`$4005`), plus pitch envelopes | `$D6` PitchSlideOn (3: delay, length, semitones), `$E6` off | `$D6` pitch slide (2: duration, interval), **one command per note**, length+1 ticks | `$C8` pitch slide (2: length, semitones) | `$A4` (2: len, s8); `$DA`/`$DB` portamento on/off | same as FF7 | same |
| Vibrato (delay/rate/depth) | — | via **pitch envelope** (`$F6` operand 5: pitch-env address) | via **pitch envelope by index** (`$F5`–`$F7` operand `p`) | `$D8` VibratoOn (3) | `$D7` vibrato on (3: delay, rate, depth); `$D8` off | `$C9` VibratoOn (3: delay, depth, rate — **roles swapped vs FF4/FF5**); `$CA` off | `$B4` (2: delay, rate, form 0–15), `$B5` depth, `$B6` off | same | same |
| Tremolo | via **volume envelope** zigzag patterns `$EC`–`$EF` (±4 of 15 steps) | via volume envelope | via volume envelope | `$D7` TremoloOn (3); `$E7` off | `$D9` tremolo on (3); `$DA` off | `$CB` TremoloOn (3); `$CC` off | `$B8` (2: delay, rate, form), `$B9` depth, `$BA` off | same (5 events, 1 song) | same |
| Tremolo/vibrato **depth slides** | — | — | — | — | — | — | `$DD`/`$DE`/`$DF` (2: len, depth) | same (0 uses) | same |
| Pitch modulation (FM) on/off | — | — | — | `$EE` on / `$EF` off | `$E0` on / `$E1` off | `$D2` on / `$D3` off | `$C6`/`$C7`; delayed variants `$D2`/`$D3` | same (0 uses) | same |
| Pitch→volume / rate side-chains | — | — | — | — | — | — | `$D4`/`$D5` rate side-chain; `$D6`/`$D7` pitch→volume | same (0 uses) | same |
| Noise period / noise enable | — (noise not in the music engine) | — (noise not in the music engine) | noise channel: note opcode indexes the `$400E` period table; `$F9`/`$FA` presets (hi-hat, snare); kick via `$4011` DAC | `$DF` NoiseFreq (1); `$EC` on, `$ED` off | `$DD` clock (1); `$DE` on, `$DF` off | `$CF` NoiseFreq (1); `$D0` on, `$D1` off | `$AC` clock (1); `$C4`/`$C5` on/off; `$CE`/`$CF` delayed | same (0 uses) | same |
| ADSR: attack/decay/sustain/release | — (hardware envelope only) | — | — | — **no ADSR command**: ADSR1/2 are fixed per instrument, volume comes from GAIN + the `$DC` level program (docs/27) | `$EB` attack, `$EC` decay+sustain, `$ED` sustain rate, `$EE` release, `$EF` reset | `$DD` AR, `$DE` DR, `$DF` SR, `$E0` SL; `$E1` default (label conflict on `$DF`/`$E0`, §6) | `$AD`/`$AE`/`$AF`/`$B0`/`$B1`/`$B2` + modes `$B7`/`$BB`/`$BF`, reset `$B3` | same (inherited) | same |
| Volume envelope (software level program) | `$E0–$EF` pattern select, `$F8` speed (16 patterns) | `$F6` volume-envelope address (5-byte cmd) | volume envelope **by index** in `$F5`–`$F7` | `$DC` envelope preset index (1) | ? | envelope comes from the instrument (SRCN load `$DC`); per-track ADSR only | — | — | — |
| Duty / pulse width | — (fixed: 25 % / 12.5 % per square) | `$F6` ctrl `dd` field (12.5/25/50/75 %) | `$F5`/`$F6`/`$F7` duty 12.5/25/50 % (no 75 %) | — | — | — | — | — | — |
| Echo / reverb send on-off (per track) | — | — | — | `$EA` EchoOn / `$EB` EchoOff (per channel, `docs/31`) | `$E2` EchoOn / `$E3` EchoOff (per track bit in a 16-bit bitmap) | `$D4` EchoOn / `$D5` EchoOff (per group) | `$C2` reverb on / `$C3` off (per channel) | same (1,278 on / 6 off) | same (1,456 on) |
| Echo/reverb volume | — | — | — | `$D4` EchoVolume (1) | `$F5` EchoVolume (1; driver halves it), `$F6` fade (2) | `$F2` EchoVolume (1) | reverb **depth** `$EA` (u16) / slide `$EB` | `FE 02` ReverbDepth / `FE 03` fade | same (`FE 02` 130×) |
| Echo feedback / FIR filter | — | — | — | `$D5` EchoFeedbackFIR (2) | `$F7` EchoFeedbackFIR (2; FIR index masked 0–3) | `$F7` EchoFeedbackFade (2), `$F8` EchoFirFade (2) | — (the SPU preset is chosen by the container) | — | — |
| Tempo | six fixed length tables, no BPM value | `$E0` tempo = t×2 BPM (1) | `$E0` tempo = t BPM (1) | `$D2` TempoFade (3: u16 length, tempo; length 0 = set tempo) | `$F3` tempo (1), `$F4` tempo fade (2) | `$F0` tempo (1), `$F1` tempo fade (2) | `$E8` tempo u16, `$E9` tempo slide; BPM = tempo/214.998204 | `FE 00` tempo, `FE 01` fade; BPM = tempo/218.453333 | same (`FE 00` 258×) |
| Time signature | — | — | — | — | — | — | `$FD` (2) | `FE 15` (3) | `FE 15` (230×) |
| Measure / bar marker | — | — | — | — | — | — | `$FE` measure u16 | `FE 16` | `FE 16` (280×) |
| Loop start / end / count | `$D1–$D7` counted (body plays n+1), `$D0` infinite | `$F7`/`$F8–$FB` begin (`n`-level), `$FC` end | `$FB` begin (nested 2 levels), `$FC` end | `$E0` loop start (1), `$F0` loop end | `$F0` loop start (1), `$F1` loop end | `$E2` loop start (1), `$E3` loop end | `$C8`/`$C9`/`$CA` | `$C8`/`$C9`/`$CA`; `FE 08`/`FE 09` branch/break | same (5,345 loops) |
| Loop break (early exit) | — (loop counter per channel only) | `$FD` odd break | `$FD` odd break | `$F5` loop break (3) | `$F9` loop break | `$F5` loop break (3: count, u16 dest) | `$F1` break on Nth repeat | `FE 09` | same |
| Unconditional jump / goto | `$D0` infinite loop only | `$FE` goto (2) | `$FE` goto (2) | `$F4` Goto (2) | `$FA` goto | `$F6` Goto (2) | `$EE` jump (s16) | `FE 06` (1,253× in FF8) | `FE 06` (1,588×) |
| Conditional / CPU-controlled jump | — | — | — | `$F6` CPU-controlled jump (0 operands, unknown; walk falls through) | `$FB` (2) — CPU-controlled jump | `$FC` CpuControlledJump (2); `$E9`/`$EA` SFX jumps | `$EF` cond jump (cond + s16); `$F0`/`$F1` Nth-repeat | `FE 07` (CPU conditional) | `FE 07` (34×; consumed, not branched) |
| Pattern / subroutine call | — | — | — | — | — | — | — | `FE 0E`/`FE 0F` (`FC_0E`/`FC_0F`, unidentified in V3_1) | **`FE 0E` PATTERN / `FE 0F` END_PATTERN** (V3_2; 0 uses) |
| Drum mode / percussion | — (noise channel absent) | — (noise channel absent) | noise channel with `$F9`/`$FA` presets; kick triggers a DAC note | — (fixed percussion instruments via `$DB`) | — (no drum mode; percussion is ordinary instruments) | — (no drum table; the program is the sample) | `$EC` drum on (s16 map), `$ED` off | `FE 04`/`FE 05` (drum kit outside the sequence) | same (`FE 04` 285×) |
| Program change (instrument select) | — (fixed voice) | — (fixed voices) | — (fixed voices) | `$DB` (1): `0x40+n` instrument slot | `$EA` (1): **is the sample-directory slot** | `$DC` (1): loads SRCN + tuning + ADSR | `$A1` (1) instrument/articulation 0–127 | `$A1` (art id) and `FE 14` (bank slot) | same (`FE 14` **1,804×**) |
| Program change without attack | — | — | — | — | — | — | `$F2` (1) — start at loop point | `FE 0A` (0 uses) | same |
| Slur / legato | — | — (a tie is the only join) | — (a tie is the only join) | — (V1 has no slur command) | — (no slur opcode; the index-12 held note suppresses KOFF) | `$E4` SlurOn (real), `$E5` SlurOff (**stub**); `$E6`/`$E7` legato on/off (**stubs**) | `$CC`/`$CD` legato on/off; `$D0`/`$D1` full-length note | `$CC` SlurOn (**real**), `$CD` no-op; `$D0`/`$D1` no-ops | same |
| Key-off / held-note control | — | — | — | sounding span = note length − 2 ticks; release shape from GAIN `$DD` | KOFF suppressed when the next byte is the index-12 class (`$B4–$C2`) | held-note bit set by the tie class `$A8–$B5` | `$CC`/`$CD`, `$D0`/`$D1` (as above) | same as FF7 | same |
| Reserved-voice allocation | — | — | — | — | — | — | — (VGMTrans vocabulary only; no FF7 opcode assigned — [U]) | `FE 10`/`FE 11`, `FE 1D`/`FE 1E` | same (`FE 10` 10×, `FE 1D` 22×, `FE 1E` 2×) |
| Volume fade / per-note fade | — | via envelope | via envelope | `$F2` VolumeFade (3); pan fade `$F3` | `$D3` volume fade, `$D5` pan fade, `$F6` echo volume fade | `$C5` volume fade, `$C7` pan fade, `$F1` tempo fade, `$F7`/`$F8` echo fades | `$A9` volume slide, `$AB` pan slide, `$E9` tempo slide, `$EB` reverb slide | `FE 01`/`FE 03`/`FE 12`/`FE 19` | same (all 0 uses except `FE 12`/`FE 19`, which are also unused in the corpus) |
| End of track / song | `$FF` — **all channels** (song end) | `$FF` — first channel to reach ends everything | `$FF` — this channel only | `$F1` End, `$F7–$FF` duplicate ends | `$F2` End (and `$FC`–`$FF` duplicates) | `$EB–$EF`, `$FD–$FF` (duplicates) | `$A0` | `$A0`, `$FF` | `$A0`, `$FF` (102 tracks at `$A0` [M]) |
| Track polyphony / chords / arpeggio | — monophonic per channel; no chord/arp opcode | — monophonic per channel; no chord/arp opcode | — monophonic per channel; no chord/arp opcode | — monophonic per track (8 voices); no chord/arp opcode | — monophonic per track (8 voices); no chord/arp opcode | — monophonic per track (8 voices); no chord/arp opcode | — monophonic per track (1:1 up to 24 static voices + release alternation); no chord/arp opcode | — monophonic per track (up to 32 tracks dynamically over 24 SPU voices); no chord/arp opcode | — monophonic per track (up to 32 tracks dynamically over 24 SPU voices + reserved cursor); no chord/arp opcode |


## 2. PS1 opcode appendix — the byte-level map that the converter speaks

The three PS1 drivers share the FF7 skeleton. This appendix is the authoritative per-opcode comparison;
the "effect" rows of §1 are the same information grouped by musical purpose.

| Opcode | FF7 (`VERSION_1_0`) | FF8 (`VERSION_3_1`) | FF9 (`VERSION_3_2`) |
|---|---|---|---|
| `0xA0` | End (1) | End (1); 625 static | End (1); 102 tracks end here [M] |
| `0xA1` | Program/instrument 0–127 (2) | ProgramChange, operand = **art id**, bypasses the 16-slot bank (2); 465 | same as FF8 (2); 28 [M] |
| `0xA2` | Next note length (2) | same (2); 229 | same |
| `0xA3` | Channel master volume (2) | Volume (2); 1,720 | same (2); 19,145 [M] |
| `0xA4` | Pitch slide: len, s8 semitones (3) | same (3); 12 | same |
| `0xA5` | Octave absolute 0–15 (2) | same (2); 3,674 | same (2); 4,682 [M] |
| `0xA6` | Octave up (1) | same (1); 5,406 | same (1); 8,487 [M] |
| `0xA7` | Octave down (1) | same (1); 5,275 | same (1); 8,379 [M] |
| `0xA8` | Expression/channel volume (2) | same (2); 29,383 | same (2); 38,830 [M] |
| `0xA9` | Volume slide: len, target (3) | ExpressionFade (3); 1,104 | same |
| `0xAA` | Pan 0–127, 64 centre (2) | same (2); 1,551 | same (2); 2,457 [M] |
| `0xAB` | Pan slide: len, target (3) | PanFade (3); 92 | same |
| `0xAC` | Noise clock 0–0x3F (2) | same (2); 0 | same (0 uses) |
| `0xAD` | ADSR attack rate (2) | same (2); 23 | same |
| `0xAE` | ADSR decay rate (2) | same (2); 1 | same |
| `0xAF` | ADSR sustain level (2) | same (2); 16 | same |
| `0xB0` | ADSR decay+sustain (3) | same (3); 0 | same |
| `0xB1` | ADSR sustain rate (2) | same (2); 135 | same |
| `0xB2` | ADSR release rate (2) | same (2); 5 | same |
| `0xB3` | Reset ADSR (1) | same (1); 2 | same |
| `0xB4` | Vibrato: delay, rate, form 0–15 (4) | same (4); 198 | same |
| `0xB5` | Vibrato depth; bit7 = ±700 vs ±50 cents (2) | same (2); 198 | same |
| `0xB6` | Vibrato off (1) | same (1); 0 | same (0 uses) |
| `0xB7` | ADSR attack mode 1/5 (2) | same (2); 0 | same |
| `0xB8` | Tremolo: delay, rate, form (4) | same (4); 5 | same |
| `0xB9` | Tremolo depth (2) | same (2); 5 | same |
| `0xBA` | Tremolo off (1) | same (1); 0 | same |
| `0xBB` | ADSR sustain mode 1/3/5/7 (2) | same (2); 0 | same |
| `0xBC` | Pan LFO: rate, form (3) | same (3); 3 | same |
| `0xBD` | Pan LFO depth (2) | same (2); 3 | same |
| `0xBE` | Pan LFO off (1) | same (1); 0 | same |
| `0xBF` | ADSR release mode 3/7 (2) | same (2); 0 | same |
| `0xC0` | Transpose absolute, s8 (2) | same (2); 0 | same |
| `0xC1` | Transpose relative, s8 (2) | same (2); 0 | same |
| `0xC2` | Reverb on, per channel (1) | same (1); 1,278 | same (1); 1,456 [M] |
| `0xC3` | Reverb off (1) | same (1); 6 | same |
| `0xC4` | Noise on (1) | same (1); 0 | same (0 uses) |
| `0xC5` | Noise off (1) | same (1); 0 | same |
| `0xC6` | Frequency (pitch) modulation on (1) | same (1); 0 | same (0 uses) |
| `0xC7` | Pitch modulation off (1) | same (1); 0 | same |
| `0xC8` | Loop point / push level (1) | LoopStart (1); 4,158 | same (1); 5,345 [M] |
| `0xC9` | Return to loop N times, 0⇒256 (2) | LoopUntil (2); 4,157 | same (2); 5,340 [M] |
| `0xCA` | Return to loop forever (1) | LoopAgain (1); 0 | same |
| `0xCB` | Reset voice effects (noise/FM/reverb/overlay/alt) (1) | ResetVoiceEffects (1); 0 | same |
| `0xCC` | Slur/legato on (1) | **SlurOn** — real, sets a track flag (1); 136 | same |
| `0xCD` | Slur/legato off (1) | **no-op (`jr $ra`)** (1); 135 | **SlurOff — real on V3_2**: clears the slur flag so the next boundary re-attacks (measured 2026-10-20, docs/109 §2; the old "same" cell was an unmeasured assumption) |
| `0xCE` | Noise on, delayed; delay 0⇒257 (2) | NoiseOnDelay (2); 0 | same |
| `0xCF` | Noise delayed toggle (2) | same (2); 0 | same |
| `0xD0` | Full-length note (legato) on (1) | **no-op reserved** (1); 39 | same |
| `0xD1` | Full-length note off (1) | **no-op reserved** (1); 40 | same |
| `0xD2` | Pitch mod + delayed toggle (2) | pitch-mod delayed off/toggle (2); 0 | same |
| `0xD3` | Pitch mod delayed toggle (2) | same (2); 0 | same |
| `0xD4` | Playback-rate side chain on (1) | same (1); 0 | same |
| `0xD5` | Playback-rate side chain off (1) | same (1); 0 | same |
| `0xD6` | Pitch→volume side chain on (1) | same (1); 0 | same |
| `0xD7` | Pitch→volume side chain off (1) | same (1); 0 | same |
| `0xD8` | Fine tuning absolute (2): playback multiplier `amount/128`, **not cents** | same opcode; tuning byte → pitch multiplier (2); 213 | same |
| `0xD9` | Fine tuning relative (2) | same (2); 0 | same |
| `0xDA` | Portamento on, speed (2) | **PortamentoOn**: speed byte (0⇒0x100) (2); 0 | same |
| `0xDB` | Portamento off (1) | PortamentoOff (1); 0 | same |
| `0xDC` | Fix note length, s8 addend (2) | same (2); 0 | same |
| `0xDD` | Vibrato depth slide (3) | same (3); 0 | same |
| `0xDE` | Tremolo depth slide (3) | same (3); 0 | same |
| `0xDF` | Pan-LFO depth slide (3) | same (3); 0 | same |
| `0xE0` | Unimplemented (1) | **real command**: sets a track flag (1); `0xE0` count 0 | same (0 uses) |
| `0xE1` | Unimplemented (1) | generic end (1) | **V3_2 event**: `EVENT_E1` (2) [U semantics] |
| `0xE2` | Unimplemented (1) | generic end (1) | **V3_2 event**: `EVENT_E2` (1) [U] |
| `0xE3` | Unimplemented (1) | generic end (1) | generic/unused |
| `0xE4` | Unimplemented (1) | generic end (1) | **V3_2 `VIBRATO_RATE_FADE`** (3) [U] |
| `0xE5` | Unimplemented (1) | generic end (1) | **V3_2 `TREMOLO_RATE_FADE`** (3) [U] |
| `0xE6` | Unimplemented (1) | generic end (1) | **V3_2 `PAN_LFO_RATE_FADE`** (3); 9 events in 1 song [M] |
| `0xE7` | Unimplemented (1) | generic end (1) | generic/unused |
| `0xE8` | Tempo u16, BPM = tempo/214.998204 (3) | generic end — tempo moved to `FE 00` | generic end — `FE 00` |
| `0xE9` | Tempo slide: len, u16 (4) | generic end | generic end — `FE 01` |
| `0xEA` | Reverb depth u16 (3) | generic end — `FE 02` | generic end — `FE 02` |
| `0xEB` | Reverb depth slide (4) | generic end — `FE 03` | generic end — `FE 03` |
| `0xEC` | Drum mode on, s16 map offset (3) | generic end — `FE 04` | generic end — `FE 04` |
| `0xED` | Drum mode off (1) | generic end — `FE 05` | generic end — `FE 05` |
| `0xEE` | Unconditional jump, s16 (3) | generic end — `FE 06` | generic end — `FE 06` |
| `0xEF` | CPU-conditional jump, cond + s16 (4) | generic end — `FE 07` | generic end — `FE 07` |
| `0xF0`–`0xFB` | **not notes**: `F0`/`F1` loop branch/break, `F2` no-attack program, `F3` unknown, `F4`–`0xF7` overlay voices, `F8`/`F9` alternate voice, `FA`–`FC` unimplemented | **explicit-length notes** `F0`–`FB`: pitch class = `op-0xF0`, next byte = ticks (0⇒256) (2) | same as FF8 |
| `0xFC` | Unimplemented (1) | **explicit-length tie**, next byte ticks (2) | same |
| `0xFD` | **Time signature** (ticks/beat, beats/measure) (3) | **explicit-length rest** (2); time signature moved to `FE 15` | same |
| `0xFE` | **Measure** u16 (3) | **global-command space** (§2.1) | **global-command space**, V3_2 map (§2.1) |
| `0xFF` | Unimplemented (1) | End — the executor rewrites it to an end handler (1) | End (1) |

The FF7 column is `docs/66` §3.3 (public baseline, cited per row there); the FF8 counts are `docs/63`'s
static corpus census; the FF9 counts are this round's census (`docs/71` §6). "generic end" means the
driver's dispatcher routes the byte to its end handler — the opcode is not a musical command in that
driver. The `E`-range is where the three PS1 driver genera actually differ.

### 2.1 The `FE` sub-opcode space (V3_1 vs V3_2) {#fe-space}

`FE` is a *global command* in the two V3.x drivers only; in FF7 it is `Measure`. Widths are "bytes after
the `FE` byte" from the driver's own 32-entry width table; counts are corpus measurements.

| Sub | FF8 (`VERSION_3_1`) | FF9 (`VERSION_3_2`) |
|---|---|---|
| `00` | Tempo, 3 (`lo hi`); BPM = tempo/218.453333 | same; **258** [M] |
| `01` | TempoFade, 4 | same; 0 |
| `02` | ReverbDepth, 3 | same; **130** [M] |
| `03` | ReverbDepthFade, 4 | same; 0 |
| `04` | DrumOn, 1 | same; **285** [M] |
| `05` | DrumOff, 1 | same; 0 |
| `06` | Jump, 4 (s16; base = operand address) | same; **1,588** [M] |
| `07` | CPU conditional jump, 5 (`cond`, s16) | same; **34** [M] |
| `08` | Loop branch, 5 (count, s16) | same; 0 |
| `09` | Loop break, 5 (count, s16) | same; 0 |
| `0A` | ProgramChangeNoAttack, 2 | same; 0 |
| `0B` | unidentified, 5 | same role; 0 |
| `0C` | unidentified, 3 | same; 0 |
| `0D` | unidentified, 1 | same; 0 |
| `0E` | `FC_0E` (unidentified), 3 | **`PATTERN`** (3, inherited) [UNVERIFIED width]; 0 |
| `0F` | `FC_0F` (unidentified), 4 | **`END_PATTERN`** (4, inherited) [UNVERIFIED]; 0 |
| `10` | Alloc reserved voices, 2 | same; **10** [M] |
| `11` | Free reserved voices, 1 | same; 0 |
| `12` | Volume fade, 4 (scanner-special) | same; 0 |
| `13` | generic end, 1 | **`FE_13_CHRONO_CROSS`** (1); 0 |
| `14` | ProgramChangeKeySplit (slot), 2 | same; **1,804** [M] |
| `15` | TimeSignature, 3 | same; **230** [M] |
| `16` | Measure, 3 | same; **280** [M] |
| `17` | unidentified, 3 | same; 0 |
| `18` | unidentified, 1 | same; 0 |
| `19` | ExpressionFadePerNote, 4 | same; 0 |
| `1A` | `FE_1A` — "omitted since SaGa Frontier 2" (VGMTrans note) | same; 0 |
| `1B` | `FE_1B` — same note | same; 0 |
| `1C` | key-adjust window, 2 | same; 0 |
| `1D` | UseReservedVoices, 1 | same; **22** [M] |
| `1E` | UseNoReservedVoices, 1 | same; **2** [M] |
| `1F` | end alias, 1 | same; 0 |

FF8's own census puts **1,253 `FE 06`** and **889 `FE 14`** in its retail set (`docs/63`), so both PS1
V3.x drivers lean on the FE space for their control flow and their instrument-bank selection. The FF9
corpus's `FE` counts are in `docs/71` §4.

## 3. Cross-driver notes that the matrix alone hides

1. **The three PS1 drivers share one opcode vocabulary; the three SNES drivers do not.** FF8 and FF9
   differ only in the `E` block and three `FE` sub-ops (`docs/71` §4); every `A0..E0` byte means what it
   means in FF7. The SNES family, by contrast, *reassigns* opcodes between games: FF4's `$D2` is
   TempoFade while FF5's `$D2` is Volume, FF4's `$D4` is EchoVolume while FF5's `$D4` is Pan, and the
   tie/rest classes are **inverted** between FF4 and FF5 (`docs/44` §3.2; docs/24 §3). FF6 has its own
   60-command space from `$C4` (`docs/49` §4). A decoder must be per-driver; there is no "one SNES
   AKAO decoder".
2. **Echo is a per-channel send on SNES, reverb is a per-channel send on PS1, but the *state* lives in
   different places.** SNES: each track sets its own bit in a bitmap; the echo *amount* (`$F5`-class
   volume), feedback and FIR are chip-global, so the last global command wins while routing stays
   per-track (`docs/31`, `docs/44` §5.2). PS1: `$C2`/`$C3` are per channel, and the reverb *type/depth*
   is song-level (`$EA` in FF7; `FE 02` in FF8/FF9). A converter must not collapse the per-track send
   into one song-wide switch — that was a measured FF4 defect (`docs/31`).
3. **Vibrato is four different mechanisms, not one effect with different opcodes.** NES FF2/FF3 select a
   *pitch-envelope program* (`$F6` by address; FF3 by index); FF4's vibrato is a unipolar upward LFO (the
   docs/32 correction) with its own rate/depth laws; FF6 has LFO-A/LFO-B with per-group state; PS1's
   `$B4` names wave *forms* 0–15 from a driver table (`docs/66` §3.3). Converting one into another needs
   the law, not the opcode.
4. **Slur/legato has four distinct implementations and two stubs.** FF5 has a key-off *gate* window (not
   a command, `docs/44` §4); FF6 has `$E4` SlurOn (real) and `$E5` SlurOff (a 4-byte `ret` stub) plus
   `$E6`/`$E7` legato on/off (both stubs, `docs/49` §8); FF7 has `$CC`/`$CD` legato on/off plus
   `$D0`/`$D1` full-length-note mode; FF8 keeps `$CC` as a real slur flag and makes `$CD`/`$D0`/`$D1`
   no-ops (`docs/63` §63.4.2); FF9 inherits FF8's behaviour (measured: the same dispatch table).
5. **Loops are counted differently in every family.** NES: per-channel counter, *no nesting* in FF1,
   one level in FF2, two levels in FF3, with an odd-count break in FF2/FF3 (`docs/36`–`docs/38`). SNES:
   loop start/end plus a separate loop-break command (FF4/FF6 with a `u16` destination; FF5 `$F9`).
   PS1: `$C8`/`$C9`/`$CA` plus the `FE 06`/`FE 08`/`FE 09` jump family, and V3.x's song loop is usually
   an `FE 06` (FF8's is 1,253 events).
6. **Tempo is not one law.** FF1 has six fixed length tables and no BPM value at all; FF2/FF3 set BPM
   directly (`t×2` / `t`); FF4's only tempo command is a *fade* whose zero length sets the tempo; FF5
   `$F3`/`$F4` and FF6 `$F0`/`$F1` are tempo/tempo-fade; FF7 `$E8` divides by **214.998204**, FF8/FF9
   `FE 00` by **218.453333** — a FF8/FF9 → FF7 conversion has to rescale by that ratio, which is exactly
   what both importers do (`akao_ff8_import.cpp` L851, `akao_ff9_import.cpp` L838-class).
7. **Drum mode is a PS1 V3.x feature.** FF7 has a drum map selected by `$EC`; FF8/FF9 move it to
   `FE 04`/`FE 05` with a kit stored outside the sequence. On NES the "drums" are FF3's noise presets
   (`$F9`/`$FA`) and note classes; on SNES they are ordinary percussion instruments selected by program.
8. **Two families have no pan at all** (NES: the 2A03 has two squares with no panning; SNES S-DSP:
   no per-voice pan register), so every conversion into a pan-bearing driver must choose centre and say
   so — the NES/SNES importers' diagnostic already does.

## 4. What this build does with each family (import/export status)

Every *import* in this build targets the **FF7 model**. The *output* drivers write from that model back
into their own containers: FF7's PSF host-image writer, FF8's V3_1 MiniPSF overlay, FF9's V3_2
self-contained PSF (`docs/83`/`docs/85`), and — as of the 2026-10-18 SPC round — FF4's V1, FF5's V3 and
FF6's V4 bytecode inside a `.spc` snapshot built on the user's own unedited snapshot (`docs/87`). The
per-family rules therefore live in the source driver's importer and in the target driver's encoder, and
this table is the index, not a second copy of them:

| Source → target | Rules / evidence | Effect families that are mapped, approximated or dropped are listed in |
|---|---|---|
| FF1/FF2/FF3 (NES) → FF7 | `docs/39`, `docs/40`, `docs/56`, `docs/60` | `docs/39` (mapping rules incl. vibrato/envelope/pitch slide), `docs/56` (slides), `docs/60` (high notes) |
| FF4 (SNES v1) → FF7 | `docs/24`, `docs/27`, `docs/31` | `docs/24` §"effects" table, `docs/31` (echo), `docs/32` (modulation rows) |
| FF5 (SNES v3) → FF7 | `docs/44` §5, `docs/52`, `docs/58` | `docs/44` §5 (volume/echo/modulation), `docs/58` (delays/pitch/speed) |
| FF6 (SNES v4) → FF7 | `docs/49`, `docs/50`, `docs/55` | `docs/50` (effects), `docs/55` (slur) |
| FF7 (PS1) native | this repository's `akao_seq.cpp` / `akao_encode.cpp` | the FF7 PSF round-trip tests |
| FF8 (PS1 v3_1) → FF7 | `docs/68`, `docs/74` | `docs/68` §6 (known limitations) |
| FF9 (PS1 v3_2) → FF7 | `docs/76`, `docs/71` | `docs/76` §7 (known limitations) |
| FF7-model → FF4/FF5/FF6 (SNES) | `docs/87` (the writers), this document's per-driver rows for the target's vocabulary | the encoder's own export report: dropped events are counted and named, and FF4's `ADSR`→`GAIN`/`$DD` bake is documented in `docs/87` §5 |

Two conversion facts worth stating once:

* **A conversion never invents an effect the target lacks.** FF8's `FE 04/05` drum mode, FF9's `E4`–`E6`
  rate fades and every SNES echo command are counted and reported, not approximated silently
  (`Ff8ImportStats`/`Ff9ImportStats` and the SNES diagnostics). The same rule binds the new writers: an
  FF4 export cannot carry a slur or a note-level ADSR command, and says which events it baked or dropped.
* **The SNES writers follow the user's own unedited driver.** They emit no game code: the exported `.spc`
  is the caller's snapshot with the song's ARAM replaced, so the driver, its tables and the sample bank
  come from the user's own file (`docs/87` §1). A base that does not carry the target driver is refused by
  name.

## 5. Raw command vocabularies (for drivers whose space is not FF7-shaped)

These are the complete command sets read from the cited documents; the matrix above groups them by
purpose.

### 5.1 FF1 (NES) — `docs/36` §2.2

| byte | effect |
|---|---|
| `$00–$BF` | note: high nibble pitch class (C…B) in the current octave, low nibble length index |
| `$C0–$CF` | rest — **only the triangle silences**; squares sustain |
| `$D0` | infinite loop, 2-byte pointer |
| `$D1–$D7` | counted loop, repeat count = low bits, 2-byte pointer (body plays n+1) |
| `$D8–$DB` | octave select (4 octaves) |
| `$DC–$DF` | bugged octave select (indexes past the table) |
| `$E0–$EF` | volume envelope pattern select (16 patterns) |
| `$F0–$F7` | does nothing |
| `$F8` | envelope speed |
| `$F9–$FE` | tempo select (per channel) |
| `$FF` | end of song |

### 5.2 FF2 (NES) — `docs/37` §2.3

| byte | operands | effect |
|---|---|---|
| `kL` | 0 | note |
| `$cL` / `$dL` | 0 | rest / tied length |
| `$E0 tt` | 1 | tempo = t×2 BPM |
| `$E1–$EF` | 0 | square channel volume 1–15 |
| `$F0–$F5` | 0 | octave 0–5 |
| `$F6 CC vv ww pp qq` | 5 | timbre + volume-envelope address + pitch-envelope address (duty 12.5/25/50/75 %, hardware fade bit) |
| `$F7 nn` / `$F8–$FB` | 1 / 0 | begin loop (one level) |
| `$FC xx yy` | 2 | end loop |
| `$FD xx yy` | 2 | odd loop break |
| `$FE xx yy` | 2 | goto |
| `$FF` | 0 | end of the whole track (first channel wins) |

### 5.3 FF3 (NES) — `docs/38` §2.3

| byte | operands | effect |
|---|---|---|
| `kL`, `$cL`, `$dL` | 0 | note (noise key / kick on the special channels), rest, tie |
| `$E0 tt` | 1 | tempo = t BPM |
| `$E1–$EE` | 0 | channel volume 2–15 |
| `$EF–$F4` | 0 | octave 0–5 |
| `$F5 vv pp` / `$F6 vv pp` / `$F7 vv pp` | 2 | duty 12.5/25/50 % + volume-envelope index + pitch-envelope index |
| `$F8 eppp nsss` | 1 | hardware pitch sweep (`$4001`/`$4005`) |
| `$F9` / `$FA` | 0 | noise presets: closed hi-hat / snare |
| `$FB nn` | 1 | begin loop (2 levels of nesting) |
| `$FC xx yy` | 2 | end loop |
| `$FD xx yy` | 2 | odd loop break |
| `$FE xx yy` | 2 | goto |
| `$FF` | 0 | end of **this channel** |

### 5.4 FF4 (SNES v1) — `docs/24` §2

| op | name | operands |
|---|---|---|
| `$00–$B3` | note (12 pitches × 15 durations) | 0 |
| `$B4–$C2` / `$C3–$D1` | rest / tie classes (index 12 / 13) [D] | 0 |
| `$D2` | TempoFade (len 0 ⇒ set tempo) | 3 (`u16` len, `u8` tempo) |
| `$D3` | NOP1 | 3 |
| `$D4` | EchoVolume | 1 |
| `$D5` | EchoFeedbackFIR | 2 |
| `$D6` | PitchSlideOn (delay, length, semitones) | 3 |
| `$D7` | TremoloOn (delay, rate, depth) | 3 |
| `$D8` | VibratoOn (delay, rate, depth) | 3 |
| `$D9` | PanLfoOnWithDelay (delay, rate, depth) | 3 |
| `$DA` | Octave (absolute) | 1 |
| `$DB` | ProgramChange (`0x40+n` instrument slot) | 1 |
| `$DC` | VolumeEnvelope (preset index) | 1 |
| `$DD` | GainRelease | 1 |
| `$DE` | DurationRate (note length as a percentage) | 1 |
| `$DF` | NoiseFreq | 1 |
| `$E0` | LoopStart (count; 0 ⇒ infinite) | 1 |
| `$E1` / `$E2` | OctaveUp / OctaveDown | 0 |
| `$E3`–`$E5` | NOP | 0 |
| `$E6` | PitchSlideOff | 0 |
| `$E7` | TremoloOff | 0 |
| `$E8` | VibratoOff | 0 |
| `$E9` | PanLfoOff | 0 |
| `$EA` / `$EB` | EchoOn / EchoOff (per channel) | 0 |
| `$EC` / `$ED` | NoiseOn / NoiseOff | 0 |
| `$EE` / `$EF` | PitchModOn / PitchModOff | 0 |
| `$F0` | LoopEnd | 0 |
| `$F1` | End | 0 |
| `$F2` / `$F3` | VolumeFade / PanFade (len 0 ⇒ set) | 3 (`u16` len, `u8` target) |
| `$F4` | Goto (`u16` APU address) | 2 |
| `$F5` | LoopBreak (count, `u16` dest) | 3 |
| `$F6` | Unknown — CPU-controlled jump | 0 |
| `$F7–$FF` | End (duplicates) | 0 |

### 5.5 FF5 (SNES v3) — `docs/44` §3, §4, §5 and the converter's case list

The command space is `$D2`–`$FF`; `$00`–`$D1` is note/tie/rest. Unlike FF4, FF5's per-command meanings
are **reassigned**: its `$D2` is Volume (FF4: TempoFade), `$D4` is Pan (FF4: EchoVolume), and its note
index is inverted (FF4: rest at 12 / tie at 13; FF5: tie at 12 / rest at 13, labels not `[V]`).

| op | meaning | source |
|---|---|---|
| `$00–$B3` | note (12 pitches × 15 durations; duration ladder non-monotone) | `docs/44` §3.1 |
| `$B4–$C2` / `$C3–$D1` | tie / rest classes (labels inverted from FF4; **the labels are not `[V]`**) | `docs/44` §3.2 |
| `$D2` / `$D3` | volume (true immediate) / volume fade | `docs/44` §5.3.1 |
| `$D4` / `$D5` | pan / pan fade | `docs/44` census, code `kNamedCommands` |
| `$D6` | pitch slide (per note: duration + interval) | `docs/44` §4 |
| `$D7` / `$D8` | vibrato on (3: delay, rate, depth) / off | `docs/44` §5.1, §58 |
| `$D9` / `$DA` | tremolo on (3) / off | `docs/44` §5.1 |
| `$DB` / `$DC` | pan LFO on (2: rate, depth; no delay) / off | `docs/44` §5.1, `docs/58` |
| `$DD` / `$DE` / `$DF` | noise clock (1) / noise on / noise off | converter case list (`akao_snes_v3_convert.cpp:1220`) |
| `$E0` / `$E1` | pitch modulation on / off | converter case list (`:1224`) |
| `$E2` / `$E3` | echo on / off (per-track bitmap) | `docs/44` §5.2 |
| `$E4` / `$E5` / `$E6` | octave absolute / up / down | `docs/44` §5, census |
| `$E7` / `$E8` | transpose absolute (1) / relative (1) | converter case list (`:1238`) |
| `$E9` | tuning (1) — dropped by the converter | `docs/44` §5.3 |
| `$EA` | program change (= sample-directory slot) | `docs/44` §5.3 |
| `$EB`–`$EE` | ADSR attack / decay+sustain / sustain rate / release; `$EF` reset | `docs/44` §5.3 |
| `$F0` / `$F1` | loop start (count; 0 = infinite) / loop end | converter case list |
| `$F2` | end | code `kNamedCommands` |
| `$F3` / `$F4` | tempo / tempo fade | `docs/44` (VGMTrans names confirmed) |
| `$F5` / `$F6` / `$F7` | echo volume / echo volume fade / echo feedback+FIR | `docs/44` §5.2 |
| `$F8` | master volume (chip-global; **0 sites**) | `docs/52` L550 |
| `$F9` | loop break | code |
| `$FA` | goto | code |
| `$FB` | CPU-controlled jump (2) | converter case list |
| `$FC`–`$FF` | end (duplicates) | converter case list |

FF5 has **no slur opcode**: the index-12 held note suppresses the key-off (the "gate"), which is a
different mechanism from FF6's slur flag and FF7's slur span (`docs/44` §4).

### 5.6 FF6 (SNES v4) — `docs/49` §4 (complete: `$C4`–`$FF`)

The full table is `docs/49` §4 and is not duplicated here; its families are in the matrix. Two facts it
records that the matrix cannot: `$E5`/`$E7` are **4-byte `ret` stubs** (SlurOff/LegatoOff do nothing), and
`$F7`/`$F8` (`EchoFeedbackFade`, `EchoFirFade`) are FF6-specific commands that distinguish FF6's table
from RS2's and LAL's.

### 5.7 Nintendo DS — SSEQ (Nitro sound), added 2026-10-21 (`docs/121`)

Not an AKAO driver and not a SNES/PS1 vocabulary: the DS ARM7 sound driver's sequence language, measured
over 724 retail sequences (Chrono Trigger DS, FF3 DS, FF4 DS) and decoded exact against the VGMTrans MIDI
oracle (note count, pitch, velocity and per-track timing: 724/724). The command-length table and the full
per-opcode census are `docs/121` §4; this is the vocabulary in the matrix's notation. **PPQN 48; the clock
advances only on `0x80 WAIT`; a note's operand is its gate, not time.** Counts are one-pass occurrences over
the three corpora (CT / FF3 / FF4).

| op | meaning | operands | corpus |
|---|---|---|---|
| `0x00–0x7F` | note-on: key, velocity | u8 velocity + VL gate (ticks) | 151,877 / 53,192 / 67,160 notes |
| `0x80` | WAIT (rest) | VL ticks | 263,228 / 56,456 / 93,513 |
| `0x81` | program change (`bank << 8` plus program; no corpus use of the bank bits) | VL | 1,776 / 573 / 535 |
| `0x93` | open track (header table form) | u8 track + u24 offset | header-only, 869/498/495 |
| `0x94` | jump (all corpus uses backward = song loop) | u24 target | 833 / 510 / 473 |
| `0x95` / `0xFD` | call / return (max nesting 1) | u24 target | 7,961 / 3,502 / 4,905 |
| `0xA0` / `0xA1` / `0xA2` | random / variable / if | embedded command | 0 |
| `0xB0–0xBD` | set/add/sub/mul/div/shift/rand variable; compare | u8 var + s16 | 0 |
| `0xC0` | pan (0..127, 64 centre) | u8 | 82,559 / 579 / 13,665 |
| `0xC1` | track volume (0..127, amplitude squared) | u8 | 53,969 / 6,894 / 536 |
| `0xC2` | player (song) volume | u8 | 0 |
| `0xC3` | transpose | s8 semitones | 0 |
| `0xC4` / `0xC5` | pitch bend / bend range (semitones) | s8 / u8 | 15,429 / 497 / 1,607; range 61/2/9 |
| `0xC6` | priority (voice stealing) | u8 | 2,065 / 1 / 64 |
| `0xC7` | notewait (0 = poly, 1 = mono/notes advance time) | u8 | 1,478 / 557 / 551 (all 0) |
| `0xC8` | tie (no re-attack) | u8 flag | 0 |
| `0xC9` | portamento control key | u8 | 0 |
| `0xCA` / `0xCB` / `0xCC` / `0xCD` | modulation depth / speed / type / range | u8 | 1,999 / 511 / 249 / 52 |
| `0xCE` / `0xCF` | portamento on / time | u8 | 0 |
| `0xD0` / `0xD1` / `0xD2` / `0xD3` | ADSR attack rate / decay rate / sustain **level** / release rate (`127 = fastest`; `D2` amplitude = `(D2/127)²`) | u8 | FF4 only: 541 / 534 / 534 / 543 |
| `0xD4` / `0xFC` | loop start (count; 0 = infinite) / loop end | u8 / — | 13 / 13 (4 CT songs) |
| `0xD5` | expression (volume 2; squared) | u8 | 750 / 0 / 20,672 |
| `0xD6` | print variable (debug) | u8 | 0 |
| `0xE0` | modulation delay | s16 | 124 |
| `0xE1` | tempo, **direct BPM** | u16 | 1,087 / 233 / 353 |
| `0xE3` | sweep pitch (unit unestablished → reported, not converted) | s16 | 2 (FF3) |
| `0xFE` | allocate tracks (bit mask) | u16 | 0 |
| `0xFF` | end of track | — | 645 / 47 / 78 |

There is **no hardware reverb/echo unit and no hardware LFO** on the DS: the `0xCA`–`0xCD` modulation is
the driver's own software LFO, and the import is dry (the model's reverb switch is a user choice, not a
source property). The mapping into this project's model, and what is reported instead of modelled
(priority, notewait, portamento control, sweep pitch, modulation range, pan-LFO delay, variables, unknown
bytes), is `docs/121` §6 and `docs/114` §3.6.

## 6. Disputed or unpinned cells (do not read the matrix as settled where this list applies)

The extraction that produced this document surfaced real conflicts between its own sources. They are
listed here rather than smoothed over; each says what would settle it.

| Cell | Conflict | Status |
|---|---|---|
| FF4 `$DC` VolumeEnvelope | `docs/24` L432 says its preset table is "not established" and drops it; the decoder (`akao_snes_v1.cpp:1149`) walks the level programs into FF7 `0xA9`. | **doc vs code** — the converter's behaviour is the code's; which preset is which shape is [U] |
| FF6 `$DF`/`$E0` names | `docs/49` §4 L335–336 says `$DF` AdsrSR / `$E0` AdsrSL; §14.5p and the converter's masks say the widths are swapped (`$E0` 5-bit = SR, `$DF` 3-bit = SL). | **doc vs doc vs code** — the widths are certain; the labels are [U] |
| FF5 `tie` vs `rest` class labels | 12/13 are inverted relative to FF4 (`docs/44` §3.2); the working conclusion "12 = tie" is explicitly **not** `[V]`. | [U] — needs one span trace |
| FF5 tick rate / delay unit | `docs/49` L474 gives the FF4/FF5 timer as 36.36 Hz; `docs/58` measured 56.45–211.48 ticks/s scaling with tempo; `docs/44` §3.4 says the timer target changes at runtime. | **doc vs doc vs measurement** — affects every FF5 fade/delay length |
| FF7 note/tie boundary | `docs/02`/`docs/66` L106 say ties start at `0x83`; `docs/10` (corrected) and the decoder say notes to `0x83`, ties from `0x84`. | resolved in code for `0x84`; `docs/66` stale |
| FF6 command operand widths | `docs/49` §4's printed table differs from the ROM at 20 of 60 opcodes; the code carries the ROM values (read at run time). | **code is authoritative** |
| FF3 volume-envelope count | `docs/38` and `nes_drivers.h` say 41; the decoder uses 33 (`nes_ff3.h`). | [U] — needs a ROM count |
| FF4 `$F6` | Named "Unknown — CPU-controlled jump"; the walk falls through. | [U] |
| FF5 `$F8` master volume | Documented, **0 sites** in the corpus (`docs/52` L550). | present-but-unused |
| FF1 `$DC–$DF` | Bugged octave select; whether it occurs at all is unmeasured. | [U] |
| FF8/FF9 `FE 0E`/`0F` widths | Inherited from the shared width table; the FF9 corpus never uses them (`docs/71` §4). | [U for FF9] |
| FF9 `E1`/`E2`/`E4`/`E5` | V3_2 event names from VGMTrans (`docs/66` §8.2); widths from the snapshot union; semantics never exercised by the corpus (only `E6` occurs, 9 events). | [U] semantics, [M] widths |

## 7. Sources, verification and maintenance

| Column | Authority | Re-verify with |
|---|---|---|
| FF1/FF2/FF3 | `docs/36` `docs/37` `docs/38` (formats), `docs/43` (vibrato), `docs/56` (slides), `docs/35` (2A03 baseline); the decoder is `core/src/codec/nes/` | the NES decode tests + `psfinfo` |
| FF4 (v1) | `docs/23` (reverse engineering), `docs/24` (reference), `docs/27` (volume envelopes), `docs/31` (per-channel echo); decoder `core/src/codec/snes/akao_snes_v1.cpp` | `snes_*` tests |
| FF5 (v3) | `docs/44` (reference), `docs/58` (delays/pitch/speed modulators); decoder as above | `ff5_*` tests |
| FF6 (v4) | `docs/49` (reference), `docs/50` (effects), `docs/55` (slurs), `docs/51` (loop points) | `ff6_*` tests |
| FF7 | `docs/66` §3.3 (public baseline), `docs/10`/`docs/02`; decoder/encoder `core/src/codec/akao/akao_seq.cpp` | `psfinfo --decode`, FF7 PSF round-trip |
| FF8 | `docs/63` (measured corpus, handler addresses), `docs/61`/`docs/64`; importer `akao_ff8_import.cpp` (`mapCommand` 775, `mapFe` 838) | `tests/ff8_import.cpp`, `psfinfo --ff8-import` |
| FF9 | `docs/71` (measured corpus + V3_2 map), `docs/70` (driver code), `docs/66` §8.2 (VGMTrans map); importer `akao_ff9_import.cpp` (`kLengthTable` 60, `kFeWidth` 68, `mapFe` 838) | `tests/ff9_import.cpp`, `psfinfo --ff9-import` |

**Maintenance rule.** If a driver gains a command, add it to §1 and to the PSX appendix if it is a PS1
one; if a corpus count changes, update the cell rather than the prose. A cell that cannot be cited to one
of the sources above is [U] and says what would settle it.
