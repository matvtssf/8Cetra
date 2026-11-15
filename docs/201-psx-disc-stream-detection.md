# 201 — PlayStation disc images: detect every supported driver's streams

**Status: implemented in core and on the command line (2026-11-15); the GUI catalogue for a non-FF7 /
non-SNTp disc is the remaining step (§6).** Commit `034e0e82`. The audit that opened this is
`docs/audits/13-psx-disc-gates-2026-11-15.md`.

## 201.0 The request

> "I just want to be able to detect music and sound effect streams from any drivers we support."

The disc route used to be a two-game router: FF7 AKAO (`scanFf7Disc`) or TOSE SNTp (`probeSntpDisc` /
`scanSntpDisc`), and anything else got one sentence in the status bar
(`locales/en.txt` `status.iso.unsupported`). The audit measured what that hid:

* a retail **Chrono Cross** disc whose ISO9660 tree is two files and whose music is **59+ structurally
  valid AKAO VERSION_3_x headers in raw sectors** was refused as "not a disc this build can read";
* a retail **FF7** disc listed **12 music rows** although its `FIELD/*.DAT` LZSS payloads carry **79
  distinct AKAO ids**, because of one false-positive guard in the LZSS decompressor;
* the PSF route already imported FF8/FF9/Chrono Cross, Sony SEQ+VAB, XG and FFX material, so the
  capability existed for files but not for discs.

## 201.1 The FF7 carrier guard (the biggest single win)

`decompressLzssPayload` (`core/src/codec/psx/ff7_iso.cpp`) used to require the LZSS stream to consume
90 % of its file, on the theory that a real carrier's stream is the whole file. FF7's own per-file
`.DAT` carriers are `u32 uncompressed size` + stream + **data after the stream**: a retail
`FIELD/4SBWY_1.DAT` (6187 B) emits its declared 6183 bytes from 3708 compressed bytes (60 %), so every
retail carrier was rejected.

The guard is now content-based: `decompressedPayload` accepts an LZSS decode only when the payload holds
a structurally valid AKAO header, and every candidate is still validated by decoding it
(`scanPayloadForSequences`). The 90 % rule is gone; a 0x40-byte floor remains so an empty decode cannot
masquerade as a carrier.

**Measured** on `FF7PSF/disc/Final Fantasy VII (Japan) (Disc 1).bin` with
`build-ui/tests/ff7_iso.exe --iso` (3.2 s):

| | before | after |
|---|---|---|
| music rows | 12 | **87** (ids 1..99 with the game's gaps; the PSF title table has 90) |
| decodable sequences | 14 | **982** (895 duplicates across field carriers) |
| decompressed carriers | 45 | 571 |
| invalid sequences | 0 | 0 |
| sound-effect rows | 721 | 721 (EFFECT.ALL unchanged) |

The synthetic 157-check `ff7_iso` suite still passes, and the new `psx_disc_streams` test pins the
carrier shape with a fixture-free disc: a `u32 size + all-literal LZSS + 2048 bytes of trailing data`
carrier is decompressed and its sequence listed.

## 201.2 The disc stream survey

`core/include/akseq/codec/psx/disc_streams.h`, `core/src/codec/psx/disc_streams.cpp`.

It scans **the whole image**: every file in the ISO9660 tree (each up to a 64 MiB cap) AND the image's
2048-byte user-data space *outside* those files, in 8 MiB chunks with a 64 KiB + 16 B overlap. The second
half is not optional: Chrono Cross's music is addressed by the game's own LBA table and no ISO9660 extent
covers it.

Families recognised today:

| family | signature | decode path |
|---|---|---|
| `akao-v1` | `AKAO` V1_0 header that `akao::decodeAt` accepts | the FF7 scan when the disc has `SOUND/INSTR.*`; otherwise detected only |
| `akao-v3` | `AKAO` V3_x header: non-empty track mask at +0x20, `instrRel` at +0x30 inside `start + 4 + size` (the FF9/Chrono Cross shape; FF8 reads the same offsets) | detected only — the instrument collection is a separate structure |
| `sony-seq` | a Sony PSY-Q pack: `pBAV` VAB whose tables (FF5 PSX) or declared `total_size` (FF1 Origins) land on a `pQES` SEQ, via the importer's own `looksLikeSonySeqImage` on a 4 MiB window | `play` for the FF1 Origins shape (the VAB carries its samples); FF5's samples live in a shared bank |
| `tose-sntp` | descriptor `{u32 2, u32 0x0C, u32 seq_off}` + `SNTp` bank + 0x22/0x23 header (the sntp_iso predicate, exposed as `findSntpOverlays`) | the SNTp scanner owns the rich catalogue |

Every row carries family, carrier (an ISO path or empty for raw sectors), offset in the user-data space,
length, the AKAO id, a label, `playable`, and a one-line note. Duplicates (the same song in many field
carriers) are counted, not listed twice. A valid image ALWAYS succeeds, even with zero streams — the
detail says what was walked — so the caller can refuse by name without claiming it could not read the
disc.

**Measured** (the three retail discs in the tree):

| disc | survey result |
|---|---|
| FF7 Japan Disc 1 | 12 raw AKAO V1_0 streams (the other 75 are inside LZSS carriers; the FF7 scan is the path that decompresses them and lists 87 songs) |
| Chrono Cross USA Disc 1 | **66 streams: 64 AKAO V3.x** (ids 2..73) + 2 AKAO V1_0, in the 645 MB outside its two-file ISO tree; 56 duplicates dropped |
| Chrono Trigger Japan | 199 SNTp overlays; the SNTp catalogue is unchanged (158 unique songs, 75 titled) |

## 201.3 The command line

`8Cetra --disc-streams <image>` prints the survey and exits before the window is constructed:

```
disc-streams: CCPSX\Chrono Cross (USA) (Disc 1).bin
detail: disc "CHRONOCROSS" (raw 2352-byte sectors): 2 ISO9660 file(s), 2 scanned, ... 66 stream(s)
        -- AKAO V1_0 2, AKAO V3.x 64, Sony SEQ+VAB 0, TOSE SNTp 0, 56 duplicate(s)
  detect akao-v3   AKAO V3.x id 2      raw +0xE8AE000 (0x9D0 bytes)
         note: AKAO VERSION_3_x detected; its instrument collection is not located by the disc scanner
  ...
66 stream(s)
```

Exit 0 = the image was read (even with zero streams); exit 1 = the image itself is not ISO9660 /
readable. The status-bar sentence for a refused disc now names the flag, so the refusal is actionable
instead of a dead end (`locales/en.txt`, `locales/ja.txt`; the Open modal's `open.info` file-type list
and `README.md` name PlayStation disc images too).

## 201.4 Tests

`tests/psx_disc_streams.cpp` — 28 checks, 5.0 s:

* a fixture-free synthetic ISO9660 image carrying an AKAO V1_0 sequence in a file, an AKAO V3.x block
  **outside every file extent**, an SNTp overlay, and a complete Sony FF1-shape pack: each is found with
  its family, carrier and id, and the Sony row is marked playable;
* the FF7 LZSS-trailer regression: a synthetic disc with the four `SOUND/*` identification files plus a
  `FIELD.DAT` carrier shaped like retail (trailing data) lists exactly one music row whose source is
  `AkaoLzss`;
* the three retail discs when present: FF7 ≥ 80 music rows and 721 effects; Chrono Cross ≥ 50 AKAO V3.x
  streams outside its tree; Chrono Trigger 199 SNTp overlays and its 158-song catalogue.

Run it with `build-ui/tests/psx_disc_streams.exe` (or `ctest -R psx_disc_streams`).

## 201.5 What this does not do yet

1. **The GUI catalogue for a stream-only disc.** `openIsoDisc` still routes FF7 → SNTp → the refusal
   sentence. The survey needs a third branch that lists its rows in the Song List (and opening one says
   "detected; no bank" by name). This is a `ui/shell.cpp` change and was deferred: another agent holds a
   check-in claim on that file during this round (see `AGENT_CHECKIN.md`). The CLI answers the detection
   question today.
2. **Playback of Sony FF1-shape packs.** The detector marks them playable because `importSonySeq` can
   build the bank from the pack alone; the open path that would create a temporary PSF from a disc window
   is the same shape as `openSntpIsoSong` and lands with (1).
3. **AKAO V3.x decode.** FF8/FF9/Chrono Cross sequences need their instrument collection located on the
   disc (the PSF sets supply it as the psflib). Detection lists them; decoding is its own round.
4. **PS2 / FFX discs.** The disc layer reads DVD ISO9660, but there is no SPU2 disc detector yet.

## 201.6 Files

| file | change |
|---|---|
| `core/src/codec/psx/ff7_iso.cpp` | the LZSS carrier guard: content acceptance, 90 % rule removed |
| `core/include/akseq/codec/psx/disc_streams.h`, `core/src/codec/psx/disc_streams.cpp` | the survey |
| `core/include/akseq/codec/psx/sntp_iso.h`, `core/src/codec/psx/sntp_iso.cpp` | `findSntpOverlays` (the overlay predicate, for the survey) |
| `ui/command_line.{h,cpp}`, `ui/main.cpp` | `--disc-streams` |
| `tests/psx_disc_streams.cpp`, `tests/CMakeLists.txt` | the 28-check test |
| `locales/en.txt`, `locales/ja.txt`, `README.md` | the refusal sentence names the flag; disc images documented |
