# 173 — N64 input/output driver audit against the USF oracle: bends, portamento, rates, envelopes

**Status: executed 2026-11-10, the 3:20AM round.** The user's commission: *"audit the N64 input and output
drivers completely. I want correct samples used, correct sample looping, correct ADSRs set, etc. You may
have to add on to the SNES > PSX ADSR matrix. Utilize the USF MCP in the scratch folder as your oracle. try
to find sound effect sequences (most are there but I am noticing a lot of them have bad sample rates set for
sounds, though things like Zelda and Mario voice samples seem to be OK). We are missing pitch bends too."*

Commits: `66b20ee3` (the bend carry), `0bc7cda5` (the portamento carry + the SFX probe + corpus pins), and
the envelope increment this document closes. Oracle evidence under `scratch/n64/work/audit-bends/`
(20 s HLE renders + JSON state for Lon Lon Ranch and SM64 Title Theme, `pitch_ab.py`).

---

## 173.1 The audit grid, and what each cell measured

| target | method | verdict |
|---|---|---|
| (a) samples used | docs/171 §171.6a's `adpcm_coded_events` byte-match (1696/1696 blocks) + today's render A/B | **correct** (melodic median 0.29 c against the oracle, reconfirmed below) |
| (b) sample looping | oracle `SETLOOP2` addresses (5 distinct payloads looped in 20 s) vs our 98/98 looped uses over 8 payloads | **correct**; residuals named (worst loop-length 47 cents, reported, not folded into pitch); the song-level loop pair (G6/N3) stays open from docs/171 |
| (c) ADSRs | per-segment wanted-vs-chosen fit ratios added to the bank report; measured on real sets | **two defects found and fixed** (§173.4); one SPU range ceiling named |
| (d) SFX sample rates | corpus sweep over all 1,437 OoT rows + the pitch-fold law per bank row | **rates were never the defect** (14/14 folds exact); the defects were dropped bends (§173.2) and dropped portamento (§173.3) |
| (e) pitch bends | the import's own counters + the oracle's per-voice sweeps | **every bend was dropped** — the round's largest defect (§173.2) |

## 173.2 The bend carry (`66b20ee3`)

The import counted every `bend`/`bendfine`/`freqscale` command into `pitchBendEvents` and added that count
to `droppedEvents` — not one bend reached the model (docs/167's gap G5/P5, written as a permanent drop).
The corpus says otherwise: OoT music carries 2,866 CHAN `bend` commands; seq 47 (Lon Lon Ranch) alone
carries 3,135 bend/bendfine/freqscale commands; and the USF oracle's per-voice `RESAMPLE2` events show
Lon Lon's voices sweeping **700–1400 cents in single steps, 45–112 moves >3 cents per voice over 20 s** —
the sweeps were rendered at the un-bent pitch.

The carrier is the Player's two PERSISTENT absolute pitch registers — `0xC0 Transpose` (whole semitones) +
`0xD8 Tuning` (absolute residual, 9.375-cent grid, worst 4.7-cent rounding) — because the source state is
ONE channel register (`channel->freqScale`, decomp `seqplayer.c:1391/:1398/:1405`: `bend` writes 2^(v/127),
`bendfine` 2^(v/762), `freqscale` v/32768, replacing until the next command), while the `0xA4` slide is
cleared at every note-on and would drop state the engine keeps. Layer `bendfine` (0xCE) is the same one
scope down (`layer->bend`, `seqplayer.c:840/:1033`) and composes additively in semitones; both scopes are
recorded as absolute-replace timelines and merged per track. Export (`n64_seq_write.cpp`) carries model
`0xC0`/`0xD8` back as one static bend (v = round(127·st/12), the ABI's own table) or a `freqscale` beyond
one octave; a carried bend round-trips exactly (`round(127·(12·v/127)/12) == v`).

**Measured:** Lon Lon Ranch dropped events **3,148 → 13**; 3,135 sites carried as 4,826 model events;
render A/B vs the oracle WAV (onset-aligned within 96 ms): energy-weighted best-fit log-frequency shift
**median +0 cents**, 60.7% of energy within ±50 cents. The SM64 control failed onset alignment (1,888 ms)
and is not interpretable — not cited as a pass.

## 173.3 The portamento carry, and why SFX sounded like "bad sample rates" (`0bc7cda5`)

The new corpus sweep (in `tests/n64_sfx.cpp`, all rows, sequence-only decodes) measured what actually tunes
the SFX scripts: **bend sites 6, portamento 1,229, vibrato 317, adsr 955 across 1,425 decoded rows** —
portamento dominates two orders of magnitude, with modes special-1 ×716 and special-5 ×285 (the
"glide INTO the note" family, `seqplayer.c:951-1014`). A static render of a gliding SFX sits at the
written pitch while the engine sits near the TARGET pitch for most of the note's life — a constant large
pitch error that reads exactly as "bad sample rates", and voices (no portamento) are fine: the user's
complaint shape.

The carry (layer scope): `0xC7` arms {mode, target, time}; every following note emits a glide — modes
1/3/5 through the same registers as the bends (`0xC0 {written+delta}` jumps to `portamentoTargetNote`, one
`0xA4 {length, −delta}` ramps home, the offset ends at the glide's own end tick); modes 2/4 glide away
from the written note as a plain ramp; mode 5 re-targets the previous note (the engine's chaining law).
The delta is exact on the model's basis (target and note carry the same transpositions,
`seqplayer.c:796-800` vs `:898`); the length is the decomp speed law (special:
`delay·time·0x7F00/0x800000` ticks, tempo-free; non-special: `ceil(0.744·time)` updates at 180 Hz at the
tempo in force). The ramp is linear where the engine's is the bend table's convex curve — endpoints
exact, shape named. A bend command at the glide's own tick would fight the ramp's step cues; the bend
wins and the glide is counted (`portamentoCutShort`).

`psfinfo --n64-sfx <set> <row|index> [out.wav] [seconds]` decodes ONE catalogue row through the ordinary
importer (pitch facts + bank rows' stored rate/unity key) and renders it through the same route as
`--n64-render`. Measured: `SFX_ENGINE_player_023` carried **0** pitch events before, **6** register writes
now, and renders audibly (RMS 310 → 409 — the glide starts add the energy).

## 173.4 The envelope audit: two defects and one ceiling

The bank report now measures each envelope fit per segment (attack/decay/release: chosen/wanted ratio,
plus wanted/chosen seconds for the worst). On Lon Lon Ranch the 9 rows measured:

1. **Two scripts decay to silence** (sustain level 0). The PSX sustain nibble cannot express silence, and
   the decay/release candidate tables collapsed to all-zeros, so `nearestByRatio` returned the fastest
   shift with an INFINITE error — a long decay snapped to near-instant. Fixed: the candidate ladders use
   a level-1.0 stand-in so the decay TIME still fits; the mapping holds the 0x800 floor until release and
   the report names it per row count.
2. **Seven scripts fade for 136.25 s** (wanted) vs the PSX decay field's slowest 0.16 s — 854× off. The
   chip's SUSTAIN segment is a full ramp (decreasing mode, 5-bit shift, decrement 8..5 per 2^(shift−11)
   samples — `chip/spu_adsr.cpp` Ramp), so fades whose sustain is NEAR SILENCE (≤ 0.25) now map to a
   **decreasing-sustain ramp** fitted from a 128-rate ladder (0.09 s … 15,222 s range); the decay field
   hands over at the peak. Measured on Lon Lon: 7 ramps. Half-level holds (the `n64_bank` fixture's 0.5)
   keep the held-decay approximation — a decreasing SPU sustain always ramps to zero and would run past
   the script's hold level, and the fixture pins that distinction (`envelopeFadeRamps == 0` there).
3. **The named ceiling**: a script that fades slowly to a HIGHER hold (sustain > 0.25) has no exact PSX
   home — the SPU cannot "ramp then stop at a level". The report states the miss per build (segment,
   ratio, script vs chosen seconds) instead of a bare saturated count.

The user's "add on to the SNES > PSX ADSR matrix": the N64 conversion is time-based (physical seconds via
`psx_envelope_law.h`), not SNES-GAIN-based, so the matrix's 32-entry GAIN tables do not apply directly;
what this round added to the shared-knowledge side is the measured mapping set above (silent-sustain
floor, near-silence fade ramps, the 2 s decay-field ceiling) and per-segment fit reporting that makes
any future matrix row measurable.

## 173.5 Verification

* `tests/n64_import` **562/0** — new section [11]: channel + layer scope, the 2^(v/127)-not-2^(v/128)
  discriminator, the no-op law (a redundant state write is skipped), the layer composition (the layer
  contribution survives later channel bends), and fixture C's portamento glide (0xC0{7} + 0xA4{55,−7} +
  the restore at tick 59, from the decomp law).
* `tests/n64_write` **93/0** — new round-trip pin: `0xC0 {6}` + `0xD8 {2}` decode back as `0xD3`
  operands 64 then 65 (the exactness identity).
* `tests/n64_output` **94/0**, `tests/n64_bank` **372/0** (the fixture pins the half-level-hold/fade-ramp
  split), `tests/n64_sfx` **PASS with fixtures** (corpus sweep, fold-law pins, mode histogram).
* Full tree builds zero-warning; the full `ctest` run and the dist repackage are recorded in the commit
  that closes this round.
* What the checks catch if the carries are absent: [11]'s 0xC0/0xD8/0xA4 assertions count 0 events; the
  round-trip pin's decoded operands do not exist; the corpus sweep's per-row glide totals go to 0;
  `psfinfo --n64-sfx` prints 0 model events for every engine row.

## 173.6 Open (`[?]`)

1. **Volume unity** (docs/171 §171.2d): the −12.04 dB Player-wide defect is untouched here — it rebaselines
   every amplitude pin and needs its own increment.
2. **Vibrato** (317 SFX sites; the OoT/MM byte→rate/depth law is still unstated) and the **drum attack
   character** question from docs/171.
3. **SM64 SFX portamento law** (docs/165 §7.6's own speed constants) — the corpus tally is OoT-side; SM64's
   624 soundref rows keep the counted approximation until their law is measured.
4. **The song-level loop pair (G6/N3)** and the **tempo map** deviation (docs/171 §171.6's 78–119 vs ~172
   BPM), untouched here.
5. **A/B method note**: `pitch_ab.py`'s per-window best-fit shift mixes instruments in polyphonic renders
   (windows of ±150–180 cents appear in aligned passages); the median-0 verdict is the robust statistic.
   A control that fails onset alignment must not be cited either way.
