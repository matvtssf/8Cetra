# 73 — FF9 external references: what is public, what is measured, and the trust ratings

**Status:** written 2026-10-17. Every external claim is URL-cited with a trust rating; everything not
cited is measured in `docs/69`–`docs/72` or marked [UNVERIFIED]. This document exists so the next round
does not have to re-derive the same negative results.

---

## 1. Source inventory

| # | Source | URL | What it gives | Trust |
|---|---|---|---|---|
| S1 | **VGMTrans** (vgmtrans/vgmtrans) | <https://github.com/vgmtrans/vgmtrans> | The only public machine-readable AKAO implementation; version table places FF9 at `VERSION_3_2`; per-version event maps incl. the 3.2 `FE` sub-op remap, `E1/E2`, `E4/E5/E6`; `0x10`-byte 3.x art records; instrument/drum/multi-collection support | **Medium-high as source, medium as truth** — it is the field's best public code, but its version detection cannot return 3.0/3.1 by bytes and it has known FF9 export bugs (#195). Cited for *what the format's family looks like*, never as a substitute for this corpus's measurement. |
| S2 | VGMTrans `AkaoFormatVersion.h` | in S1 tree | Version→game table; states FF9 = `VERSION_3_2` with "slight breaking changes on opcode mapping" | High for the taxonomy being VGMTrans's own (not Square's). |
| S3 | VGMTrans `AkaoSeq.cpp` `LoadEventMap` | in S1 tree | The 3.0/3.1 vs 3.2 map difference: `FE 0E/0F` `FC_0E/FC_0F` → `PATTERN`/`END_PATTERN`; `E0` event; `E1/E2` events; `E4/E5/E6` vibrato/tremolo/pan-LFO **rate fades**; `FE 13` → `FE_13_CHRONO_CROSS` | High as the *only* public V3_2 opcode map; matches this corpus's `FE` counts (the corpus uses none of the pattern/cross events, and `0xE6` only, consistent with V3_2). |
| S4 | **PSF-SPU-Player** (brr890) | <https://github.com/brr890/PSF-SPU-Player> — local read-only checkout `C:\AI_Work\PSF-SPU-Player`, v1.63 | A working PSF1/PSF2 player whose fork of the Audacious PSF core adds an AKAO monitor (early/late classification, tempo/meter extraction); headless `psf_spu_trace` provides register traces | **High as observed behaviour** (it plays the sets), heuristic by construction as a format document. |
| S5 | **Zophar's Domain — Final Fantasy IX PSF** | <https://www.zophar.net/music/playstation-psf/final-fantasy-ix> | The 108-file, ~24 MB set; the local `FF9PSF/` matches the archive's shape and contents | High for distribution shape; **it is the full self-contained PSF set, not miniPSF+psflib**. |
| S6 | **OC ReMix — FF9 chip page** | <https://ocremix.org/chip/11988> | Same 108-file full PSF set | High for distribution shape. |
| S7 | **Hell and Heaven Net — music** | <https://www.hellandheavennet.com/music> | Lists FF9 as "PSF, 24.5 MB", FF8 explicitly as miniPSF | Medium (a listing, not an archive); corroborates S5/S6 that FF9's maintained form is full PSF. |
| S8 | **psf.joshw.info — FF9 archive** | <https://psf.joshw.info/> (local copy `scratch/ff9/ff9_joshw.7z`, 61 MB) | The one maintained per-game 7z | Preliminary inspection recorded **117 entries: 108 `.psf`, 8 `.mp3`, `Notes.TXT`, and no `.minipsf`/`.psflib`**. See §4 for why this session could not re-open it. |
| S9 | **PSF1/psflib container rules** | as recorded in `docs/66` §3 (S7/S9) — psflib's recursive `_lib` load and overlay, and PSF1 = PS-X EXE + zlib | High; this project's own loader already implements it and `docs/69` §6 records the flattened form. No FF9-specific container behaviour was found to differ. |
| S10 | **psx-spx** (PSX hardware reference) | <https://psx-spx.consoledev.net/> | SPU voice registers, ADSR fields, 512 KiB SPU RAM, ADPCM block format, RCnt/timers | High (the hardware reference the whole project uses; cited by `docs/61`/`docs/62` for the same registers). |
| S11 | **FF7 AKAO baseline** | the FF7 wiki AKAO pages as inventoried in `docs/66` §3 (S4) | The FF7 baseline: notes/deltas, opcode names, loop family | High for FF7, **not FF9**; used only as the inherited skeleton, per `docs/66`. |

## 2. What an FF9-shaped claim rests on

| Claim | Evidence class |
|---|---|
| Sequence at `0x80100000`, collection at `0x80120000` | **Measured** (`docs/69` §2) + the boot patch's `lui 0x8010/0x8012` (`docs/69` §4) |
| Header `0x40` bytes, mask `+0x20`, pointers `+0x40`, no `+2` bias | **Measured** (`docs/71` §1; 1,696/1,696 tracks) |
| Length/FE/delta tables = FF8's static tables + V3_2 additions | **Measured** (union of 108 copies ≡ the FF8 image's static table for `A0..E0`; `docs/69` §5) |
| `0x10`-byte art records, `0x40` collection header | **Measured** + corroborated by S1/S3's 3.1/3.2 layout |
| `startArt` → absolute 256-entry art-id space | **Measured** (`docs/72` §2; 7,720/7,720 refs resolve, 87 would not without it) |
| Drum records to `blockEnd-4`, index = key without transpose | **Measured** (`docs/72` §4) |
| `BPM = tempo / 218.453333` | **Measured** (`docs/70` §4: exact BPM multiples; exact length-tag agreement for non-repeating songs) and the same divisor as S1's late-AKAO formula and S4's tempo behaviour |
| No global sample bank | **Measured** (`docs/72` §6) |
| `FE 0E/0F` PATTERN/END_PATTERN's widths | **Inherited** from the shared table; the corpus never uses them → [UNVERIFIED] for FF9 |
| `0xE1`/`0xE2` semantics | **Public taxonomy only** (S3) and a table-width measurement; no corpus event uses them |
| Voice allocator / priority / stealing | **Not decoded** (`docs/70` §6); S1's map implies dynamic allocation, which the >24-track songs require |

## 3. The version-detection limitation, restated for FF9

VGMTrans's byte fallback (`AkaoSeq::guessVersion`) returns `VERSION_3_2` when the word at
`offset+0x2C` is zero, else `VERSION_2`, else `VERSION_1_1`. For an *FF9* sequence that is correct — its
`+0x2C` is zero (`docs/71` §1: the header has no field there in FF9's documents, all 108) — but only by
accident of the fallback, and VGMTrans's tag-based lookup never fires for a set without an `album` tag.
This is the same defect `docs/66` §7 records for FF8, and it is why this project detects versions
structurally (`docs/69` §8) rather than by tag or by a single fallback word.

## 4. What could not be verified this session

* Re-opening `scratch/ff9/ff9_joshw.7z`: the local `py7zr` 1.1.4 wheel under `scratch/ff9/pylibs` has a
  `bcj` extension built for CPython 3.12 while this session's interpreter is 3.13. The archive's listing
  in S8 is the earlier probe's recorded result. Nothing in the FF9 implementation depends on it: every
  local document is self-contained and `docs/69` §6 records that a shared psflib is impossible anyway
  (108 distinct driver regions).
* No public FF9-specific driver reverse engineering was found. Searches for FF9 AKAO opcodes/bank/voice
  priority return the same field as FF8 (`docs/66` §6.6): VGMTrans, PSF-SPU-Player and the FF7 wiki's
  AKAO pages. **Negative result recorded**: this round's driver map (`docs/70`) is the first FF9 code
  map in the tree, and like FF8's it is measured, not cited.

## 5. Citation hygiene used by this round

* Every reference above is a URL with a trust rating; none is quoted as instructions.
* Where S1/S3's field names are used (`PATTERN`, `EVENT_E1`, `VIBRATO_RATE_FADE`, …) they are labelled as
  **VGMTrans's taxonomy**, not Square's, exactly as `docs/66` §6.4 warns.
* Where the corpus and a public source disagree, the corpus wins and the disagreement is recorded (the
  main one being art-id space: S1's 3.x model is a 128-entry space with remap tables; FF9's own header
  declares `startArt` in a 256-entry space, measured).
