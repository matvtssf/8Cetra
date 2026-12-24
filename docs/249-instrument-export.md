# Instrument bank / single-instrument export

## Entry points

- The Instrument tab's header **Export...** button exports the selected row.
- **Export Full Bank...** sits below the instrument list and exports every model row.
- Both open the same fixed **Export Instruments** modal and differ only in scope. Its rows never change
  position or size between formats: the scope, format, closest-ADSR option, vibrato/LFO option, format
  note, limit note and button strip each occupy a fixed slot. English and Japanese are covered by the
  rendered-layout gate.

Formats: SoundFont 2 (`.sf2`), split SFZ 2 with WAV samples (`.sfz`), and chipsynth SFC (`.fermatax`).
Bulk chipsynth and bulk SFZ ask for an output directory and write one file per instrument. A single SFZ
writes its samples to a sibling `<name>.samples/` directory. Existing same-named bulk outputs trigger a
confirmation before writing. The file and folder pickers use the platform's native OS shell dialogs
(matching `io_dialogs.cpp` and `shell.cpp`), and the exporter converts UTF-8 paths losslessly, refuses to
overwrite the template itself, and reports the destination path and OS error if a write fails.

## What the source carries

The panel's edited `InstrumentModel` is the authority for names, regions, drum records, per-region
envelopes, volume/pan/reverb and General MIDI metadata. The loaded `AkaoBank` supplies decoded source PCM
and each articulation's hard-coded envelope and instrument vibrato (`instrumentVibratoRateHz`,
`DepthCents`, `DelaySeconds`).

### General MIDI placement

Saved melodic `(generalMidiBank, generalMidiPatch)` pairs are reserved first and written unchanged. If two
instruments claim the same pair, the earlier row keeps it; the later row keeps the patch and moves to the
next free bank 0..127. If every bank is occupied, the next free patch is used. Unmapped melodic rows use
their Akao program number when free. Drums use SF2 bank 128 with unique sequential kit programs. SF2
presets are emitted in bank/program order. SFZ files carry the resolved placement in their file name and
header comments (one file per instrument does not need competing preset numbers).

## Format details

### SF2

The dedicated instrument writer emits PCM16 mono samples, `smpl`/`sm24`, sample headers, one SF2 instrument
per key zone, and one preset per model instrument. Each zone carries its own key range, root/tuning,
loop mode, volume/pan, envelope generators and (when enabled) vibrato LFO generators. The envelope is the
physical lane from `hubEnvelopeFromPsxAdsr`, written through standard SF2 timecents/centibel generators.
Instrument vibrato uses SF2's dedicated `vibLfoToPitch`, `delayVibLFO` and `freqVibLFO` generators, with
peak depth = half the source peak-to-peak depth (SF2 clamps a generator to +/-1200 cents).

### SFZ + WAV

WAV files are mono 16-bit PCM with `smpl` loop points where the source loops. Each zone has `pitch_keycenter`,
`transpose`/`tune`, loop mode, volume, pan and standard `ampeg_attack/decay/sustain/release` opcodes. The
source oscillator maps to `pitchlfo_freq`, `pitchlfo_depth` (peak cents), `pitchlfo_delay`, sine wave.
Bulk export writes shared WAV assets once under `samples/`; each `.sfz` is separately usable by pointing
it at that sibling directory.

### chipsynth SFC

The user-supplied root template was reduced, without its factory sample audio, to
`library/samples/chipsynth_sfc_template.fermatax` (configured with `midi_mode="1" poly="8"` so key-split
layers play polyphonically). Marker comments identify the Slot parameters (`<!--AKSEQ_SFC_PARAMS-->`),
targets (`<!--AKSEQ_SFC_TARGETS-->`), and where an added vibrato route goes (`__AKSEQ_SFC_ROUTING__`).
The writer emits uppercase hex matching Plogue's own presets and fills:

- all 16 `BA73|00..15` sample slots (empty `size="0"` placeholders for unused slots). Each populated
  slot has a `0x2A0`-byte TLV header (`u32 values[128]` at `0x20`, parallel `u8 tagIds[128]` at `0x220`)
  plus little-endian signed 16-bit PCM. Payloads `>= 32768` bytes use `<CustomDataLarge>` (chipsynth SFC
  crashes with heap corruption if a large sample is placed in `<CustomData>`). Loop enable is controlled
  by the presence of tags `0x03`/`0x04` (omitted for unlooped samples); tag `0xFA = 2` selects custom C4
  rate mode using tag `0xFC` (`1024..999999` Hz per `gui_sample.xml`); tags `0xF0..0xF4` carry A/D/S/D2/R;
- all 15 `575A|00..14` wave slots, 4 `C665|00..03` curve slots, `7E87|00` (`ARAM: XX%`), and `7E87|02`
  (one `filename=...;loaded=1;size=<brrBytes>&#x0A;` line per populated sample slot);
- up to 8 active channels (`512 + 16*i` on, `768 + 16*i` A/D/S/D2/R, `773 + 16*i` sample selector,
  `514/515` key range, `517/518` coarse/fine, `519` volume, `776` pan, `777 + 16*i` echo). Extra key zones
  beyond the eight hardware channel layers are omitted and reported;
- A/D/S/D2 from `hub::sdspAdsrFromHubEnvelope`, inverted where chipsynth SFC turns S-DSP hardware
  rates into time controls: `A = 15 - ar` (0 = instant, 15 = slowest), `D = 7 - dr` (0 = fastest,
  7 = slowest), `S = sl` (0 = 1/8, 7 = full sustain, unchanged), and `D2 = 31 - sr` (0 = fastest,
  31 = infinite hold). The extended R control (0..32, slower as it rises) is derived from the lane's
  release seconds at 16 ms per unit and clamped; this is the closest approximation to that non-SNES
  control. Neutral defaults (when envelope export is off) are `A=0, D=7, S=7, D2=31, R=0`;
- vibrato as a 64-step sine on step sequencer STEP3 routed to Voice Detune, with Loop Always, per-note
  reset, internal 125 BPM clock, computed Num/Den/Speed for the source Hz, delay in ms (capped at 255) and
  amount capped to chipsynth's roughly +/-100 cents detune range. The route is appended to the template's
  `30D3` modulation matrix. No route or step parameters are emitted when vibrato is unavailable/disabled;
- **Include full MIDI CC matrix (CC7/CC11/CC72-93)** (default **off**): when unchecked, only
  `STEP0 + CC1 -> Voice Detune` (matching Plogue's `default.fermatax`) is written so presets play
  immediately at full volume while native `CC7`/`CC10` still work via `chipsynth SFC.bank.xml`. When
  checked, the template's full Poly-Timbral `CC7`/`CC11`/`CC10`/`CC72-93`/`CC110` routes and
  `STEP0`/`STEP1`/`STEP2` parameters are preserved between `__AKSEQ_SFC_CC_BEGIN__` and
  `__AKSEQ_SFC_CC_END__` (requires MIDI `CC7` and `CC11` > 0 to sound).

The chipsynth `.fermatax` schema is proprietary. Its field offsets and parameter ids here come from the
supplied template and the official product GUI schema; generation is covered structurally (XML parses,
sample frame/rate/loop/ADSR bytes, <=16 sample targets, <=8 channel layers, LFO rate), not by an installed
chipsynth host. A real-host load/audition remains the right follow-up if its host rejects a generated
preset or a release/LFO amount needs finer calibration.

## Verification

- `instrument_export` (fixture-free): GM metadata preservation and duplicate bank moves, whole/individual
  SF2 preset table, split SFZ/WAV loop structure and contents, chipsynth BA73 header bytes, SNES ADSR
  quantization, sample/channel limits, computed LFO Hz/delay, and option omissions.
- `gate_instrument_export_dialog` (Qt rendered): fixed 560x468 dialog frame and identical control geometry
  across all three formats in bank and individual scopes (CC-matrix checkbox enabled only for SFC, default
  off); English and Japanese text fits and localizes;
  writes PNGs under `scratch/instrument_export/shots/` for visual review.
- The development UI was also linked as `build-ui/ui/akseq-qt-exportcheck.exe` while another session held
  `akseq-qt.exe` open, then captured the loaded FF7 Instrument tab with the new footer button and header
  Export button.
