# 246 — N64 compact-sequence families: instrument-level vibrato carried into the hub and the S-DSP/N64 engine

**Date:** 2026-12-20 · **Status:** carried for the Rare compact-sequence families; the instrument-tab UI
settings are the named open item (§246.5).

Continues [245](245-n64-vibrato-audit.md). That round's audit found that OoT/MM/SM64 state vibrato in the
**sequence** (carried, and now visible in the Effect Rack's Vibrato tab) while the compact-sequence
families — Conker, GoldenEye 007, Banjo-Kazooie, Banjo-Tooie, DK64 — state it on the **instrument**
(bank). This round carries that instrument LFO into the hub and the N64/S-DSP engine.

## 246.1 The source: `ALInstrument` + Rare's oscillator (measured on the decomp)

The compact players are Rare's `n_csplayer` lineage. Their controller dispatch table
(`__n_cspControls[93]`) has **no vibrato controller**. At a program change `__n_setInstChanState`
copies the instrument's `vibType/vibRate/vibDepth/vibDelay` into the channel state; at note-on the
player calls `initOsc(...)` and posts an oscillator event. The oscillator (`osc.c` in the Conker
decompilation) is:

* **only `vibType == 0x80`** is a vibrato (type 1 is tremolo; other values do nothing);
* `osc_init` returns 0 — no oscillator event — **when `vibDelay == 0`**, so `vibDelay > 0` is required;
* **period** = `259 - vibRate` audio frames at 60 Hz → **rateHz = 60/(259-vibRate)**;
* **depth**: `_depth2Cents(vibDepth) = 1.0309929847717^vibDepth` cents peak →
  **peak-to-peak = 2·1.0309929847717^vibDepth** cents;
* **delay** = `vibDelay << 14` microseconds (**0.016384 s** per unit);
* `osc_update`: a sine `sin(2π·count/period)` of that depth, multiplied into the voice pitch
  (`alCents2Ratio`), restarted for every note-on — so it is a **per-note, per-instrument** oscillator,
  not a track command.

Bank census (instruments with a usable vibrato / all instructions, from the fixture banks, the
same census that fed docs/245 §245.5):

| bank | instruments | vibType 0x80 + delay > 0 | the ones that have it (rate / depth / delay) |
|---|---|---|---|
| Conker BFD | 170 | **0** | — |
| GoldenEye 007 | 75 | **2** | 6: 235/80/20; 20: 240/80/10 |
| Banjo-Kazooie | 86 | **4** | 48: 247/110/15; 55: 247/112/11; 63: 245/90/11; 74: 250/165/1 |
| Banjo-Tooie | 119 | **9** | 48,55,63,73,83,85,86,87,89 (e.g. 55: 247/115/11) |
| DK64 | 95 | **5** | 27: 247/112/11; 44: 247/112/11; 60: 246/70/15; 61: 246/70/15; 76: 247/112/11 |

The census also checked whether a shared sound is claimed by two instruments with DIFFERENT vibrato:
**0** in every bank — so the per-(sound,key) articulation (which is what the hub sees) is a safe owner.

## 246.2 The carry

1. **`play::AkaoArticulation`** (akao_bank.h) gains `instrumentVibratoRateHz`,
   `instrumentVibratoDepthCents` (peak-to-peak), `instrumentVibratoDelaySeconds`. `buildConkerBank`
   (n64_bank.cpp) fills them from `ConkerInstrument::vibrato[4]` = type/rate/depth/delay when
   `type == 0x80 && delay > 0 && 259 - rate > 0`. Zero for every other family (and for the 0-vibrato
   Conker bank) — every pre-existing row keeps its exact behaviour.
2. **`hub::HubInstrument`** gains the same three fields. `projectCommon` copies them from the
   articulation. The hub JSON writes an optional nested `vibrato: {rate_hz, depth_cents,
   delay_seconds}` **only when present** (old hub documents stay byte-identical) and reads it back
   optionally (absent = none).
3. **`SdspEngine`** (the N64 target's engine, via `N64Renderer`, and every other S-DSP plan):
   `NoteOn`/`Voice` carry the instrument's three values; `configure` copies them from the matched
   `HubInstrument` (the note's `instrumentId`); `startNote` copies them onto the new voice; the render
   loop applies, per voice, after `vibratoDelaySeconds × sampleRate` from `voice.startFrame`, a sine
   `sin(2π·rateHz·t)` scaled to `±depthCents/2` (the same cents→step multiply as the track lane). The
   delay restarts at each note-on, exactly like the source oscillator. `SdspVoiceView` gains an
   additive `instrumentVibratoCents` diagnostic (the last frame's offset) so the gate measures the
   offset itself.
4. The Player (PSX SPU) path does **not** read `HubInstrument::vibrato*`; this round's consumer is the
   S-DSP/N64 engine (`N64Renderer` -> `SdspEngine`) — the default target of a compact N64 document.

## 246.3 Verification

* **`tests/n64_playback.cpp` [9c] (fixture-free):** a synthetic `AkaoBank` articulation with GoldenEye
  instrument 20's bytes (rate 60/19 Hz, depth `2·1.0309929847717^80` = 22.99 cents p-p, delay
  `10·0.016384` s):
  * the projection copies all three onto `HubInstrument`, and a `hubScoreToJson` → `hubScoreFromJson`
    round trip preserves them;
  * a one-note plan through `N64Renderer`: `SdspVoiceView::instrumentVibratoCents` swing **22.99
    cents p-p**, **0.000 before the delay**. Without the fields the swing is 0 (the old behaviour:
    the vibrato was simply not played).
* **`tests/n64_banjo2.cpp` (real Banjo-Tooie fixture):** the imported songs' articulation for the
  vibrato instrument (inst 55: rate 247, depth 115, delay 11) carries **5.0 Hz**, **2·1.0309929847717^115
  = 66.9 cents p-p**, **0.180224 s** (vibDelay<<14 µs). 68 checks, 0 failures.
* `ctest -R "^n64_"` (with `AKSEQ_N64_DIR`): 22/22 pass, same two pre-existing SKIPs.
* `psfinfo --n64-import <OoT> 94` unchanged: 32 vibrato commands → 34 model events (docs/245).

## 246.4 The Instrument tab's vibrato strip (the UI half)

The user: "If it's in the instrument then we need vibrato settings in the instrument tab." The Instruments
pane now reads the selected instrument's articulation and, when it has an instrument vibrato (`rate > 0`
or `depth > 0`), shows a **VIBRATO** strip in the header block beside NAME/SOURCE: **RATE (Hz)**,
**DEPTH (cents p-p)**, **DELAY (s)** — each a decimal spin box holding the exact numbers the engine uses.

* `InstrumentPanel::refreshVibratoSection()` fills the three from `AkaoArticulation::instrumentVibrato*`
  using the selected instrument's first sample's articulation. (The grouped N64 model's `program` is the
  layout row, not a bank program, so the sample id travels with the signal like the tuning knobs'.) The
  strip is hidden for every instrument that has none.
* Editing one emits `InstrumentPanel::instrumentVibratoEdited(program, sampleId, rateHz, depthCents,
  delaySeconds)`; the shell copies the current `AkaoBank`, writes the three values on that articulation
  (rate 0..60 Hz, depth 0..2400 cents p-p, delay 0..4 s) and reloads through the same `playback_.load(...)`
  call the tuning edit uses. That reload projects the hub from the edited bank again (the previous hub
  override was consumed and cleared), so the new values reach `HubInstrument::vibrato*` and the engine.
  `instruments_->setBank(edited, ...)` refreshes the pane.
* `vibratoSummary()` is appended to `InstrumentPanel::summary()` as `vibrato="..."` for headless readback.
* Labels/tooltip are in both catalogs (`instrument.vibrato*`); `--locale en|ja --ui-strings` both
  pass 489/489; `--selftest-ui` PASS.

Screenshot (dev build, 2026-12-20): `build-ui\ui\akseq-qt.exe --n64-rom "banjo2n64\spiral mountain -
normal.miniusf" --rail 3 --instrument 8` shows `VIBRATO  RATE (Hz) 5.00  DEPTH (CENTS P-P) 66.90  DELAY
(S) 0.180` for "007 Instrument 55" (source inst 55: 247/115/11). Readback:
`vibrato="vibrato: rate=5.00 Hz depth=66.90 cents-p-p delay=0.180 s"`. GoldenEye's 101 Dam (instruments
21,41,45,49,53,54,58,59,60,63,64) has no vibrato instrument, so its strip is hidden.

## 246.5 Open (`[?]`)

1. **Tremolo (`vibType == 1` / 0x01)** is not carried (the osc law is audible in GoldenEye: 2
   instruments also set tremType).
2. **The Player path** ignores instrument vibrato (only the S-DSP engine applies it this round).
3. **MIDI/SF2 export** does not express the per-instrument LFO (the hub instrument holds it; the
   generic hub exports have no carrier for it yet).
4. **Shared sounds**: the articulation-level owner is correct for the measured banks (0 conflicting
   shared sounds); a future bank with one sound under two different vibrato instruments would need a
   per-note (or per-instrument) owner.
5. The vibrato strip's edit round trip is wired like the tuning knobs but is not exercised by an
   automated gate (the screenshot + `vibrato=` readback verify display and values).
