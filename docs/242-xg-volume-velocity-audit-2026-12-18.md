# 242 — Xenogears (SMD/WDS) volume and velocity audit, via `216 Awakening`

**Round:** 2026-12-18. **Scope:** audit the `xgpsx` input driver's volume, velocity and percussion-level
conversion against the PSF-SPU-Player MCP oracle, anchored on `XGPSX/216 Awakening.psf` (3,494 notes,
2,307 of them percussion-mode). **Result:** three concrete conversion defects fixed.

## 242.1 Percussion record fields were read in the wrong order

The driver's percussion note-on is `0x8003CC84`; the loader `0x8003B0AC` packs record bytes 1–4 into a
4-byte runtime entry indexed by the record's note byte. The note-on reads:

```
0x8003CCA4  lbu a0, 0(entry)  ; instrument -> 0x8003E5BC loads bank program
0x8003CCB0  lbu v0, 1(entry)  ; pitch key
0x8003CCD4  lbu v1, 3(entry)  ; record+4 -> shifted <<8 at 0x8003CCDC and stored to T+0x74 (pan)
```

It never loads runtime entry byte 2 (record+3, `0x78` in all 147 corpus records), and it never writes
velocity: the note handler stored the status byte at `T+0x76` at `0x8003C780`, before the percussion
path. So the 5-byte record is:

```
[note, instrument, pitch key, level-unread, pan]
```

The importer had treated record+4 as the drum's **volume/velocity** (writing it as `0xA8 Expression`)
and record+3 as a **pan** (only in instrument metadata). On Awakening, all 2,307 drum notes were
therefore converted at the wrong level and centred instead of using the record's pan.

**Oracle proof (MCP `snapshot_at`/`register_writes`/`SSA` at the opening tick-96 chord, seconds ≈
0.7485 after the ~37.5 ms PSF driver start):**

| Awakening track / kit key | status velocity | `record+4` pan | channel volume `0xE0` | oracle voice (SSA) | oracle VOLL/VOLR | driver law `floor(0.69759·v·vel)` at that pan |
|---|---:|---:|---:|---|---:|---|
| track 13, key 53 (instrument 2) | 90 | 48 | 45 | voice 12, SSA 0x30C4 | **3115 / 2118** | 45·90 base 2825 × (1.10275 L, 0.75 R) = **3115 / 2118** |
| track 14, key 52 (instrument 17) | 120 | 80 | 41 | voice 13, SSA 0xBDD4 | **2573 / 3784** | 41·120 base 3432 × (0.75 L, 1.1026 R) = **2574 / 3784** (1 LSB) |
| track 18, key 49 (instrument 3) | 100 | 74 | 36 | voice 17, SSA 0x3B78 | **2118 / 2672** | 36·100 base 2511 × pan-74 gains = **2118 / 2672** |

The pan ratios alone identify record+4: voice 12's `VOLL/VOLR = 3115/2118 = 1.4707` matches pan 48's
`1.10275/0.75`, not a centre pan. The old converter's prediction for that same hit (velocity = record+4
= 48, pan = 64) was `VOLL=VOLR=floor(0.69759·45·48) = 1507`, neither the level nor the pan the driver
actually writes.

A key with no kit record (the two corpus notes in 108a/108b, key 76) reads the zeroed runtime entry:
**instrument 0 of the current bank, pitch key 0, pan 0**, with the note's **status velocity** intact.
It is a bank-program-0 key-on at pitch 0 / pan 0, not the "silent key-on" the earlier docs recorded.

## 242.2 Volume slides/ramps were mapped to Expression, not Channel Volume

`0xE2` (`0x8003DB98`) and `0xF8` (`0x8003DBE4`) step **`T+0x78`**, the channel-volume 8.24 field; the
per-note velocity stays at `T+0x76`. The mixer computes `VOLL` from `channel_volume × velocity` (plus
the LFO term) in `0x8003EBF0`.

The converter emitted `0xA9 ExpressionFade` for both commands and never updated `0xA3 Volume` to the
slide's target. Because `0xA9` changes `0xA8 Expression` (the model's velocity lane), the audible
product became `stale A3 × target A8` instead of `target A3 × note velocity`. On Awakening, track 2/5's
held note from tick 5088 is under four overlapping `0xE2` slides (ticks 5472/5664/5856/6048, each
192 frames); the driver replaces its slide step state at each command. The converter now emits
tick-stepped `0xA3 Volume` events and advances them only up to the next source event, so a later
volume command replaces the ramp and no stale future steps survive.

**Oracle proof:** with the 45 s render, `snapshot_at` at 40.4 / 41.0 / 42.0 s shows the held
SSA-0x663A voices (voices 1, 3 and 4 — the program-10 sustained notes) decreasing monotonically while
their keys are unchanged:

| time | voice 1 VOLL/VOLR | voice 3 VOLL/VOLR | voice 4 VOLL/VOLR |
|---|---:|---:|---:|
| 40.4 s (before the first slide) | 3623 / 882 | 3541 / 2157 | 2354 / 2354 |
| 41.0 s (inside slide 1) | 3472 / 845 | 3394 / 2067 | 2255 / 2255 |
| 42.0 s (after slide 1, inside slide 2) | 2970 / 723 | 2904 / 1769 | 1929 / 1929 |

All three ratios fall by the same relative amount even though their note velocities differ — the
driver is sliding the shared channel-volume field, not changing each note's velocity. This is also
why `0xA9` was the wrong model lane.

## 242.3 Edge values: operands ≥ 0x80 are negative/silence; `0xE1` wraps by `& 0x7F`

The mixer loads `(s16)(v << 8)` (`0x8003EC58`), so `0xE0`/`0xE2`/`0xF8` operands `0x80..0xFF` produce
negative volumes and clamp to **zero**; the importer used to clamp them to 127 (or mask them with
`& 0x7F`). `0xE1` adds a signed byte at `<< 24` and the handler ANDs `0x7FFFFFFF` (`0x8003DB70`), so
its effective byte is `(volume + s8) & 0x7F`. Awakening's own operands are all 0..127, but the driver
law is now explicit for the corpus.

## 242.4 Changes and verification

* `core/src/codec/smd/smd_import.cpp` — corrected percussion record field mapping and zeroed-slot
  handling, per-hit `0xAA Pan` from record+4, status-byte `0xA8` velocity, channel-volume
  `0xE2/0xF8` tick-stepped `0xA3` generation with replacement semantics, signed/`&0x7F` operand laws.
* `tests/xg_import.cpp` — updated synthetic kit expectations and added volume-lane / ≥0x80 checks:
  **380 checks, 0 failures**; `xg_to_ff9_conversion` passes.
* `psfinfo --xg-render "XGPSX/216 Awakening.psf" … 5 s` — **peak 8789, RMS 1239.6** (audible).
* Awakening import after the fix: 23 tracks, 3,494 notes, 2,307 percussion notes selecting 9 baked
  programs, 59 pan events (21 added kit pans), 37 volume slides, no changes to track/note counts.
