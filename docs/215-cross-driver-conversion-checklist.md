# Cross-Driver Conversion & Central-Format Checklist (docs/215)

- **Status:** Shipped (Increments 1-2)
- **Key Modules:**
  - [loop_alignment.h](../../core/include/akseq/play/loop_alignment.h)
  - [multisample_bake.h](../../core/include/akseq/hub/multisample_bake.h)
  - [psx_realize.h](../../core/include/akseq/hub/psx_realize.h)
  - [envelope_matrix.h](../../core/include/akseq/hub/envelope_matrix.h)

## Architectural Isolation: Input -> Central Hub -> Output

1. **Lossless Input Projection:** Input drivers project into `HubScore` (`unarrangedBaseHubScore_` in session state) without baking target limits into the source document.
2. **Non-Destructive Target Derivation:**
   - **Adsr Quantization:** Applied dynamically via `SdspEngineConfig::targetDriver` / `psxAdsrFromHubEnvelope` on playback or bake copies without altering the unarranged `HubScore`.
- **Multi-Sample Sequence Baking:** `config::driverSupportsNativeMultisample` (moved to `config/driver.h` in the 2026-12-20 capability audit so the destination table's compile-time check reads the same predicate) keeps multi-region instruments & drum kits intact for native multi-sample targets (`ff8`, `ff9`, `ffx`, `n64`, `gc`, `wii`, `ff3ds`, `ff4ds`, `ctds`, `nds`, `sf2`, `it`, `midi`; the old hub list answered false for ff3ds/ctds), and runs `bakeMultiSampleInstrumentsForTarget(...)` on a derived copy for single-sample drivers (`ff7`, `ff4`, `ff5`, `ff6`, `snes`, `lufia*`, `ct`, `nes`) to allocate `0..127` program slots + deduplicated `HubProgramChange` events.
   - **Monophonic Track Splitting:** `psx_realize` (`splitPolyphonicTracks`) splits overlapping chords onto separate AKAO tracks only for derived target output, recording `realizedTrackToHubTrack`.
   - **Bank Layout Preservation:** `bakeHubMaterialToAkaoBank` records full key-split `BankInstrumentLayout` entries so multi-sample targets retain all key regions.
3. **Hardware-Aligned Loop Resampling:**
   - `alignLoopedPcmForHardwareBlock` aligns both `loopStart` and sample end (`pcm.size()`) to target block granularities (`28` PSX ADPCM, `16` SNES BRR / N64 VADPCM, `14` GC ADPCM4) with 0-cent pitch-locked fallback and zero trailing zero-padding (and no pre-loop attack crossfade smear).
