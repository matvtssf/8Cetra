# 252 — Konami SNES sound drivers (Konami N-SPC & Konami SPC700 V1–V6)

Date: 2026-12-26. Status: reference + implementation record.
Fact sheet: [`docs/252-konami-snes-driver-facts.md`](252-konami-snes-driver-facts.md).

The user asked to add Konami SNES music & SFX support to 8Cetra, referencing VGMTrans,
Contra3Recomp, SCIVRecomp, and Dracula X. Inspection of the `KonamiSNES/` corpus
(113 `.spc` snapshots + 3 LoROM `.sfc` cartridges) established that Konami's SNES catalog
uses **two distinct SPC700 sound drivers**:

1. **Konami N-SPC (`NinSpcProfile::Konami`, id `konaminspc`)** — Konami's early derivative
   of Nintendo's Standard N-SPC engine (VGMTrans `NinSnes` `NinSnesProfileId::Konami`).
   Used by **Super Castlevania IV** (36 SPCs + ROM) and **TMNT IV: Turtles in Time**
   (42 SPCs + ROM). Expanded inside the existing N-SPC codec.
2. **Konami Proprietary SPC700 (`AkaoVersion::KonamiSnes = 49`, id `konamisnes`)** — Konami's
   later in-house V1–V6 engine (VGMTrans `KonamiSnes`). Used by **Contra III: The Alien Wars**
   (V1, 15 SPCs + ROM) and **Castlevania: Dracula X** (V6, 20 SPCs, no ROM).

Evidence legend: `[V]` measured directly against the corpus bytes, `[C]` community/reference
claim (VGMTrans zlib source, receipt recorded), `[?]` open.

---

## 252.1 Sources and corpus census

| source | count / size | driver | tag |
|---|---|---|---|
| `KonamiSNES/Contra III - The Alien Wars (USA).sfc` + 15 `.spc` | 1 MiB LoROM, 15 SPCs | `KonamiSnes` V1 | `[V]` |
| `KonamiSNES/` Dracula X `.spc` | 20 SPCs (no ROM) | `KonamiSnes` V6 | `[V]` |
| `KonamiSNES/Super Castlevania IV (USA).sfc` + 36 `.spc` | 1 MiB LoROM, 36 SPCs | `NinSpcProfile::Konami` | `[V]` |
| `KonamiSNES/Teenage Mutant Ninja Turtles IV - Turtles in Time (USA).sfc` + 42 `.spc` | 1 MiB LoROM, 42 SPCs | `NinSpcProfile::Konami` | `[V]` |
| VGMTrans `formats/KonamiSnes/*` and `formats/NinSnes/*` (`scratch/mmx2/vgmtrans`) | opcode tables, scanner patterns, curves, vibrato | both | `[C]`, verified here |
| `Contra3Recomp`, `SCIVRecomp` | SNES APU emulation only; no driver symbol maps | identity | checked |

---

## 252.2 Konami SNES LZSS & ROM upload scripts `[V]`

All three LoROM cartridges share the same Konami LZSS compressor (verified **100.00% byte-exact**
against the live SPC snapshots):

- Header: 16-bit LE `compLen` (includes the 2-byte header).
- Ring buffer: 1024 bytes, zero-initialised, write cursor starts at `0x3DF`.
- Command stream:
  - `b < 0x80`: LZ copy, `len = (b >> 2) + 2`, `src = ((b & 3) << 8) | nextByte`.
  - `0x80..0x9F`: copy `b - 0x80` literal bytes.
  - `0xA0..0xBF`: `(b - 0xA0) + 2` pairs of `(0x00, nextByte)` (zero-interleaved 16-bit words).
  - `0xC0..0xDF`: RLE fill `(b - 0xC0) + 2` copies of `nextByte`.
  - `0xE0..0xFE`: zero fill `(b - 0xE0) + 2` zeroes; `0xFF` terminates.

### Upload script formats

- **Contra III** (`0x2F55D` boot script; `0x2F3B0..0x2F542` song scripts; pointer table `0x2F360`):
  - `0xFFFF`: end.
  - `0xFFFE`: raw copy `[dest:u16][srcAddr:u16][srcBank:u8][len:u16]`.
  - Otherwise: LZSS `[dest:u16][srcAddr:u16][srcBank:u8]`.
  - Verified against `02 Ground Zero.spc`: `11615/11776` bytes match from `$0200` (diffs are runtime RAM `$0200-$02FF`).
- **Super Castlevania IV** (`0x0B5F9` boot script):
  - `LZSS($7F80, $1C:8000)` (32 KiB BRR), `RAW($5000, $1D:AD35, $2F80)` (12 KiB BRR), `LZSS($0400, $1D:8000)` (14,336 B driver).
  - Verified **14,336/14,336 (100.00%)** driver match, BRR `$5000..$FF80` match, DIR `$FE00..$FE50` match.
  - Song table `0x0B656`: 35 × 7-byte records `01 A0 [dest=$3C00:u16] [srcAddr:u16] [srcBank:u8]` (LZSS). **35/35** match SPC `$3C00` headers.
- **TMNT IV: Turtles in Time** (`0x139BF` boot script):
  - 5-byte entries `[dest:u16][srcAddr:u16][srcBank:u8]`. `srcBank & 0x80` = length-prefixed RAW copy (`total = rd16(src)`, payload `src+2 .. src+total`); else LZSS.
  - `RAW($3E00, $9F:A447)`, `RAW($6100, $9F:C749)`, `RAW($7E02, $9E:8000)`, `RAW($FE00, $9F:E44D)`, `LZSS($0400, $1F:8000)`.
  - Verified **100.00%** match on all 5 blocks including `11,264/11,264` driver bytes.
  - Song table `0x138E8`: 3-byte records `[srcAddr:u16][srcBank:u8]` uploading to `$3000` (`bank & 0x80` = RAW, else LZSS). **29/29** unique SPC headers matched.

---

## 252.3 Konami N-SPC (`NinSpcProfile::Konami`) `[V]`

| game | `incSectionPtr` | `cursorZp` / `baseZp` | `dispatchNote` | `dur`/`vol` tables | `vcmdJump` / `lenTbl` | `instrTbl` | `DIR` | `SFX` table |
|---|---|---|---|---|---|---|---|---|
| Super Castlevania IV | `$0724` (GD3) | `$40` / `$4B` | `$0A4C` (3B `d5 01 02`) | `$1151` / `$1159` | `$0AA5` / `$0DE4` | `$1397` | `$FE00` | `$116B` (109 entries) |
| TMNT IV: Turtles in Time | `$0756` (std) | `$40` / none | `$09D5` (2B `d4 e1`) | `$10A8` / `$10B0` | `$0A2C` / `$0D28` | `$120E` | `$FE00` | `$1100` (48 entries) |

### Key differences from Standard N-SPC

- VCMD length table (`$E0..$FB`, 28 bytes): `1 1 2 3 2 0 3 1 2 1 1 3 0 1 2 3 1 3 3 0 1 3 0 3 3 3 1 3`.
  Because the driver indexes without subtracting `$E0` first, the table starts at `rd16(vcmdJump + 14) + 0x60`.
- `$E4` is 2-byte unknown/skip (NOT 0-byte `VibratoOff`).
- `$E5` is 0-byte `KonamiLoopStart`; `$E6` is 3-byte `KonamiLoopEnd` (`[times, volDelta, pitchDelta]`; `times == 0` loops forever).
- `$E8` (2B) / `$E9` (1B) are nops.
- `$FB` is 3-byte `KonamiAdsrAndGain` (`[adsr1, adsr2, gain]`).
- `$FC/$FD/$FE` are 0-byte nops.
- **Konami tuning table** (`ptnInstrVCmdGD3`: SCIV `$0AE9` -> `$0AC1/$0AD5`, TMNT IV `$0A74` -> `$0A4C/$0A60`, size 20):
  `coarse = int8(table[srcn])`, `fine = uint8(table[size + srcn])`.
  Pitch law `[C]`: `unityKey = 71 - coarse`, `fineSemitones = fine / 256.0 + log2(4045.0 / 4096.0) * 12.0` (`-21.691` cents offset).
- **Resident SFX tables**: contiguous u16 LE pointers in `$116B` (SCIV, 109 entries) and `$1100` (TMNT IV, 48 entries), each pointing to a standard N-SPC section header `[trk0, trk1, ...]`.

---

## 252.4 Konami Proprietary SPC700 (`KonamiSnes` V1–V6) `[V]`/`[C]`

| game | version | song header / list | vcmd len table | `DIR` | instr tables (common / banked / perc) | SFX table |
|---|---|---|---|---|---|---|
| Contra III | `V1` | list `$03E6`, `primarySongIndex=$60` | `$0E27` (37B: `60..64`, `E0..FF`) | `$5000` | `$0636` / tbl@`$0628` (zp `$0205`, first `20`) / `$06FE` (8B rows) | `$03E6` entries `0..95` (5B, 93 valid) |
| Dracula X | `V6` | fixed `$3400` (`GG4_hdr @ $1133`) | `$184D` (stride 2) | `$0400` (DSP `$5D`) | `$0818` / tbl@`$0800` (zp `$25`, first `22`) / `$0C08` (7B rows) | `$0CF2` entries `1..77` (3B, 77 valid) |

### Verified pitfalls & corpus results

- **Dracula X `$F1`/`$F3`/`$FC` widths `[V]`**: ARAM `$184D` reports `(3, 3, 1)` because handlers call `readNextByte` internally; true stream operand widths are **`(5, 5, 2)`** per VGMTrans V5/V6.
  With `(3, 3, 1)`: 5 broken tracks. With `(5, 5, 2)`: **20/20 SPCs, 17,908 notes, 0 errors**.
- **Contra III `[V]`**: **15/15 SPCs, 23,179 notes, 0 errors** using `$0E27` length table.
- **DSP DIR fallback `[V]`**: 13/20 Dracula X SPCs overwrite the boot code containing `ptnSetDIRGG4`; always fall back to `dsp[0x5D] << 8`.
- **Variable track counts `[V]`**: Songs (e.g. Dracula X `02 Map.spc`) and SFX have 1–8 tracks; always compute `nTracks = min(8, (firstTrackPtr - headerAram) / 2)`.
- **Instrument layout `[C]`**:
  - V1–V3: 8 bytes `[srcn, rawKey, tuning, adsr1, adsr2, gain, pan, vol]`.
  - V4–V6: 7 bytes `[srcn, rawKey, tuning, adsr1, adsr2OrGain, pan, vol]`.
  - Key adjustment: `key = (tuning >= 0) ? rawKey : (rawKey - 1)`. Pitch fixer: `log2(4286.0 / 4096.0) * 12.0` (`$10BE` vs `$1000`). Unity key: `72 - coarse`.
  - Volume attenuation: `max(1.0 - vol / 72.0, 0.0)`.
- **Pan & volume curves `[C]`**: VGMTrans `PAN_VOLUME_LEFT/RIGHT_V1`, `PAN_VOLUME_LEFT/RIGHT_V2`, `PAN_TABLE` (42-entry), `VOL_TABLE` (128-entry, V2–V6).
- **Vibrato laws `[C]`**: V1/V2 direct phase step (`legacyRateStep`, tempo-scaled) vs V3–V6 64-step overflow accumulator (`lateEraRateStep`, fixed 250 Hz timer; `arg1 >= 0xC8` encodes inline fade length).
- **Tempo law `[C]`**: `BPM = 60,000,000 / (48 * 125 * timerFreq) * (tempo / 256.0)`, `timerFreq = 0x20` (V1) or `0x40` (V2–V6).
- **Note duration law `[C]`**: `noteDurRateMax = 100` (V1) or `127` (V2–V6); V1 `dur = len * rate / 100`, V2–V6 `dur = (len * (rate << 1)) >> 8`.

---

## 252.5 Open facts

| # | item | status |
|---|---|---|
| 1 | Exact SCIV/TMNT IV/Contra III SFX semantic names | `[?]` (no name tables in ROM; listed as `SFX N`) |
| 2 | Exact per-instrument pan override on `EVENT_PROGCHANGE` in KonamiSnes | `[?]` (default centre; VGMTrans marks TODO) |
| 3 | Contra III `$FC` alternate branch semantics | `[?]` (follows primary destination, matching VGMTrans) |
| 4 | KonamiSnes / Konami N-SPC native `.spc` output writers | deferred (playback-only targets `konamisnes`/`konaminspc`) |
