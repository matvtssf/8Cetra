# The 2A03 (NES) APU as a music system — the baseline the FF1/FF2/FF3 documents build on

**Documentation only.** Nothing here is implemented, and no product code was touched. This file
records the hardware the three Final Fantasy NES drivers (FF1 1987, FF2 1988, FF3 1990) program,
in the vocabulary this repository already uses for AKAO SNES/PSX (docs/24, docs/27, docs/32), so
that the per-game format documents (36/37/38) and the conversion guide (39) have one place for the
hardware facts instead of repeating them three times.

Evidence tags used by the NES documents (matching the README's legend, with one addition):

| tag | meaning |
|---|---|
| **[V]** | Verified against a cited primary source (NESdev wiki page, disassembly listing). The source is cited inline. |
| **[D]** | **Driver reading** — read out of a disassembly of the game's own sound driver. Evidence about the source system, not a measurement of its output. |
| **[C]** | Community claim — forum/wiki without offsets, second-hand. Must be confirmed before it is relied upon. |
| **[U]** | Unverified/open. Named, with what would settle it. |

Hardware facts below are **[V] https://www.nesdev.org/wiki/APU** unless another page is named. The
FF1/FF2/FF3 games are pure 2A03 — no expansion audio (no VRC6, no FDS, no Namco), so this document
plus the per-game driver formats is the complete sound system of all three.

---

## 1. The five channels at a glance

| channel | registers | what a driver controls | what an importer must model |
|---|---|---|---|
| Pulse 1 | `$4000–$4003` | duty (4 fixed), volume 0–15 or hardware decay, sweep, 11-bit period, length counter | a melodic track whose timbre is one of **4 duty waves**; pitch = `f_CPU/(16·(t+1))` |
| Pulse 2 | `$4004–$4007` | same | same, independent channel |
| Triangle | `$4008–$400B` | 32-step fixed wave, **no volume**, linear counter, timer | a bass track with a **fixed timbre**, 1 octave below a pulse at the same period |
| Noise | `$400C–$400F` | 15-bit LFSR, mode bit, 16-entry period table, volume/envelope | percussion/untuned sound; "pitch" is a 4-bit table index, not a note |
| DMC | `$4010–$4013`, `$4015` | sample address `$C000+A·64`, length `L·16+1` bytes, 16 playback rates, loop flag, direct 7-bit level `$4011` | **one-shot sample playback** — the only native fit for the SNES/PSX sample model |

Pulse/triangle/noise frequencies derive from the CPU clock (`f_CPU` = 1789773 Hz NTSC):

* pulse: `f = f_CPU/(16·(t+1))`, period `t` = 11-bit `$4002|($4003&7)<<8`; `t < 8` silences the
  channel [V] APU.
* triangle: same timer arithmetic but the frequency is **half** a pulse's at the same `t`
  (the wave advances on every CPU cycle, not every second) [V] APU.
* noise: period is entry `P` of a 16-entry CPU-cycle table (NTSC: 4, 8, 16, 32, 64, 96, 128, 160,
  202, 254, 380, 508, 762, 1016, 2034, 4068) [V] APU Noise.

### 1.1 Pulse timbre = duty, and the phase-reset trap

Duty cycles are four fixed waveforms: 12.5%, 25%, 50%, 75% [V] APU. A NES "instrument" for a pulse
channel is therefore **(duty, volume behaviour)** — there is no waveform memory. This is the single
most important fact for sample conversion: **the four duties are four different timbres that must
map to four different SNES samples**, exactly the way the Game Boy's pulse channels already had to
be handled in the GB import (duty 12.5/25/50/75 there too).

Writing `$4003`/`$4007` (which a driver must do to set the high 3 period bits or reload the length
counter) **resets the pulse's phase accumulator and restarts its envelope** [V] APU. This is why
NES drivers implement vibrato by writing **only `$4002`/`$4006` (the low 8 bits)** — the wiki states
it directly: "music effects like vibrato should only write the low period register to avoid a phase
reset click". Any converter that re-derives "writes" from a sequence must keep that split in mind;
and any vibrato deeper than a few cents in the low register alone will be limited by the 8-bit
granularity of the low-register-only writes.

### 1.2 The hardware envelope, and why drivers usually ignore it

The pulse/noise envelope is a divider + 4-bit decay counter: decay from 15 to 0, one step every
`V+1` quarter-frame clocks (the quarter-frame clock is ≈240 Hz NTSC), with an optional loop flag;
or constant volume (`C` flag) where the driver writes the 4-bit level itself [V] APU Envelope. Full
decay time is therefore `(V+1)·15/240 s ≈ (V+1)/16 s` [V, derived].

A music driver that wants shaped notes (fast attacks, sustained pads) sets **constant volume** and
writes the 4-bit level from software every frame — the hardware decay is a one-shape downward saw
and cannot make an attack. The per-game documents (36/37/38) record what each FF driver actually
does; the conversion consequence (NES software volume envelopes → AKAO articulation ADSR or
sequence-level fades) is in docs/39.

The triangle channel has **no volume at all** — the only ways to quiet it are stopping the timer or
the linear counter [V] APU. Its "expression" in music comes from the arrangement, not the channel.

### 1.3 Sweep: hardware pitch slides with quirks

`$4001/$4005` = `EPPP NSSS`: enable, divider period, negate, shift. The sweep updates the period
every half-frame (≈120 Hz) toward a target `t ± (t >> S)`, with two mute conditions that matter for
transcription: the channel is muted whenever `t < 8`, and whenever the *target* period exceeds
`$7FF` — even when the sweep is disabled [V] APU Sweep. Pulse 1's negated change is one greater than
pulse 2's (ones'- vs two's-complement adders) [V] APU Sweep. FF3's drums use pitch drops; whether
they use the sweep unit or software stepping is a per-game question (docs/38).

### 1.4 Noise: an LFSR, not a pitch

15-bit LFSR; feedback taps bit 0 with bit 1 (mode 0: 32767-step sequence) or bit 6 (mode 1: a 93- or
31-step loop — "periodic noise", a buzzy near-tone) [V] APU Noise. The 93-step sequence is ≈50 cents
sharp of A440 at its nominal pitch [V] APU Noise. The mixer silences the channel's output whenever
LFSR bit 0 is 1 [V] APU Noise, which is why NES noise sounds thin. For conversion: noise percussion
maps to **noise-capable samples on the SNES** (the S-DSP has a noise mode) or to dedicated drum
samples — the per-game docs record which the driver's data implies.

### 1.5 DPCM/DMC: the fifth channel, and the one that fits the target system natively

[V] https://www.nesdev.org/wiki/APU_DMC unless noted.

* Output is a 7-bit counter; each sample bit steps it **±2**, clamping at 0 and 126.
* The counter **keeps its value between samples** — the channel always outputs the counter, enabled
  or not. `$4011` writes it directly (7 bits, 0–127; the wiki's own examples treat `$4011` as the
  level register).
* Playback: bytes are fetched from `$C000 + A·64` (`$4012`), for `L·16 + 1` bytes (`$4013`), bits
  consumed LSB first, at one of 16 rates (`$4010` low nibble). NTSC rates run **4181.7 Hz
  (rate `$0`, 428 CPU cycles/bit) up to 33143.9 Hz (rate `$F`, 54 cycles/bit)** — all far above
  musical pitch; DPCM on NES is percussion/SFX, never a tuned instrument at these rates.
* Restart semantics matter to any driver transcription: writing `$4015` with the D bit set
  restarts a sample **only if the bytes-remaining counter is 0**; to guarantee a restart a driver
  must clear the bit, then set it [V] APU/`$4015`.
* The non-linear mixer makes a high DPCM counter level **attenuate the triangle and noise
  channels** [V] APU ("Other Uses") — a loud drum hit momentarily ducks the bass. This is part of
  the FF3 drum sound; see docs/38 §DPCM and docs/39 §4.
* The mixer's exact laws, and the output filter chain that follows the DACs [V]
  https://www.nesdev.org/wiki/APU_Mixer: `tnd_out = 159.79/((1/((tri/8227)+(noise/12241)+
  (dmc/22638)))+100)` (dmc 0–127, others 0–15), followed by a first-order **high-pass at 90 Hz**,
  another first-order **high-pass at 440 Hz**, and a first-order **low-pass at 14 kHz** (the
  Famicom has only a 37 Hz high-pass before its RF modulator). These are the components the FF3
  kick synthesis must reproduce (docs/39 §5).

---

## 2. Timing: what clocks a NES music driver

The APU's frame counter supplies ≈240/120/60 Hz clocks (4-step sequence) to the envelope, sweep,
length and linear counters, independently of the PPU [V] APU/Frame Counter. But a *music* driver's
sequence tick is almost always **the NMI (vblank) interrupt at 60.0988 Hz NTSC**, with a software
frame counter making a tick every N frames for slower tempos; the frame counter can be put into
"external sync" mode so the APU's hardware envelope clocks align to that same NMI [V] APU. Tempo
therefore quantises to 1/60-second units, and every FF NES driver's tempo encoding is a frame
division of some kind — the per-game docs (36/37/38) record each one exactly. The NTSC vblank/NMI
rate is **60.0988 Hz** (per the NESdev cycle reference chart; the PAL figure is 50.0070 Hz), so any
NES driver's tempo granularity is bounded below by 1/60-second units.

---

## 3. What the 2A03 has that the SNES/PSX target does not — and the reverse

This is the bridge table the conversion guide (docs/39) works from. NES column [V] per §1; AKAO
column [V] docs/24, docs/12, docs/32.

| 2A03 (NES) | AKAO SNES/PSX target | conversion shape |
|---|---|---|
| Fixed waveforms: 4 duties, 1 triangle, noise | BRR/SPU samples, any waveform | duty/tri/noise → **sample selection** (the GB-import pattern) |
| No per-note volume on triangle | per-voice ADSR + expression | triangle stays a fixed-level sample; expression comes from the arrangement |
| Volume 0–15, 4-bit, per channel | volume 0–127 per voice ×128 expression | scale ×~8.5; fine dynamics live in the sample |
| No panning (mono output pin pair) | per-voice pan + echo | everything centred; no panbrello can exist |
| No hardware LFO of any kind | driver LFOs (FF4 `D8`, FF7 `B4`) | NES vibrato/tremolo are **software** in the FF drivers; docs/32's schema takes them as rows |
| Hardware sweep unit (period steps at 120 Hz) | `D6`/`A4` pitch slide opcodes | maps naturally to slide opcodes |
| DPCM one-shot samples at 4–33 kHz | BRR one-shots, arbitrary rates | the native fit; FF3's drums are this (docs/38) |
| Non-linear mixer, TND ducking | linear-ish S-DSP/SPU mix | loud-DPCM ducking is **lost** unless modelled (docs/39 §4) |

Two asymmetries worth stating plainly:

1. **The NES has no pan and no pan-LFO of any kind.** "Panbrello" cannot exist by construction —
   the output is mono. This answers the standing question; docs/39 §3 records it as a schema row of
   `not_expressible` in the *source* direction.
2. **The NES has no hardware vibrato/tremolo at all.** Every FF1–FF3 vibrato or tremolo is driver
   software on a 60 Hz budget, which is why the per-game modulator sections (36 §6, 37 §6, 38 §6)
   read like programs, not register maps — and why their rates quantise to frame multiples, unlike
   the FF4/FF7 drivers' LFO clocks (docs/32 §2).

---

## 4. Sources

* https://www.nesdev.org/wiki/APU — channel overview, registers, pulse frequency law, duty shapes,
  phase-reset caution, frame counter, mixer note about DPCM-vs-triangle attenuation.
* https://www.nesdev.org/wiki/APU_Pulse, /wiki/APU_Triangle, /wiki/APU_Noise, /wiki/APU_Envelope,
  /wiki/APU_Sweep, /wiki/APU_Length_Counter, /wiki/APU_Frame_Counter, /wiki/APU_DMC — the sub-unit
  details quoted above (noise period table, envelope divider, sweep muting, DMC rate table).
* Per-game driver facts: docs/36 (FF1), docs/37 (FF2), docs/38 (FF3), conversion: docs/39.
