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
confirmation before writing. The file and folder pickers for these exports use Qt's own dialog
(`DontUseNativeDialog`): the Windows shell Save dialog can raise its "You don't have permission to save in
this location" relocation prompt for an ordinary writable folder such as `C:\temp` before Qt receives any
path. The Qt picker returns the chosen path unchanged and the instrument exporter then performs the actual
write.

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
`library/export_templates/chipsynth_sfc_template.fermatax`. It carries the Save/Slot/GUI version fields and
default modulation routing; marker comments identify the Slot body and where an added vibrato route goes.
The writer fills:

- up to 16 `BA73` sample slots, each with the template's 0x2a0-byte metadata header plus little-endian
  signed 16-bit PCM. Frame count, C4 rate from root key/tuning, loop points, loop flag, original rate and
  the sample envelope fields are patched;
- up to 8 active channels (`512 + 16*i` on, `768 + 16*i` A/D/S/D2/R, `773 + 16*i` sample selector,
  `514/515` key range, `517/518` coarse/fine, `519` volume, `776` pan, `777` echo). Extra key zones beyond
  the eight hardware channel layers are omitted and reported;
- A/D/S/D2 directly from `hub::sdspAdsrFromHubEnvelope`, i.e. the project's established SNES matrix:
  A 0..15, D 0..7, S 0..7, D2 0..31. These are chipsynth's raw rate controls, not milliseconds. The
  extended R control (0..32, slower as it rises) is derived from the lane's release seconds at 16 ms per
  unit and clamped; this is the closest approximation to that non-SNES control;
- vibrato as a 64-step sine on step sequencer STEP3 routed to Voice Detune, with Loop Always, per-note
  reset, internal 125 BPM clock, computed Num/Den/Speed for the source Hz, delay in ms (capped at 255) and
  amount capped to chipsynth's roughly +/-100 cents detune range. The route is appended to the template's
  `30D3` modulation matrix. No route or step parameters are emitted when vibrato is unavailable/disabled.

The chipsynth `.fermatax` schema is proprietary. Its field offsets and parameter ids here come from the
supplied template and the official product GUI schema; generation is covered structurally (XML parses,
sample frame/rate/loop/ADSR bytes, <=16 sample targets, <=8 channel layers, LFO rate), not by an installed
chipsynth host. A real-host load/audition remains the right follow-up if its host rejects a generated
preset or a release/LFO amount needs finer calibration.

## Verification

- `instrument_export` (fixture-free): GM metadata preservation and duplicate bank moves, whole/individual
  SF2 preset table, split SFZ/WAV loop structure and contents, chipsynth BA73 header bytes, SNES ADSR
  quantization, sample/channel limits, computed LFO Hz/delay, and option omissions.
- `gate_instrument_export_dialog` (Qt rendered): fixed 560x438 dialog frame and identical control geometry
  across all three formats in bank and individual scopes; English and Japanese text fits and localizes;
  writes PNGs under `scratch/instrument_export/shots/` for visual review; also pins that the non-native
  save picker returns a `C:\temp\...fermatax` path unchanged on Windows.
- The development UI was also linked as `build-ui/ui/akseq-qt-exportcheck.exe` while another session held
  `akseq-qt.exe` open, then captured the loaded FF7 Instrument tab with the new footer button and header
  Export button.
