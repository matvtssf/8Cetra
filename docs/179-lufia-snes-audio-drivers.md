# Lufia 1 & Lufia II (SNES) Audio Drivers — Complete Command-Set Specification

**Scope:** Research-only reverse-engineering specification of the Neverland SNES audio drivers in **Lufia & the Fortress of Doom (USA)** (`SFC`) and **Lufia II: Rise of the Sinistrals (USA)** (`S2C`). No product code (`core/`, `ui/`) was modified.

**Evidence Tags:**
- `[M]` **Measured (Triangulated):** Static ARAM disassembly + Mesen 2 MCP frame-stamped DSP/ARAM trace + spcplay / Mesen WAV audio measurement.
- `[S]` **Static:** Verified in SPC700 disassembly and/or across all 35+63 `.spc` snapshots.
- `[U]` **Unverified / Open:** Noted explicitly in §8.

---

## 1. Oracles & Provenance

| Oracle | Binary / Version | Transport / Invocation | Measured Caveats |
|---|---|---|---|
| **spcplay** | `C:\ai_tools\spcplay\spcplay.exe` v2.21.3 (`snesapu.dll`, MOTW clean) | `python scratch/spc_oracle.py` → HTTP JSON-RPC `127.0.0.1:8799/mcp` | Single-instance mutex required; phase inversion (`$FF 19`) cancels in mono sum or requires `L+R` vs `L-R` check; use Mesen WAV for timbre/echo/noise audibility. |
| **Mesen 2 MCP** | `F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe` (fork 2.1.1, MOTW clean) | `pwsh -File tools/mesen_launch.ps1 -Rom <spc> -TimeoutSeconds N` → TCP `127.0.0.1:12345` | Headless `--testRunner` only; never call `load_rom`; `memory_type: 23` = 128-byte S-DSP (`$x8`=ENVX, `$x9`=OUTX); `memory_type: 21` = 64 KiB ARAM; `start_recording` requires forward slashes `/` in `path`. |

---

## 2. Corpus & ROM Baseline

- **Lufia & the Fortress of Doom (USA):**
  - ROM: `Lufia1SNES/Lufia & the Fortress of Doom (USA).sfc` — `1,048,576` B, SHA-1 `904bba17f5a37fdc714c91be80082444136586ea`, LoROM (`$7FC0`, map `$20`, checksum `F3EB/0C14`).
  - Driver in ROM: `0x126C7` (`$82:A6C7`). Songs in ROM: 8 `SFC` headers detected at `$8C:A56F..$8C:FF85`; comparison of `0x6256F` (`HAKAISARETA_`) against `16 The Ruins of Dread.spc` matches the first 42/1024 bytes before LZ compression tokens begin `[S]`.
  - SPC corpus: **35/35** `.spc` files have `SFC` header at ARAM `$2800`. Load-song routine at `$16C3` in 34/35 snapshots, and `$16B1` (`-0x12` shift) in `27 Underground Market.spc`.
- **Lufia II: Rise of the Sinistrals (USA):**
  - ROM: `Lufia2SNES/Lufia II - Rise of the Sinistrals (USA).sfc` — `2,621,440` B (`0x280000`, non-power-of-two), SHA-1 `a89931c1f29b161b8be717dfab4a4adb54b42b84`, LoROM+FastROM (`$7FC0`, map `$30`, checksum `BA68/4597`).
  - Driver+SFX in ROM: contiguous block `0x8430B..0x86EA7+` (`$90:C30B`, SFX table `$09D2` + driver `$356E`). Songs in ROM: 19 `S2C` headers detected at `$A7:A1EF+`; `0x13A1EF` (`OPENING 2`) matches `102 Rumbling.spc` for the first 47/1024 bytes before LZ tokens `[S]`.
  - SPC corpus: **63/63** `.spc` files have `S2C` header at ARAM `$4400` and load-song routine at `$356E`.

Both games run **two revisions of the same Neverland SPC700 driver** `[M]`.

---

## 3. Part I — Lufia 1 (`SFC` at ARAM `$2800`)

### 3.1 Header & Timers
- **Header (`$2800`, 0x40 bytes):**
  - `+$00..02`: `"SFC"` (`53 46 43`)
  - `+$03`: **Timer 0 (`$FA`) reload value** (`1 tick = val * 0.125 ms`; e.g. `0x48` = 72 → `9.0 ms/tick`) `[M]`
  - `+$04..0F`: 12-byte ASCII/romaji internal song name
  - `+$10..17`: 8 track-entry bytes (`0xFF` = track disabled; bit 7 `0x80` = percussion mode using `$1F62` lookup table) `[S]`
  - `+$20..2F`: 8 little-endian u16 **absolute** ARAM pointers to each track's playlist.
  - **Playlists:** Sequence of **big-endian** u16 absolute section pointers (`hi, lo`); bytes `>= 0x80` (`0xFE`, etc.) are 1-byte playlist control/loop tokens; `0xFF` terminates the playlist `[S]`.
- **Timers (`$1789-$1791`):**
  - Timer 0 (`$FA`) = `[$2803]` (music tick).
  - Timer 1 (`$FB`) = `#$7D` (`125` → `15.625 ms` = `64 Hz`, used for SFX/auxiliary tick `$1FA1` + `$20FB`).
- **No Time Signature / PPQN:** The driver has no meter, barline, or PPQN register; `$2803` is strictly the Timer 0 reload `[S]`.

### 3.2 Sequence Command Table (`$19DD`)

| Byte(s) | Name | Len | Operands | Handler | Status | Exact Law & Notes |
|---|---|---|---|---|---|---|
| `$00..$7F` | `note` | 4 | `note, dur, gate, vel` | `$1A3B` | `[M]` | Plays `note` for `dur` ticks, KOFF after `gate` ticks. `gate == 0` = rest (KOFF + wait `dur`). If `gate > dur` and next note has the same pitch, ties without re-KON. |
| `$80..$EF` | `short_note` | 1 | — | `$1A32` | `[M]` | `note = byte & 0x7F`; reuses previous `dur, gate, vel`. |
| `$F0` | `delay` | 3 | `dur, unused` | `$1B56` | `[M]` | Waits `dur` ticks without changing current note/gate state. |
| `$F1` | `vol` | 3 | `dur, vol` | `$1B60` | `[M]` | Channel volume (`0..0x7E`). **Quirk (`$1E97`):** `0x7F` overflows `DIV $7F`, wrapping volume! |
| `$F2` | `pan` | 3 | `dur, pan` | `$1B6B` | `[M]` | Pan `0x00` (hard L), `0x40` (center), `0x7F` (hard R). Forced to `0x40` if mono flag `$6D.0` is set (`$22E9`). |
| `$F3` | `nop_f3` | 1 | — | `$1BAB` | `[S]` | 1-byte NOP. |
| `$F4` | `nop_f4` | 1 | — | `$1BAB` | `[S]` | 1-byte NOP (becomes tempo in Lufia 2). |
| `$F5` | `nop_f5` | 1 | — | `$1BAB` | `[S]` | 1-byte NOP. |
| `$F6` | `detune` | 4 | `dur, detune, unused` | `$1B6B` | `[M]` | Pitch multiplier: `0x80` = 1.0x, `0x00` = 2.0x; values `> 0x7F` halve pitch (`$040C -> $0206` at `0x40`). |
| `$F7` | `prog` | 3 | `dur, prog` | `$1B6B` | `[M]` | Selects instrument `prog` from `$6100 + prog * 4` (`ADSR1, ADSR2, tune_frac, tune_int`). |
| `$F8..$FA` | `nop_f8..fa` | 1 | — | `$1BAB` | `[S]` | 1-byte NOPs. |
| `$FB` | `loop_start` | 1 | — | `$1B00` | `[M]` | Pushes loop start address onto 2-level stack. |
| `$FC` | `loop_end` | 2 | `count` | `$1B18` | `[M]` | Repeats `count` times (`0` = infinite loop). |
| `$FD` | `end_section` | 1 | — | `$1B3A` | `[M]` | Ends section and advances to next playlist entry. |
| `$FE` | `end_track` | 1 | — | `$1B48` | `[M]` | Halts track and sends KOFF. |
| `$FF` | `ext_subop` | 3 | `subop, arg` | `$1BB6` | `[M]` | Dispatches `subop` `0x00..0x17` (see §3.3). |

### 3.3 Lufia 1 `$FF` Sub-Opcodes (`$1BE6-$1D09`)

| Subop | Name | Handler | Status | Law & Notes |
|---|---|---|---|---|
| `$00` | `edl` | `$1BE6` | `[M]` | Sets echo delay `EDL` (`0..15`). |
| `$01` | `efb` | `$1BEE` | `[M]` | Sets echo feedback `EFB` (`-128..127`). |
| `$02` | `fir_preset` | `$1BF8` | `[M]` | Selects 8-tap FIR filter preset `0..3` from `$1F25`. |
| `$03` | `eon_on` | `$1C02` | `[M]` | Enables echo (`EON`) on current channel. |
| `$04` | `eon_off` | `$1C12` | `[M]` | Disables echo (`EON`) on current channel. |
| `$05..$0A` | `nop` | `$1C24..$1C33` | `[S]` | 3-byte NOPs. |
| `$0B` | `adsr_ar` | `$1C36` | `[M]` | Sets Attack Rate (`0..15`) in `ADSR1` (`$6100+prog*4` byte 0). |
| `$0C` | `adsr_dr` | `$1C48` | `[M]` | Sets Decay Rate (`0..7`) in `ADSR1`. |
| `$0D` | `adsr_sl_buggy` | `$1C62` | `[M]` | **Driver bug:** Reads `[$18]+0` (`ADSR1`), overwrites `$18` with `A & $1F`, then `OR $03` (`arg`) into `ADSR1` instead of `ADSR2`! |
| `$0E` | `adsr_sr_buggy` | `$1C7A` | `[M]` | **Driver bug:** Missing `INC X`/`INC Y`, so it writes `(ADSR1 & $E0) | arg` to `ADSR1` instead of `ADSR2`! |
| `$0F` | `evol_l` | `$1C8C` | `[S]` | Sets `EVOL_L`. |
| `$10` | `evol_r` | `$1C96` | `[S]` | Sets `EVOL_R`. |
| `$11` | `non_on` | `$1CA0` | `[M]` | Enables noise (`NON`) on current channel. |
| `$12` | `nop_12` | `$1CB3` | `[S]` | 3-byte NOP. |
| `$13` | `pmon_on` | `$1CB6` | `[S]` | Enables `PMON` on current channel (`AND #$FE` masks out ch0). |
| `$14` | `noise_clk` | `$1CCB` | `[M]` | Sets `FLG` noise clock (`0..31`). |
| `$15` | `non_off` | `$1CD5` | `[M]` | Disables `NON` on current channel. |
| `$16` | `evol_lr` | `$1CEA` | `[M]` | Sets both `EVOL_L` and `EVOL_R`. |
| `$17` | `pmon_off` | `$1CF7` | `[S]` | Disables `PMON` on current channel. |

### 3.4 Lufia 1 Tables, SFX & CPU Handshake
- **Pitch table:** `$1F4A` (12 words, octave base) + `$1F56` `[S]`.
- **FIR presets:** `$1F25` (4 presets × 8 signed bytes) `[M]`.
- **Percussion table:** `$1F62` (11 entries, used when track header byte has bit 7 set) `[S]`.
- **Instrument table:** `$6100` (4 bytes/entry: `ADSR1, ADSR2, tune_frac, tune_int`), resident sample bank `$616C–$E7E4` `[S]`.
- **SFX (`$207F`, `$20FB`):** 4-voice SFX engine on DSP voices `4..7`, 64-entry pointer table at `$05E8` (`0x80 / 2`) `[S]`.
- **CPU handshake (`$0544`):** Writes `$CD`/`$EF` to `$F6`/`$F7` and waits for CPU ack (`0`); main loop dispatches port commands via `$17D7` `[S]`.

---

## 4. Part II — Lufia II (`S2C` at ARAM `$4400`)

### 4.1 Architecture & Header
- **16 Virtual Tracks:** Tracks `0..7` = music; tracks `8..15` = SFX (ducking music voices via `$3D+X` bit 1) `[S]`.
- **Header (`$4400`, 0x50 bytes):**
  - `+$00..02`: `"S2C"` (`53 32 43`), `+$03`: initial Timer 0 reload (`$FA`), `+$04..0F`: song name, `+$10..17`: 8 track-entry bytes (`0x80` = percussion via `$3C10`), `+$19`: initial EDL, `+$20..2F`: 8 LE16 **relative** offsets (added to `$4400`) to playlists.
  - **Playlists:** Big-endian u16 offsets **relative** to `$4400`; `0xFF` terminates `[S]`.

### 4.2 Sequence Command Differences vs Lufia 1 (`$3BA0`)
- **`$00..$7F`, `$80..$EF`, `$F1`, `$F2`, `$F5`, `$F7`, `$F8..$FE`:** Same encoding and semantics as Lufia 1 (`$08D2` instrument table).
- **`$F0` (`lfo_depth`, 3B: `dur, depth`):** Master LFO depth scale (replaces L1's `delay`) `[M]`.
- **`$F3` (`rest`, 2B: `dur`):** Explicit 2-byte rest (KOFF + wait `dur` ticks) `[M]`.
- **`$F4` (`tempo`, 3B: `dur, timer0_reload`):** Sets Timer 0 (`$FA`) reload; `1 tick = val * 0.125 ms` `[M]`.
- **`$F6` (`detune`, 3B: `dur, detune`):** Shortened from 4 bytes (L1) to 3 bytes `[S]`.

### 4.3 Lufia 2 `$FF` Sub-Opcodes (`$3BC8`, `0x00..0x1E`)
- **`$00..$04`:** Same as L1 (`edl`, `efb`, `fir_preset` via `$3FDD`, `eon_on`, `eon_off`).
- **`$05..$07`:** 3-byte NOPs.
- **`$08..$0B`:** `adsr_ar`, `adsr_dr`, `adsr_sl`, `adsr_sr` (fixes L1's `$0D`/`$0E` ADSR2 bug) `[S]`.
- **`$0C` (`write_07d3`, `$39BA`):** Writes arg to `$07D3+X` (init `#$87` at `$3F60`); **never read** anywhere in the driver (write-only legacy field) `[S]`.
- **`$0D..$0F`:** `evol_lr`, `evol_l`, `evol_r` (note reordered vs L1's `0F/10/16`).
- **`$10..$14`:** `noise_clk`, `non_on`, `non_off`, `pmon_on`, `pmon_off`.
- **`$15` (`trem_depth`), `$16` (`vib_depth`), `$17` (`trem_rate`), `$18` (`vib_rate`):** 64 Hz LFO (`$3C93`, Timer 1 `#$7D`) using 128-byte half-sine table `$437A`. Tremolo has a `0x7F` clamp quirk at `$4064` `[M]`.
- **`$19` (`vphase_inv_l`), `$1A` (`vphase_inv_r`), `$1B` (`vphase_normal`):** Inverts voice `VOL_L` / `VOL_R` sign `[M]`.
- **`$1C` (`ephase_inv_l`), `$1D` (`ephase_inv_r`), `$1E` (`ephase_normal`):** Inverts `EVOL_L` / `EVOL_R` sign `[S]`.

### 4.4 Lufia 2 Tables & SFX
- **Pitch table (`$4362/$436E`) & FIR presets (`$3FDD`):** Byte-for-byte identical to Lufia 1 (`$1F4A` and `$1F25`) `[S]`.
- **Percussion table:** `$3C10` (9 entries) `[S]`.
- **SFX:** 143-entry pointer table at `$09D2` (`0x11E / 2`) running on virtual tracks `8..15` (`$3D04`) `[S]`.

---

## 5. Lufia 1 vs Lufia 2 Delta Summary

| Feature | Lufia 1 (`SFC` @ `$2800`) | Lufia 2 (`S2C` @ `$4400`) |
|---|---|---|
| Header size & ptrs | `0x40` B, absolute ARAM ptrs | `0x50` B, relative to `$4400` |
| `$F0` | 3B `delay` | 3B `lfo_depth` |
| `$F3` | 1B NOP | 2B `rest` |
| `$F4` | 1B NOP | 3B `tempo` (Timer 0) |
| `$F6` | 4B `detune` | 3B `detune` |
| `$FF` range | `0x00..0x17` (24 subops) | `0x00..0x1E` (31 subops) |
| `$FF` ADSR | `0B..0E` (`0D/0E` buggy, write ADSR1) | `08..0B` (fixed) |
| LFO / Phase | None | `$FF 15..18` LFO + `$FF 19..1E` phase invert |
| SFX | 4 voices (`4..7`), 64 entries (`$05E8`) | 8 virtual tracks (`8..15`), 143 entries (`$09D2`) |
| Sample bank | Resident `$616C–$E7E4` | Per-song uploads |

---

## 6. Category A–O Completeness Verdicts

- **A (Timing/Tempo):** `Timer 0` (`$2803` in L1, `$4403` / `$F4` in L2), `0.125 ms/tick` `[M]`. **No time signature, meter, or PPQN** exists in either driver `[S]`.
- **B (Notes/Rests/Ties):** `$00..$7F` (4B), `$80..$EF` (1B), `gate==0` rest, `gate>dur` tie `[M]`; L2 adds `$F3` (2B rest) `[M]`.
- **C (Volume/Pan):** `$F1` vol (`0x7F` overflow quirk in L1 `$1E97`), `$F2` pan (`$6D.0` mono override in L1) `[M]`.
- **D (Pitch/Detune):** `$F6` detune (`0x80`=1.0x) `[M]`. **No portamento/pitch-slide or pitch-bend opcode** exists `[S]`.
- **E (Instruments/ADSR):** `$F7` prog (`$6100` / `$08D2`), `$FF` AR/DR/SL/SR (`0B..0E` L1 with `0D/0E` bug; `08..0B` L2) `[M]`/`[S]`.
- **F (LFO):** Absent in L1 `[S]`; L2 has `$F0` master depth + `$FF 15..18` 64 Hz half-sine vibrato/tremolo `[M]`.
- **G (Echo/FIR/Noise/PMON):** `$FF` EDL, EFB, FIR (4 presets), EON, EVOL, NON, noise clock, PMON `[M]`/`[S]`.
- **H (Phase Invert):** Absent in L1 `[S]`; L2 has `$FF 19..1E` voice/echo L/R phase invert `[M]`/`[S]`.
- **I (Loops/Flow):** `$FB` loop start (2-level), `$FC` loop end (`0`=infinite), `$FD` end section, `$FE` end track `[M]`.
- **J–O (Percussion/SFX/ROM/CPU):** `0x80` track bit percussion (`$1F62` / `$3C10`), L1 4-voice SFX (`$05E8`, 64), L2 8-track SFX (`$09D2`, 143), LZ-compressed ROM song blocks (`$8C:A56F+`, `$A7:A1EF+`), `$0544` CPU handshake `[S]`.

---

## 7. Triangulated Measurement Table

| Probe | Command(s) Tested | Static Addr | Mesen 2 MCP Observation | Audio Oracle (spcplay / Mesen WAV) |
|---|---|---|---|---|
| `l1_timing` | `$00..$7F`, tie, rest, `$F0` | `$1A3B`, `$1B56` | KON/KOFF frame-exact @ 9.0 ms/tick (`24*9ms = 216ms = 13 frames`) | `l1_timing.wav`: staccato/tie/rest durations match `216ms`/`432ms` |
| `l1_pitch_detune` | `$F6` (`$80`, `$88`, `$40`) | `$1B6B` | `PITCH`: `$040C` → `$044C` → `$0206` | `l1_pitch_detune.wav`: 1.0x → +107 cents → -1200 cents |
| `l1_vol_pan` | `$F1`, `$F2` (`$6D.0=0`) | `$1B60`, `$22E6` | `VOL`: `(95,95)` → `(125,125)` → `(63,63)` → `(0,95)` → `(95,0)` | `l1_vol_pan_ch0.wav`: L/R RMS tracks hard-L/center/hard-R + echo |
| `l1_adsr` | `$FF 0B..0E` | `$1C36-$1C89` | `ADSR1=$F0` (`AR=0`), `ADSR2=$E0` (proves `0D/0E` bug) | `l1_adsr.wav`: flat hold (no decay/release change) |
| `l1_echo_noise` | `$FF 00..04, 11, 14..16` | `$1BE6-$1CE9` | `EDL=4, EFB=64, EVOL=(64,64), FLG=$10, EON=$01, NON=$01` | Mesen `l1_echo_noise.wav`: `48kHz, peak=31233, rms=8516.5` |
| `l2_lfo` | `$F0`, `$FF 15..18` | `$3C93`, `$437A` | Vib `PITCH=$0E9F..$1181` (30f = 2.00 Hz); Trem `VOL=63..95` | `l2_lfo.wav`: 2.00 Hz f0 & RMS swing (`477..571 Hz`) |
| `l2_misc` | `$F3`, `$F4`, `$FF 19` | `$3791`, `$379A` | `VOL=(-95,95)`, 26 frames/note & 26 frames/rest (`432ms` @ `18ms/tick`) | `l2_tempo_rest_phase.wav`: `432ms` note / `432ms` rest |

---

## 8. Implementation Guide & Open Questions

- **Machine-Readable Tables:** `scratch/lufia/research/opcodes_lufia1.json` and `scratch/lufia/research/opcodes_lufia2.json` encode all 256 first-byte opcodes and all `$FF` sub-opcodes; `python scratch/lufia/research/selfcheck.py` verifies static tables + 35/35 L1 + 63/63 L2 corpus walks.
- **Input Driver Guidance:**
  - Read `SFC` at `$2800` (L1, absolute ptrs) or `S2C` at `$4400` (L2, relative ptrs).
  - Honor `0x80` track entry bit for percussion lookup (`$1F62` / `$3C10`).
  - Use `Timer 0 * 0.125 ms` per tick (no PPQN/meter in format; map to editor ticks with `PPQN=48` display convention if desired).
  - Preserve L1 `$F6` 4-byte width vs L2 `$F6` 3-byte width, and L1 `$F1` `0x7F` overflow quirk when emulating/exporting.
- **Open Questions (`[U]`):**
  1. `27 Underground Market.spc` has load-song at `$16B1` (`-0x12` shift vs `$16C3` in 34/35); exact removed/shortened routine in `$0544..$16B1` not diffed.
  2. ROM LZ compression format for non-literal blocks after byte ~42–47 in `$8C:` (L1) and `$A7:` (L2) not decoded (all 35+63 SPCs already provide decompressed ARAM).
  3. Exact percussion note→pitch/prog mapping behavior on `0x80`-bit tracks (`$1F62` / `$3C10`) was inspected statically, not isolated in a dedicated Mesen probe.

---

## 9. Playlist Transpose Verification Round (2026-11-12)

The `0x80`-bit playlist tokens and multi-section `$FB`/`$FC` loops are now **audio-oracle verified**; the
"+290 cents on track 4" finding that started the round was **not a decoder defect**.

- **Token law measured directly** (`scratch/lufia/research/probe_playlist_transpose.py`, `probe_tr4_structure.py`,
  rendered through the spcplay oracle): a track-0 playlist `[secA][83][secB][secC]` with identical notes gives
  secA = base pitch, secB = **+3 semitones** (257 → 304 Hz), secC/secD = **back to base** — `0x83` = +3,
  applied to the immediately following section only, no persistence. This is exactly what
  `decodeLufiaSpc` implements (one-shot `plTranspose`, reset per `$FD`).
- **Multi-section `$FB`/`$FC`**: static L1 disassembly (`$1A56`/`$1ABD`) and the corrected decode agree —
  both loop frames save playlist pointer + section resume address + transpose, and restore all three on
  loop-back. `"18 Battle #2.spc"` decodes `loop=[384, 9600]` with all 8 tracks reaching 9600.
- **The "+290 cents" was a channel-index mix-up.** spcplay's `-s`/`-m` channel numbers are **1-based**, while
  8Cetra's mute masks are **0-based bit masks**. The round's oracle invocation `--mute 239` soloed
  **track 3** (1-based channel 4), not track 4; 8Cetra's `mute_mask 239` soloed track 4. Tracks 3 and 4 play
  the same section bytes a minor third apart (tr4's playlist carries the `0x83` tokens precisely to lift its
  copies by +3 — the harmony third). Corrected A/B (`--solo 5` vs `mute_mask 239`): 62/63 voiced windows
  within 80 cents, **median +5.7 cents** (residual = `$F6` law rounding, −25 vs −27 cents, plus FFT slop).
  L2 `113 Battle #2` solo pairs: median **0.8–2.8 cents**. Full mixes align equally (full-mix outliers are
  window-level voice dominance, not pitch).
- **spcplay oracle usage note:** `--solo 0` mutes *everything* (channels are 1..8) and yields a silent 1.0 s
  wav; `--mute N` masks are 1-based channel bits. Record this next to the render recipes in docs/175.
- **Footnote (`[U]`):** L1 `$F3/$F4/$F5/$F8/$F9/$FA` all dispatch to the stub at `$19FD` (`INC Y; JMP $1D6D`).
  Reading the dispatch as `SETC/SBC #$F1` (bytes at `$19D5`) implies a 3-byte consume; the compiled opcode
  table (`opcodes_lufia1.json`) records 1-byte NOPs, and a timing probe (`probe_f3_len.py`) was inconclusive
  (an extra low artifact note appears either way). **All 35 L1 songs contain zero occurrences of these
  opcodes**, so the decode length cannot affect playback of the corpus; left as-is.

---

## 10. The note tools' binding in the bridge (2026-11-21)

**The owner's report:** *"we need to fix note editing any such. In Lufia 1's 'Departure' song, I tried
transposing a single note up from the piano roll and the second note moved."* It was a bridge defect, not a
decoder one, and it affected **every** single-note gesture (pitch, time, length, duplicate, split) on every
Lufia song.

- **Why an index is not an identity here.** The piano roll draws the **player timeline**, and this family
  cannot be played as its own bytes, so `Playback::load` hands the Player `lufiaToAkao`'s conversion. That
  conversion is re-timed and its event list is not the model's: it inserts a `0xC2` ReverbOn command at the
  head of an echo-routed track, splits a note's span into `Rest`/`Tie` events from the FF6 delta table, and
  drops commands it cannot speak. `MainWindow::resolveModelEventIndex` therefore resolves a grabbed roll note
  through the **1-based model-event index stamped into the converted Note's unused `target` field** — the
  binding `ninspc_to_akao.cpp` and `suzuki_to_akao.cpp` already stamp. Lufia's bridge stamped nothing, so the
  resolver fell through to "the same index", and in `01 Departure` the roll's first note (key 52, model event
  #6) resolved to **model event #7 — the second note (key 55)**. Nothing refused; the wrong note just moved.
- **The fix** is `lufiaToAkao`'s walk being indexed (`sourceIndex + 1` → `Event::target` on the one emitted
  event that is a Note); rests and ties carry 0. Measured by `tests/lufia_spc.cpp`: **100,670 of 100,670**
  converted notes were unbound across the 35 L1 + 63 L2 SPCs before, **0** after, and **26,385** of them were
  notes the old same-index fallback would have edited wrongly.
- **The resolver refuses instead of guessing** for a source-byte document whose note cannot be bound
  (`resolveModelEventIndex` returns -1 rather than the same index), and the sibling gestures that read
  `selectedEditIndex_` raw (insert-at-selection, the AKAO insert, the single-note keyboard transpose, the
  length/duplicate/split drags, the effect-insert tick) now resolve it too — `modelTickForRollGesture`
  translates a roll tick by the distance from the grabbed note.
- **Verification, on the shipped gesture path.** `--selftest-ui Lufia1SNES/01\ Departure.spc` on the rebuilt
  `build-ui\ui\akseq-qt.exe`: `note drag: pitch drag emitted=1, track 1 model note #6 key 52 -> 53, 1 note(s)
  changed pitch` → PASS; the repeated-pass identity check now finds a binding (`view index 103 → model index
  66`) where it previously reported "not measured"; the real-mouse group drag targets **24 of 24** selected
  notes (19 of 24 before). With the stamp temporarily reverted the same run reports `FAIL: the bridged
  conversion binds no note to the document` — the check fails without the fix.


