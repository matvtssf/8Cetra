# 241 — Conker follow-ups: signatures, SFX pitch, load time, multi-sample instruments

**Round 2026-12-15.** The owner's list:

1. any time signatures in the driver should be supported;
2. sound effects detectable when the ROM loads;
3. music loading is very slow (extraction/conversion) — cache it if possible;
4. samples currently become individual instruments instead of multi-sample instruments;
5. follow-up: some sound effects come through at the wrong sample rate.

## 241.1 Time signatures

There are none in this driver. `libultrare/audio/n_csq.c`'s meta branch handles only `0x51` tempo,
`0x2F` end-of-track and `0x2E`/`0x2D` loop start/end; a `0x58` time-signature meta would be unknown
to the game itself. All 149 compact sequences decode through this switch with no other meta type
(`n64_conker` pins 149/149), so Conker's meter is implicitly 4/4. The decoder header now records that
fact; no invented meter event was added.

## 241.2 Sound effects on ROM load

Already works and is verified through the shipping app: `--n64-rom` enumerates the catalogue once on
adoption and the Song List's Sound Effects tab shows **1,762** rows (`CONKER_SFX_0` ...), not a zero-row
tab. No code change was needed for detection itself.

## 241.3 Why loading was slow, and the fixes

Measured with the existing `AKSEQ_N64_TIMING=1` route (App: `n64 timing`; core: `conker timing`):

| stage | measured before | cause |
|---|---:|---|
| opening the ROM (`load`) | 6.3-10.0 s | `attachCompanionUsfTitles` scanned 173 `.miniusf` files through the 7.4 MB USF library, and those files carry **no `title`/`track` tag** (the rows stay `Sequence N`) |
| selecting one song (`import`) | 1.8-3.5 s | 99% inside `buildConkerBank` (per-song VADPCM decode + PS1-ADPCM encode; e.g. 2.74 s for 1,303 uses / 80 samples) |

**Title scan.** `attachCompanionUsfTitles` now cheaply reads the miniUSF tags first and skips the full
scan when no file names a `title` or `track` (a self-contained `.usf` still keeps the scan). On the Conker
fixture the ROM `load` stage fell from **7.1 s to 123 ms** (and 108-123 ms on the later runs).

**Sample cache.** `codec::n64::ConkerSampleCache` (optional, passed through
`ImportOptions::n64ConkerCache` → `N64ImportOptions::bank.conkerSampleCache`) is owned once per open
N64 source and reused for all its songs. Its key includes the whole sample blob hash, the sound/wave/book/
key-map fields and the options that choose the encode, so a row is only reused for the same bytes. The
shell creates it in `clearN64SourceState`, passes it to both the open and Song-List preview imports, and
does not reset it per song. Capacity is capped at 256 MB.

Measured in `n64_conker`: song 1 first import `buildConkerBank` **988.5 ms** (49 misses), the repeat
import **17.7 ms** (49 hits, no new misses), with byte-identical PS1-ADPCM and native PCM. In the app,
the first Song-1 import built in ~1.0-1.1 s; a preview of song 3 (10 samples) then built in **53.7 ms**.

## 241.4 Multi-sample instruments

`buildConkerBank` now fills `AkaoBank::instrumentLayout`: one entry per **source instrument** (`use.instrument`),
regions keyed by the sound's own `keyMin..keyMax`, grouped by articulation. Streamed MP3 voices
(instrument -1) get their own single-region entries and keep the `MP3 <resource> CC27=.. CC26=..` name.
`AkaoBank` already publishes this grouping to the model builder, the IT writer and the hub stereo/region
readers, so the Instruments pane now builds one row per source instrument with its key regions instead
of one row per baked program.

Measured on Conker sequence 1: **15 instruments for 49 articulation rows, 12 of them multi-sample**.
The N64 source screenshot shows `Instrument 1` with four regions (`027`, `024`, `025`, `026`) spanning
keys 52-76. The IT export's own report says `15 instrument(s) written from the BANK's own instrument
grouping (15 of 15 declared entries); 15 of them carry a KEY MAP`, and no 1:1 fallback instruments are
appended. The writer now resolves each program to the layout entry that owns its articulation (Conker's
layout index is the source-instrument number, not a program) and maps the full AKAO program byte range
0..255 (Conker's later melodic rows live above 127).

## 241.5 SFX sample rate / pitch

The effect player in `libultrare/audio/n_sndplayer.c` reads instrument-0 key maps as effect parameters:
`KEYMAP_PITCHCENTS_EXACT = keyBase*100 + detune - 6000`, `KEYMAP_FXMIX = (keyMax & 0x0F) * 8`, with
`keyMax & 0x20` delaying detune to the decay. `enumerateConker` had been classifying these rows as
music-law, so effects whose `keyBase` is not 60 played at the sequence player's relative pitch (a
6-semitone error for the common `keyBase = 54`). Conker now enumerates with `engineSfxParameters = true`:
`pitchKey = clamp(2*keyBase - 60, 0, 127)` and `reverbSend = (keyMax & 0x0F) * 8`. The decode's degenerate
key-map clamp (many instrument-0 maps are `keyMin..keyMax = 0..0`) was also corrected to use the
effect-engine key rather than key 0.

`n64_conker` now checks all 1,762 rows for the pitch-key and FX-mix laws and checks that decoded row 0's
note uses the effect-engine pitch key.

## 241.6 Verification

* `n64_conker` with the Conker fixture: **463 checks, 0 failures**.
* `AKSEQ_N64_TIMING=1` app run: ROM load **108-123 ms** (was 6.3-10.0 s); Song 1 first import built
  its bank in ~1.0-1.1 s; preview of Song 3 built 10 samples in 53.7 ms.
* Song List Sound Effects tab: **1,762 sound effects**.
* Instruments pane on Conker Sequence 1: **15 instruments for 49 rows**, 12 multi-sample.
* IT export report for Sequence 1: 15 grouped instruments with key maps, no 1:1 fallback.
* Packaged `dist/8Cetra/8Cetra.exe` (`8Cetra-4c61470c-win64.zip`): Conker ROM `load` **99.4 ms**;
  Song 1 bank **1,136.5 ms**; preview Song 3 bank **53.9 ms** (`previewSong 3: playing`). The packaged
  Instruments screenshot shows **INSTRUMENTS (15) - N64 SOURCE BANK**; the packaged Sound Effects tab
  shows **1,762 sound effects in collection**.
