# Cross-System Unified ADSR Matrix (docs/214)

- **Status:** Shipped (Increment 1)
- **Header / Implementation:** [envelope_matrix.h](../../core/include/akseq/hub/envelope_matrix.h), [envelope_matrix.cpp](../../core/src/hub/envelope_matrix.cpp)
- **Tests:** [envelope_matrix.cpp](../../tests/envelope_matrix.cpp)

## Pivot Design: Neutral `HubAdsrLane`

Every hardware sound driver quantizes envelope contours onto its own discrete register law. Instead of hardcoding pairwise hacks between drivers, all seven hardware families pivot through physical `akseq::hub::HubAdsrLane` units (`attackSeconds`, `exponentialAttack`, `decaySeconds`, `sustainLevel`, `sustainDecaySeconds`, `releaseSeconds`):

| System | Enum | Law Source | Notes / Physical Constraints |
|---|---|---|---|
| FF4 GAIN | `Ff4Gain` | `chip::snes::gainDecayToSilenceMs` ($02E1) | No attack stage; drops attack > 5 ms (`droppedAttack`); folds low sustain levels (`< 0.90`) into GAIN decrease (`sustainLevelFolded`). Release uses 8 ms hardware KOFF. |
| SNES S-DSP ADSR | `SnesSdspAdsr` | `chip::SdspEnvelope` at 32 kHz (`AR`/`DR`/`SL`/`SR`) + `gainDecayToSilenceMs` | `SL = (sl + 1) / 8.0`. Hardware KOFF fixes release at `256 / 32000 = 0.008 s`. |
| PSX SPU ADSR | `PsxSpuAdsr` | `projectEnvelopeToPsx` + `play::measurePsxEnvelope` | Matches `AR`/`DR`/`SL`/`RR` + 7-bit exponential decrease `SR` via `kPsxSustainModeExponentialDecrease`. |
| NDS Nitro ADSR | `NdsNitroAdsr` | `codec::nds::attackMs`, `decayMs`, `releaseDb40Ms` | Square amplitude sustain law `sustainLevel = (s / 127)^2`; release calibrated to -40 dB anchor. |
| GC / Wii JAudio RBNK | `GcWiiJaudio` | Measured release table (`127/127/127/120..127` -> 45.3..1.31 ms) + Nitro fallback | Preserves exact hardware release for measured tuple; maps non-127 RBNK envelopes through Nitro-lineage approximation and reports it explicitly. |
| N64 Audio ADSR | `N64Adsr` | `N64AdsrParams` (`Zelda64 adsrDecayIndex 0..255 @ 60 Hz` / `SM64 releaseRate 0..255 @ 240 Hz`), 240 Hz A/D ticks, 15-bit sustain `0..32767` | Linear constant-slope release (`linearRelease = true`), `N64RendererConfig::releaseScale = 1.0`. Supersedes the S-DSP GAIN exponential workaround (`docs/199`). |
| Genesis YM2612 ADSR | `Ym2612Adsr` | `chip::ym2612` rate law (`core/include/akseq/chip/ym2612_eg.h`), shared with `GenesisRenderer` | The chip has four independent operator envelopes; the matrix row is one operator's envelope. `AR`/`DR`/`SR` 0..31, `SL` 0..15 attenuation (32 env units = 3 dB; SL 15 is near silence), `RR` 0..15. The conversions use keycode 0 / rate scaling 0; the renderer still applies each note's key scaling. A rate-0 stage clamps to the 60 s hub floor; `SR = 0` is a held sustain (`sustainDecaySeconds = 0`). |

## N64 Live RDRAM Remeasurement (`NUS-CZLE-USA.usflib` @ `0x1A7940`)

Live `adsrDecayTable[256]` (32-bit floats in RDRAM) and SM64 `releaseRate * 24 @ 240 Hz` measurements:

- **Bug fixed in `n64_bank.cpp` (`ootDecayIndexReleaseSeconds`)**: Tail indices `251..255` had been inverted (`kTail[255 - idx]`), swapping `251` (`12.50 ms`) and `255` (`4.17 ms`). Now shared through `n64OotDecayIndexScaleInv`:
  - `0` -> hold (`+inf`, mapped to `60.0 s` finite hub floor)
  - `1..15` -> `60 * (23 - idx)` (`22.000 s` .. `8.000 s`)
  - `16..127` -> `4 * (143 - idx)` (`8.467 s` .. `1.067 s`)
  - `128..250` -> `251 - idx` (`2.050 s` .. `16.67 ms`)
  - `251..255` -> `{0.75, 0.66, 0.50, 0.33, 0.25}[idx - 251]` (`12.50`, `11.00`, `8.33`, `5.50`, `4.17 ms`)
- **Shape fix (`SdspEngine` + `N64Renderer`)**: S-DSP GAIN exponential decay reached `-6 dB` at `~0.10*T` (10x too fast at `releaseScale = 0.5`) while clamping `idx=255` (`4.17 ms`) to GAIN's `55.3 ms` floor (13x too slow). With `HubAdsrLane::linearRelease = true` and `N64NativeSample::hasNativeEnvelope` feeding exact unquantized times into `N64Renderer` at `releaseScale = 1.0`, `-6 dB` lands at exact `0.50*T` and `0` lands at `1.00*T`.

## Runtime & Export Consumers

- **Live Playback Simulation (`SdspEngine`)**: `SdspEngineConfig::targetDriver` applies `hub::quantizeHubEnvelopeForTarget(rawLane, config_.targetDriver)` during scheduling whenever the selected output driver differs from `schedule_.sourceDriver`.
- **GC / Wii Import & Cross-Bank Baking (`wii_import.cpp`, `gc_bake_to_psx.cpp`)**: Wii RBNK envelopes populate `HubAdsrLane` and `psxAdsrFromHubEnvelope` drives baked `AkaoBank` ADSR fields instead of falling back to `kTransparentAdsr`.
