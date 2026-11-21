# 218 — The SNES instrument definitions now carry their VGM Sound Sources attribution

**Status: data round, 2026-11-21.** The `source` field of the FF4, FF5, FF6, FF7 and Chrono Trigger
SNES definitions was filled from the community **NEWER VGM Sound Sources** workbook, using GridCraft's
live copy (`C:\Users\I'm Mat Man\Downloads\NEWER VGM Sound Sources.xlsx`, saved 2026-11-21 12:11) and
the two detailed sheets it links from its **Square-Enix** tab:

* Final Fantasy Sound Sources (Detailed) —
  <https://docs.google.com/spreadsheets/d/1dBn9BG4zlEw1StR1uhNB57bRxRRnbo3hGP8Y-5iB-W4/edit>
* Square Enix Sound Sources (Detailed) —
  <https://docs.google.com/spreadsheets/d/1swEjvyvZQ2S44jTTS68sy9N817yCuoCsMpx_Y7S6h4M/edit>
  (this one has only Final Fantasy and Dragon Quest stubs at present; it supplied no rows here)

The workbook asks to be credited. The research is by the **VGM Resources community** and the
contributors named on each tab: the Final Fantasy detailed sheet credits **Mudstep, OKayDoKay,
AquaMIDI**, with the detailed sheets maintained by Mudstep, Aged String and Seshpai, and the
Square-Enix tab is maintained by Mudstep. This document and the JSON field values are the application
of their work; the findings are theirs.

## 218.0 AI-assisted prefill — read this first

**Some of the Source values in these definitions were prefilled by an AI from the VGM Sound Sources
workbook, and some of those prefills are wrong.** They were copied from the sheet as leads, not
verified by listening, spectral analysis, or a hardware check. The sheet itself marks rows UNKNOWN and
"Stuff to Find"; those were kept. The owner has since corrected the FF4 rows listed in §218.3a and the
FF5 oboe in §218.3b, but the remaining prefills must be treated as **unconfirmed**.

The correction policy is: keep the AI/sheet value visible, add the owner-confirmed value in front of it,
and never silently replace a claim with another. The Driver Status list carries the same warning in
brief so a user meets it before trusting a Source field.

---

## 218.1 What changed

Every value is a provenance note, not a claim that was re-measured here. The format is:

```
VGM: <Company/Manufacturer> - <Product> | <Path/Bank> | <Program/Preset>
```

Empty columns are omitted, exactly as the sheet leaves them. `VGM: UNKNOWN …` means the sheet's own
Sample row says **UNKNOWN**; it is not a failed lookup by this round. `VGM: Stuff to Find …` is the
sheet's own "Stuff to Find" heading, quoted so the uncertainty stays visible. A source that is
merely absent from a game's section is written `VGM: not listed …`, which is different from UNKNOWN.

| File | Rows filled | Mapping used |
|---|---|---|
| `library/banks/ff4.instruments.json` | 22 (ids 1–22) | id = the sheet's hex sample number `$01..$16` |
| `library/banks/ff5.instruments.json` | 35 (ids 6–40) | ids 6–34 = `$01..$1D` (offset 5); the sheet's last six are matched by name because the bank stores them out of sheet order |
| `library/banks/ff6.sample_library.json` | 71 (all rows) | indices 9–71 = `$01..$3F` (offset 8); indices 1–8 are the ROM-resident effects |
| `library/banks/ff7.instruments.json` | 93 (programs 0–92) | program = the sheet's `Sample N` (0-based) |
| `library/banks/ct.sample_library.json` | 87 (all rows) | by instrument name against the Square-Enix tab's Chrono Trigger section; there is no detailed CT tab |

**FF4 keeps its measurement evidence.** The file already carried a long `measured:` note on each row
(where the name came from, and which descriptive names the audio contradicted). The new value is
prefixed and the measured note kept after ` || `, so nothing established by that earlier round was
deleted:

```
"source": "VGM: Roland - U-220 | Tone | F-067: Strings 2 [A5] || measured: looped (BRR end+repeat), …"
```

**FF6 and CT now use the same field as the rest.** FF6's manifest had no `source` field at all, so the
field was added. CT's manifest already had `source`, but it was the **generated extraction fact**
(`rom` or `spc`) that `tools/make_ct_sample_library.py`, `tools/make_ct_rom_slot_map.py` and
`tools/name_ct_samples.py` compared with exact string equality. That fact moved to a new **`extraction`**
field (same values, same semantics), and `source` now holds the VGM attribution like every other game.
The CT generator writes `extraction`, carries `source` across a regeneration, and the three tools compare
`extraction`.

Both sample-library generators carry the new field across a regeneration, keyed by the row's stable
identity (`key` for FF6, `sha256` for CT), so a future re-run will not wipe this pass:

* `tools/make_ff6_sample_library.py` — `carried_source` / `_carry_source`
* `tools/make_ct_sample_library.py` — `carry_previous` now includes `source`; `extraction` is generated

## 218.1a The Source box reads one rule for every driver

The panel used to show the FF7 target catalogue's source for every imported song, because the shell
applies that catalogue to the pane for the mapping modal. Two facts now feed the box, in this order:

1. **The song's own definition** — FF4/FF5/FF7 read their `instruments.json`; FF6/CT have no such file,
   so their bank carries `AkaoBank::articulationSources` from the sample library.
2. **The FF7 target catalogue** — only when neither of the above has a value.

The bank stamps `AkaoBank::sourceDriverId` (`ff4`/`ff5`/`ff6`/`ct`), so an import that has already been
converted to FF7 still reads its own definition rather than FF7's. The panel caches the definition's
sources by program and by articulation (FF4's sample ids are 1-based, and FF6's program map is per song),
so the row the user sees and the source it shows are the same record.

## 218.2 Unknowns, kept as unknowns

| Definition | Sheet-UNKNOWN | Stuff to Find / not listed |
|---|---|---|
| FF4 | 2 (ids 5 pipe organ, 11 electric piano) | — |
| FF5 | 5 (ids 24 picked bass, 28 Hoo! Chant, 29 metal pad, 30 synth chord, 32 clavinet) | — |
| FF6 | 21 | 8 resident SFX (not listed) |
| FF7 | 42 | — |
| CT | — | 11 Stuff to Find + 38 not listed (mostly snapshot-only SFX and percussion not itemised on the tab) |

The FF5 count matches the detailed tab's own header: "5 samples are unknown for this game."

## 218.3 The mappings that needed a judgement

**FF5's tail is not in sheet order.** The sheet's `$1E..$23` are Steel Drum, Conga, Shaker, Claves,
Guiro, Clap. The bank stores those six as ids 40, 35, 36, 37, 39, 38 (Steel Drum is at ROM
`0x1BF7CB`, after the percussion). Matching by name — not by position — covers each source exactly
once. The first 34 rows do align by position, and their lengths fit the sheet's instruments (for
example id 15 `fm1` is 1,232 samples against sheet `$0A` Marimba; id 28 `perezpadro` is 8,000 against
`$17` Hoo! Chant).

**FF7 sample 17.** The detailed sheet's Sample 17 says `Bass Drum / UNKNOWN`; our program 17 is named
`Mdaiko`, a drum, and the Square-Enix tab's own FF7 section names `E-MU Systems - Proteus/3, Bank 0,
067 Miya Daiko` used in "The Turks' Theme, One-Winged Angel". The main-tab value was used for 17. This
is the one row where the two sheets disagree and a name identifies the source; it is recorded here
rather than quietly overwritten.

**FF4 ids 2 and 3.** The sheet calls `$02`/`$03` "Piano High"/"Piano Low"; the definition calls them
`guit`/`piano`. The source values follow the sheet's sample numbers (both U-220 piano tones). The
names were not changed; this document is the place the disagreement is recorded.

**Chrono Trigger has no detailed tab.** The Square-Enix section gives 17 source rows plus 12
"Stuff to Find" entries, not a sample-numbered list. The map therefore uses the instrument name:
`clap` → EastWest 87 CLAP LGE1, `conga` → AMG Conga 2 Tone, `kick` → AKAI MIX10KICK, `timpani` →
Kurzweil 975 Timpani, `clave` → K2000 Dyn Percussion, `sitar` → AKAI SITAR 3, `baby` → King Records
Koka-on, and so on. Rows whose names match no row on the tab are marked `not listed`, and the tab's
own uncertain headings are preserved as `Stuff to Find` (Power Snare, Power Tom, Shaker, Strings,
Crash cymbal, Music Box, OH Voice/Chant, FM pad, Fretless Bass, Orchestral Snare, Guiro). A name-based
match is weaker evidence than a sample-number match; it is labelled as such here and in the field
value (`CT` values do not claim a sample number).

## 218.3a The owner's FF4 corrections (2026-11-21)

The FF4 section is not fully documented, so the owner supplied the first-hand corrections after the
sheet pass. They are now the primary value, with the sheet's contradicted claim kept after it:

* **The five drum rows are Kurzweil K1200 Pro I, `100 Bank`, program 8 `16 Kit / Roll / Perc`** — the
  heavy snare (id 14), heavy kick (id 15), regular snare (id 12), regular kick (id 13) and pedal hi-hat
  (id 17). The sheet had the kick and hi-hat on `000 Bank 37 Clean Kit 1`; those two are corrected. The
  patch list is <https://www.k1000.net/sounds-pro1.htm> (100 Bank #8 is written "16 Kit / Roll/ Perc").
* **`dbass` is K1200 `36 Dual Bass`; the marimba is K1200 `27 Bright Marimba`** — both as the sheet says,
  now marked `user-confirmed`.
* **Strings (id 1), trumpet (id 6) and flute (id 7) are from the Roland U-110's banks**, not the U-220
  tones the sheet names. The exact U-110 patch is not established, so the value says so rather than
  inventing one.
* **The rest of the percussion (ids 18–22) is also from the Roland U-110's banks**, contradicting the
  sheet's E-MU/Yamaha rows.
* **The crash (id 16) is from the E-MU Emulator III**, most likely the version used in the E-MU Proteus 1
  rock kit (the sheet's Proteus 1 attribution is the likely relative, not an independent source).

Owner-supplied claims are tagged `user-confirmed:`; the previous `VGM:` value is retained in square
brackets where the two disagree. They are recollections about hardware, not re-measurements by this
round, and are recorded as such.

**FF5 oboe (id 20).** The owner confirms it is Roland and says to put it at the **L-CD1** level: it uses
the same bank as FF6's oboe, with a different sample. The sheet's `Woodwind #2 | P2 Oboe 1 [B4]` detail
is kept in brackets rather than presented as the confirmed patch.

## 218.4 Verification

The data files were round-tripped through Python's `json` decoder after the edit and re-emitted with
their own indentation (2 spaces for the instrument catalogues, 1 for the two sample libraries); a
no-op round trip is byte-identical. The generators pass `py_compile`. The instrument-catalogue gate
and the model tests are run as recorded below.

**Measured 2026-11-21:**

* `python -m py_compile tools/make_ff6_sample_library.py tools/make_ct_sample_library.py` — PASS.
* `python tools/check_generated_provenance.py --check` — 0 stale or unstamped generated headers; the
  FF6 header was re-stamped with `--write` after the generator gained the carry-over (its only change
  is the one provenance line; the generated data is unchanged).
* `ctest --test-dir build-ui -R "gate_instrument_catalog|instrument_model"` — **2/2 passed**.
  `gate_instrument_catalog` reports 40 checks / 0 failures; `instrument_model` reports 443 checks / 0
  failures (its FF4-input check SKIPs because the legacy `instruments/ff4.instruments.json` does not
  exist, as before this round).
* A JSON re-read of all five files — PASS, and a decode/re-emit round trip is byte-identical at each
  file's own indentation. Counts: 87/87 CT rows carry `vgmSource`; 71/71 FF6 rows carry `source`;
  22/22 FF4, 35/35 FF5 and 93/93 FF7 mapped rows carry `VGM:` values; all 22 FF4 rows still carry
  their `measured:` note.
* The FF6 runtime name scan was simulated against the edited manifest from the `"samples"` key
  (`core/src/play/akao_bank.cpp`): **71 names, first `sfx1`/`sfx2`, last `marimba`/`crowd`** — the
  source fields did not shift the name join.

## 218.5 Limits

* The source strings are **the sheet's claims**, copied as the sheet writes them; this round did not
  re-audition any sample against a source library, and no audio analysis was used to fill a value.
* The sheet's spelling is preserved (`Roland - U-220`, `Club50 - Foundations`, `Optical Media
  International - Universe of Sounds`), including its own typos such as `Synclaiver` and `Parition`.
  The project's "do not reinterpret patch names" rule applies to quotations like these.
* The FF7 detailed tab is explicitly a work in progress ("things may be incomplete or inaccurate");
  its 42 UNKNOWN rows are left as UNKNOWN rather than filled from the main tab's track-level examples.
* The source values are UI data, and this round wires them through: the FF4/FF5/FF7 catalogues and the
  FF6/CT banks now feed the same Source box, and the mapping-modal target catalogue no longer replaces
  it. Verified by screenshots of the Instruments tab on FF4 (`VGM: Roland - U-220 …`), CT
  (`VGM: EastWest …`) and FF6 (its resident `sfx1` row correctly reads the sheet's UNKNOWN/not-listed
  state); the FF5 route uses the same bank id + definition map.
