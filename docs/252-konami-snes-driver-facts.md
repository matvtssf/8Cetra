# 252 — Konami SNES drivers fact sheet

Filled 2026-12-26 from `docs/252-konami-snes-driver.md`; evidence tags per `library/drivers/fact-sheet.md`.

## 0. Header

| field | Konami N-SPC | Konami Proprietary SNES |
|---|---|---|
| Family | Nintendo N-SPC derivative (Konami) | Konami SPC700 V1–V6 |
| Driver id | `konaminspc` | `konamisnes` |
| Direction | input + playback-only target | input + playback-only target |
| Status | `Current` (78/78 SPCs, 2/2 ROMs + SFX) | `Current` (35/35 SPCs, 1/1 ROM + SFX) |
| Research doc | `docs/252-konami-snes-driver.md` | `docs/252-konami-snes-driver.md` |

## 1. Identity and hardware

| field | `konaminspc` | `konamisnes` | evidence |
|---|---|---|---|
| System | `SFC/SNES` | `SFC/SNES` | 252.1 `[V]` |
| `AkaoVersion` | `NinSpcSpc700 = 42` | `KonamiSnes = 49` | `driver.h` |
| `isSdspHardwareVersion` | true | true | `driver.h` |
| `akaoVersionFamily` | `None` | `None` | `driver.h` |
| Allocation | `OneToOne` | `OneToOne` | 252.3/252.4 `[V]` |
| Voices / ARAM / Tracks | 8 / 65536 / 8 | 8 / 65536 / 8 | 252.3/252.4 `[V]` |
| Echo | S-DSP echo | S-DSP echo | 252.3/252.4 `[V]` |

## 2. Container & detection

| field | `konaminspc` | `konamisnes` |
|---|---|---|
| `InputKind` | `SpcSnapshot` / `RomImage` (SCIV, TMNT IV) | `SpcSnapshot` / `RomImage` (Contra III) |
| `canRead` | `kPtnInstrVcmdGd3` / `kPtnIncSectionPtrGd3` + Konami vcmd len table; ROM via boot LZSS + probe | VGMTrans `GG4`/`PNTB`/`AXE`/`CNTR3` patterns; ROM via boot LZSS + probe |
| Companion needs | none | none |
| Resident SFX | SCIV `$116B` (109), TMNT IV `$1100` (48) | Contra III `$03E6` (93), Dracula X `$0CF2` (77) |

## 3. Capability obligations

| IF the source carries… | `konaminspc` | `konamisnes` |
|---|---|---|
| name table | no (SPC ID666 / header fingerprint map) | no (SPC ID666 / header fingerprint map) |
| song list (ROM) | yes (SCIV 35, TMNT IV 34+) | yes (Contra III 20 scripts) |
| SFX bank (ROM & SPC) | yes (SCIV 109, TMNT IV 48) | yes (Contra III 93, Dracula X 77) |
| instruments/samples | yes (6B slots + 20-entry tuning table) | yes (8B V1–V3 / 7B V4–V6 + 96-slot drumkit) |
| loop point | yes (`$E5/$E6` + playlist jump) | yes (`$E6/$E7`, `$E8/$E9`, `$F6/$F7`, `$FD`) |
| per-note velocity | yes (4-bit table) | yes (7-bit + V2–V6 `VOL_TABLE`) |
| hub projection | yes (`SourceDriver::NinSnes`) | yes (`SourceDriver::KonamiSnes`) |

## 4. Open facts

1. No in-ROM SFX name tables (`SFX N` labels).
2. KonamiSnes per-instrument pan override on `EVENT_PROGCHANGE` pending.
3. Contra III `$FC` follows default destination.
4. Native `.spc` output writers deferred.
