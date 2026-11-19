# Cross-System Unified ADSR Matrix (docs/214)

- **Status:** Shipped (Increment 1)
- **Header / Implementation:** [envelope_matrix.h](../../core/include/akseq/hub/envelope_matrix.h), [envelope_matrix.cpp](../../core/src/hub/envelope_matrix.cpp)
- **Tests:** [envelope_matrix.cpp](../../tests/envelope_matrix.cpp)

## Pivot Design: Neutral `HubAdsrLane`

Every hardware sound driver quantizes envelope contours onto its own discrete register law. Instead of hardcoding pairwise hacks between drivers, all six hardware families pivot through physical `akseq::hub::HubAdsrLane` units (`attackSeconds`, `exponentialAttack`, `decaySeconds`, `sustainLevel`, `sustainDecaySeconds`, `releaseSeconds`):

| System | Enum | Law Source | Notes / Physical Constraints |
|---|---|---|---|
| FF4 GAIN | `Ff4Gain` | `chip::snes::gainDecayToSilenceMs` ($02E1) | No attack stage; drops attack > 5 ms (`droppedAttack`); folds low sustain levels (`< 0.90`) into GAIN decrease (`sustainLevelFolded`). Release uses 8 ms hardware KOFF. |
| SNES S-DSP ADSR | `SnesSdspAdsr` | `chip::SdspEnvelope` at 32 kHz (`AR`/`DR`/`SL`/`SR`) + `gainDecayToSilenceMs` | `SL = (sl + 1) / 8.0`. Hardware KOFF fixes release at `256 / 32000 = 0.008 s`. |
| PSX SPU ADSR | `PsxSpuAdsr` | `projectEnvelopeToPsx` + `play::measurePsxEnvelope` | Matches `AR`/`DR`/`SL`/`RR` + 7-bit exponential decrease `SR` via `kPsxSustainModeExponentialDecrease`. |
| NDS Nitro ADSR | `NdsNitroAdsr` | `codec::nds::attackMs`, `decayMs`, `releaseDb40Ms` | Square amplitude sustain law `sustainLevel = (s / 127)^2`; release calibrated to -40 dB anchor. |
| GC / Wii JAudio RBNK | `GcWiiJaudio` | Measured release table (`127/127/127/120..127` -> 45.3..1.31 ms) + Nitro fallback | Preserves exact hardware release for measured tuple; maps non-127 RBNK envelopes through Nitro-lineage approximation and reports it explicitly. |
| N64 Audio ADSR | `N64Adsr` | Continuous physical segment seconds | Retains unquantized `HubAdsrLane` timing cleanly; `N64RendererConfig::releaseScale` remains a runtime target knob. |

## Runtime & Export Consumers

- **Live Playback Simulation (`SdspEngine`)**: `SdspEngineConfig::targetDriver` applies `hub::quantizeHubEnvelopeForTarget(rawLane, config_.targetDriver)` during scheduling whenever the selected output driver differs from `schedule_.sourceDriver`.
- **GC / Wii Import & Cross-Bank Baking (`wii_import.cpp`, `gc_bake_to_psx.cpp`)**: Wii RBNK envelopes populate `HubAdsrLane` and `psxAdsrFromHubEnvelope` drives baked `AkaoBank` ADSR fields instead of falling back to `kTransparentAdsr`.
