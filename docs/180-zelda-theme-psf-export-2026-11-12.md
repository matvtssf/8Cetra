# 180 — The Zelda's Theme PSF export: whose samples a cross-target file carries

**Status: executed 2026-11-12.** The user's commission (verbatim):

> "the PSF I am exporting for Zelda's Theme in the Zelda 64 folder has notation that is wrong, and it's
> not using the samples from Zelda 64, so it's not working well. the sequence is a bit jumbled, too.
> Utilize the MCP for the USF and compare the PSF output MCP to it"

Evidence tags as in docs/README.md. The A/B harness: the USF oracle MCP server
(`scratch/n64/oracle/mcp/usf_oracle_mcp.py`, driven over its stdio JSON-RPC) renders the ORIGINAL
`26 Zelda's Theme.miniusf`; `psfinfo --ff9-render` / `--ff8-render` render our exports through the
real Player. Scratch evidence: `scratch/io_audit/zelda/` (the A/B probe, the renders, the logs).

## 180.1 What the user's two exported files actually are

* `...(Rev A)_export.minipsf` (2026-11-11): an FF8 **overlay** — `_lib=ff8.psflib`.
* `...(Rev A)_export.psf` (2026-11-12 17:43, the user's run): an FF8 **self-contained** PSF1 —
  decompressed text 1,640,448 bytes = the flattened `ff8.psflib` image.

Re-opened in this build, the self-contained file reports
`bank="FF8 sample bank (15 channels, 8 programs)"` and carries **37 samples / 393,232 sample bytes —
FF8's own library bank**. The session's output driver had been set to FF8, so Zelda's Theme's notes
play FF8's instruments. THAT is "not using the samples from Zelda 64", exactly.

## 180.2 The FF9 target already carries the song's own samples — measured

The FF9 writer builds a collection into its text tail from the source bank's own PSX-ADPCM transcode
(`streamedPlan.bank`). Measured on a headless `--n64-rom <one-song .miniusf> --output-driver ff9
--export-psf` run: **"8 art(s), 270416 sample byte(s)"** — byte-count-identical to the N64 import's
transcode line ("1095896 source -> 270416 PSX-ADPCM bytes"), collection at text 0x110000. The
`--ff9-render` round trip decodes it cleanly (15 tracks, 470 notes, "0 dropped commands, 0 conditional
jump(s)") and renders THROUGH the embedded collection. FF9 is the target that answers the user's
request as stated.

## 180.3 The oracle A/B (docs measurement, both halves)

* **Original (oracle)**: ucode2/banjo, declared length 87 s, 20 s render, RMS L 1476.8 / R 1311.7.
* **FF9 export render**: 82.45 s whole-song at the file's tempo (the oracle's declared 87 s includes
  the fade window), 15 tracks kept, 470 notes.
* **Rhythm**: spectral-flux onset matching with a ±0.6 s shift search: **67/84 (0.60) oracle onsets
  matched within 90 ms** at +0.25 s; the FF8 self-contained file matches 66/84. The phrase structure
  survives the conversion; the unmatched onsets are the 254 note gates the N64 import rounds to the
  duration ladder ("no usable duration … an OoT delay-0 note whose length is sample-derived",
  `n64_import.cpp` — the docs/174 law's own measured trade), which re-articulate sustains.
* **Timbre**: the band-energy lens cannot separate the two exports (both low-pass heavy, L2 2.0 vs
  1.6 from the oracle) — the *structural* evidence (whose sample bytes are embedded) is the decisive
  identity, not the mix spectrum.

## 180.4 Fixes this round

1. **The FF9 engine store is now the user's own container** (`ff9.psf`), not the raw 0xF0000 prefix.
   The user's report ("it is trying to use the driver base probably because FF8 and 9's sample
   libraries and drivers haven't been cached yet") was half right: they WERE cached — but the ff9
   store held the raw prefix, which the export cannot use (`baseServesDriver` rightly refuses it; the
   writer's self-contained compose needs the document's PS-X EXE boot header, which this build never
   emits). `storeDriverEngine("ff9", …)` now names `ff9.psf`, the FF9 load prefers the container when
   the loaded song has a file (and **migrates an older raw store silently** — same provenance, more
   usable shape), and `driverEnginePath` serves the container once it exists. Measured after: the
   headless `--output-driver ff9 --export-psf` run composes from the store with NO picker
   ("driver ff9 base ff9.psf … OK").
2. **The FF8 trade is named where the user is looking.** An FF8 export of a foreign song now prints
   (detail list + status bar, catalogue key `export.trade.ff8.foreignSource`, en+ja): "this file
   plays the ff8.psflib library's own instruments — the song's converted samples are not embedded.
   To carry this song's own samples, export with the FF9 target."
3. **The no-base refusal names what to pick** for FF9 ("the FF9 export composes around your own FF9
   song's driver prefix — pick any FF9 .psf once and it is remembered and cached for next time").
4. `psfinfo --render` refuses FF8/FF9-family images ("no AKAO sequence header found"): it is the
   FF7-law renderer; the family renderers are `--ff8-render` / `--ff9-render`. Recorded so the next
   A/B reaches for the right tool.

## 180.5 Open

* **The FF8 target cannot carry a converted bank**: its self-contained compose flattens the user's
  ff8.psflib (FF8 driver + FF8 samples). Embedding the source collection like FF9 does means writing
  FF8's bank law into a composed image (the import derives FF8-law banks, but no writer writes them
  into an image yet) — the named trade is the honest state until that writer exists.
* **The 254-gate ladder rounding** (docs/174's trade) re-times OoT's sample-derived note lengths in
  ANY cross-target export; the oracle onset match (0.60) measures its audible size for this song.
* **The re-opened export's notation** is the target dialect's sequence (5322 spans re-decoded vs the
  source model's 4706; the baked envelope/program events the FF8/FF9 writers bake) — inherent to a
  dialect conversion, and the reason the exported file's piano roll never looks identical to the
  N64 source's.
