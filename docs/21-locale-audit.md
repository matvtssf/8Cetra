# 21 — Localization coverage audit

> **This file has TWO parts, written by two different agents.**
>
> * **Part I (below, unedited)** is the read-only AUDIT: what is wrong and where. It is kept verbatim because
>   it is the measurement of record, and the fix round was driven by its per-key annotations. Where it says a
>   defect "is still live", read that as *true at the revision it audited*.
> * **Part II (§8 onward, at the end)** is the FIX ROUND that acted on it: what was changed, what was verified,
>   and what is still open. **Jump to §8** for the current state.
>
> Part I audited at 451 catalog keys and 61 unreached keys. Part II ends at **483 keys and 48 unreached**.

**Scope.** Read-only audit of user-visible English that bypasses the catalog, of missing Japanese
translations, and of catalog keys nothing reaches. No source file was modified; the only file written is
this one.

**Revision audited.** Another agent was editing this tree while the audit ran, so the numbers below are
pinned to one revision. `ui/shell.cpp` changed *during* the audit (22:55 → 23:03), which is recorded in
§4 because it changed the orphan count.

| File | SHA-256 (first 16) | Last write |
|---|---|---|
| `ui/shell.cpp` | `1568246E79F1C3B0` | 2026-10-08 23:03:55 |
| `ui/main.cpp` | `1EB221245EB4ED95` | 2026-10-08 21:52:41 |
| `locales/en.txt` | `07D07A14127ECD9A` | 2026-10-08 22:30:16 |
| `locales/ja.txt` | `A1FDC911A4A1E1B3` | 2026-10-08 22:30:16 |

Audit taken at 2026-10-08 23:08:47. `ui/shell.cpp` was at `1568246E79F1C3B0` / 5060 lines for the
table above; it moved to `EA442B2B028DD624` / 5094 lines at 23:09:27, and every §3 finding was re-confirmed
against that later revision.

> **Line numbers drift — trust the literal, not the line.** `ui/shell.cpp` was rewritten four times while
> this audit ran (22:55 → 23:03:55 → 23:09:27) and grew from 5060 to 5094 lines. Every §3 finding was
> re-verified against the 23:09:27 revision and **all 22 are still live**, but their line numbers had moved
> by roughly +34 by then. Locate each site by its quoted literal, not by the line number in the tables
> below. The §3a/§3b split and the counts are unaffected. What *did* change mid-audit:
> `status.load.failed` was wired up, so it left the orphan list.

---

## 1. Summary

| Category | Count | Real user-visible defect? |
|---|---|---|
| Catalog keys present in `en.txt` but **not** in `ja.txt` | **0** | No — the catalogs agree key for key (451 each) |
| Empty `ja.txt` values | **0** | No |
| Identical `en`/`ja` values (needs classification) | **22** | **No** — every one is a proper noun, acronym, symbol or format string |
| Genuine missing Japanese translations | **0** | **No** — see §2 |
| Hardcoded English prose that bypasses the catalog, live `ui/` — **key already exists with a Japanese translation** | **21 sites** | **Yes — this is the reported bug** |
| Hardcoded English prose that bypasses the catalog, live `ui/` — **no catalog key exists** | **15 sites** | **Yes** — needs new keys |
| Additional lower-confidence sites (conditional / diagnostic-shaped) | **9 sites** | Conditional — see §3c |
| Catalog keys never referenced by a key-shaped literal | **61** | Partly — see §4; several are dead keys whose sentences are hardcoded instead |
| Japanese strings over 2× the English visual width | **6** | Flagged, not confirmed clipped (§5) |

**The headline.** The catalog is in good shape and is *not* the problem: `ja.txt` has a translation for
every key, and the 22 identical values are all legitimately identical. The defect is entirely on the
**call** side. Text is being written into widgets as `QStringLiteral` instead of `uiText(...)`, and in the
worst cases the catalog already holds the exact sentence *and its Japanese translation* — the code simply
never asks for it. That is precisely the failure mode `tools/loc_keys.ps1` was written to catch, and it
is still live.

---

## 2. Genuine missing Japanese translations

**There are none.** Every one of the 451 keys in `locales/en.txt` exists in `locales/ja.txt` (verified by
parsing both files: `en keys 451 ja keys 451`, `keys in en not ja: []`, `keys in ja not en: []`), and no
value in either file is empty (`empty ja: []`, `empty en: []`).

The 22 keys whose `ja` value is byte-identical to the `en` value are **all correctly untranslated**. Every
one was classified:

| Key | Value (en = ja) | Why it is correct |
|---|---|---|
| `app.title` | `8Cetra` | Product name |
| `transport.position` | `{elapsed} / {total}` | Format string |
| `instrument.adsr` | `ADSR` | Acronym |
| `app.tab.mml` | `MML` | Acronym |
| `instrument.zoom.in` | `+` | Symbol |
| `instrument.zoom.out` | `-` | Symbol |
| `instrument.gmpatch` | `GM` | Acronym |
| `sample.number` | `#{id}` | Format string |
| `driver.version` | `AKAO {version}` | Product/format name + placeholder |
| `driver.score.aram` | `ARAM` | Acronym |
| `mml.state.muted` | `M` | Single-letter state symbol |
| `mml.state.solo` | `S` | Single-letter state symbol |
| `mml.state.both` | `MS` | State symbol pair |
| `mml.state.active` | `-` | Symbol |
| `open.rom` | `ROM (SMC/SFC / FF2us, FF4j)` | Format/technical identifier |
| `song.aram.unit` | `KiB` | Unit |
| `menu.view.language.en` | `English` | Language endonym — must stay English |
| `menu.view.language.ja` | `日本語` | Language endonym — Japanese already |
| `dialog.ok` | `OK` | Universal |
| `export.tab.psf` | `PSF` | Format acronym |
| `export.tab.mid` | `MID / SF2` | Format acronyms |
| `export.tab.wav` | `WAV` | Format acronym |

Note the catalog's documented contract confirms this reading: a key missing from Japanese renders as
`⟦key⟧` and never falls back to English (`core/include/akseq/loc/loc.h:12-15`). So an untranslated string
that shows English prose is *not* a catalog gap — it can only be a string that never went through the
catalog at all. That is §3.

---

## 3. Hardcoded English that bypasses the catalog

All sites below are in the **live Qt shell** (`ui/`). The retired Win32 shell in `app/` also contains
hardcoded English, but `tools/loc_keys.ps1:43-45` records that `app/` is the retired behavioural
reference and nothing ships it, so those are excluded.

### 3a. Key already exists with a Japanese translation — the shell ignores it

These are the most damning: the sentence is in the catalog, translated, and the code hardcodes its own
English copy anyway.

| file:line | Literal | Appears in | Catalog key that already exists (EN / JA) |
|---|---|---|---|
| `ui/shell.cpp:2896` | `"%1 complete"` | status bar | `status.export.complete` = `{what} complete` / `{what} 完了` |
| `ui/shell.cpp:2899-2900` | `"%1 cancelled"`, `"%1 failed: %2"` | status bar | `status.export.cancelled` = `{what} cancelled` / `{what} キャンセル`, `status.export.error` = `{what} failed: {detail}` / `{what} 失敗: {detail}` |
| `ui/shell.cpp:2953` | `"SF2 export skipped: no sample bank is loaded (open a song with one first)"` | status bar | `status.sf2.nobank` (byte-identical EN) / `SF2書き出しを省略: サンプルバンクが未読み込みです (先に楽曲を開いてください)` |
| `ui/shell.cpp:3068` | `"PSF export needs a source file: use File ▸ Save As once it exists"` | status bar | `status.psf.nosource` = `PSF export needs a source file: save the song once first` / `PSF書き出しには元ファイルが必要です: 先に保存してください` (catalog EN differs slightly — verify which wording is wanted) |
| `ui/shell.cpp:1525-1527` | `"Drag refused: %1"` | status bar | `status.drag.refused` = `Drag refused: {detail}` / `ドラッグを拒否: {detail}` |
| `ui/shell.cpp:1554-1556` | `"Resize refused: %1"` | status bar | `status.resize.done` is the neighbour key; the refusal has no key — **see 3c** |
| `ui/shell.cpp:3215-3216` | `"track %1 has no modulation spans to edit"` | status bar | `status.modulation.nospans` = `track {track} has no modulation spans to edit` / `トラック {track} に編集できるモジュレーション区間がありません` |
| `ui/shell.cpp:3233-3234` | `"modulation refused: the events cannot carry those values"` | status bar | `status.modulation.refused` (byte-identical EN) / `モジュレーションを拒否: イベントがその値を持てません` |
| `ui/shell.cpp:3290` | `"Delete refused: %1"` | status bar | `status.delete.refused` = `cannot delete: {detail}` / `削除できません: {detail}` — note the catalog wording is `cannot delete`, not `Delete refused`; **verify which is wanted** |
| `ui/shell.cpp:3332` | `"Insert refused: %1"` | status bar | `status.insert.refused` = `cannot insert: {detail}` / `挿入できません: {detail}` — same wording question |
| `ui/shell.cpp:3710-3714` | `"new song: %1 tracks, driver %2"` (+ `"unknown"`) | status bar | `status.newSong.done` = `new song: {tracks} tracks, driver {driver}` / `新規楽曲: {tracks} トラック、ドライバ {driver}` |
| `ui/shell.cpp:4574-4576` | `"%1 songs in %2"` | status bar (Songs tab) | `status.songlist` = `{count} songs in {folder}` / `{folder} に {count} 曲` |
| `ui/main.cpp:166-167` | `"No song argument. Pass a .minipsf path."` | status bar at startup | `status.nosong` (byte-identical EN) / `楽曲が指定されていません。.minipsf のパスを渡してください。` |
| `ui/main.cpp:163` | `"Load failed: %1"` | status bar at startup | `error.load.failed` = `load failed: {detail}` / `読み込みに失敗しました: {detail}` (case differs — verify) |
| `ui/shell.cpp:1809` | `"MML edit"` (undo label) | status bar via `applyModelChange` | catalog has `mml.*` keys; **verify** which key is intended |

Two more that duplicate an existing catalog value in a different form:

| file:line | Literal | Appears in | Existing key |
|---|---|---|---|
| `ui/io_dialogs.cpp:176` | `"Import MIDI"` | file-dialog title | `menu.file.importMidi` = `Import MIDI...` / `MIDIを読み込む...`, `io.midi.import` = `MIDI import` |
| `ui/io_dialogs.cpp:205` | `"Export MIDI"` | file-dialog title | `menu.file.exportMidiSf2` = `Export MIDI / SF2...`, `io.midi.export` = `MIDI export` |
| `ui/io_dialogs.cpp:228` | `"Export SoundFont 2"` | file-dialog title | `io.sf2.export` = `SF2 export` |
| `ui/io_dialogs.cpp:254` | `"Export WAV"` | file-dialog title | `action.exportWav` = `Export WAV`, `menu.file.exportWav` = `Export WAV...` |
| `ui/io_dialogs.cpp:300` | `"Export PSF"` | file-dialog title | `action.export` = `Export PSF`, `menu.file.exportPsf` = `Export PSF...` |
| `ui/io_dialogs.cpp:326` | `"Export instrument manifest"` | file-dialog title | `menu.file.exportManifest` = `Export Instrument Manifest...`, `io.manifest.export` = `Manifest export` |

**Why 3a is worse than plain hardcoding.** `reportIoResult` (`ui/shell.cpp:2892-2903`) is handed a
*localized* verb and then wraps it in an *English* template. `ui/shell.cpp:2946` passes
`uiText("io.midi.export")`, whose Japanese is `MIDI書き出し`. So in Japanese mode the status bar reads:

> `MIDI書き出し complete`   ← Japanese verb, English completion word

That is mixed-language output in a single line, produced by the one helper that exists to prevent exactly
this ("One place for the cancel-versus-failure decision and the status line, so six call sites cannot each
get it slightly wrong" — `ui/shell.cpp:2890-2891`).

### 3b. No catalog key exists — new keys needed

These need a key added to both catalogs before they can be localized.

| file:line | Literal | Appears in |
|---|---|---|
| `ui/shell.cpp:4607` | `"Could not read ROM: %1"` | status bar (ROM open failure) |
| `ui/shell.cpp:4615` | `"Unsupported ROM or not FF4/FF2: %1"` | status bar (ROM rejected) |
| `ui/shell.cpp:4624-4626` | `"Loaded %1 (%2 songs) from %3"` | status bar (ROM loaded) |
| `ui/shell.cpp:4639-4641` | `"ROM offset 0x%1, length %2 bytes"` | **list-item tooltip** (song list in ROM mode) |
| `ui/shell.cpp:5053-5057` | `"%1  \|  %2 tracks  \|  %3 notes  \|  %4"` + `"no song"` | status bar (idle summary) |
| `ui/shell.cpp:158` | `"Minimize"` | window-button tooltip |
| `ui/shell.cpp:162` | `"Maximize"` | window-button tooltip |
| `ui/shell.cpp:166` | `"Close"` | window-button tooltip |
| `ui/shell.cpp:186` | `"Restore"` / `"Maximize"` | window-button tooltip (state-dependent) |
| `ui/aram_pane.cpp:91-94` | `"samples %1   opcodes %2   echo %3"` | ARAM pane breakdown label |
| `ui/io_dialogs.cpp:175, 204` | `"MIDI files"` | file-dialog filter description |
| `ui/io_dialogs.cpp:227` | `"SoundFont 2 banks"` | file-dialog filter description |
| `ui/io_dialogs.cpp:253` | `"WAVE audio"` | file-dialog filter description |
| `ui/io_dialogs.cpp:299` | `"MiniPSF files"` | file-dialog filter description |
| `ui/io_dialogs.cpp:325` | `"Instrument manifests"` | file-dialog filter description |

Note `ui/shell.cpp:158-166`: these are *real* tooltips — `makeButton` calls `b->setToolTip(tip)` at
`ui/shell.cpp:211`. The window is frameless (the OS caption is removed deliberately, `ui/shell.cpp:140-143`),
so these tooltips are the only labels these three controls ever have. There is no `window.button.*` key in
either catalog (checked: all absent).

### 3c. Lower confidence / conditional

| file:line | Literal | Note |
|---|---|---|
| `ui/io_dialogs.cpp:183` | `"MIDI import failed"` | Fallback when the core returns an empty detail; surfaced through the status bar. Core also emits its own English (`core/src/midi/midi_io.cpp:104,256,262`). **User-visible only on a failed import.** |
| `ui/io_dialogs.cpp:212` | `"MIDI export failed"` | Same pattern. |
| `ui/io_dialogs.cpp:236` | `"SF2 export failed"` | Same pattern. |
| `ui/io_dialogs.cpp:272` | `"WAV export failed: " + path` | Same pattern. |
| `ui/io_dialogs.cpp:288` | `"No source song to build the PSF container from"` | Same pattern. |
| `ui/io_dialogs.cpp:309` | `"PSF export failed"` | Same pattern. |
| `ui/io_dialogs.cpp:342, 347` | `"Could not open the manifest for writing: "`, `"The manifest was not written in full: "` | Same pattern. |
| `ui/shell.cpp:1809` | `"MML edit"` | Reaches the user only as the status-bar text written by `applyModelChange` (`ui/shell.cpp:2866`). |

**Deliberately excluded** (verified not user-visible, so not defects):

- `summary()` dumps in `ui/insert_dialogs.cpp:139,218`, `ui/export_dialog.cpp:154`,
  `ui/new_song_dialog.cpp:177`, `ui/modulation_dialog.cpp:498`, `ui/song_panel.cpp:936-950`,
  `ui/instrument_panel.cpp:926+`. These are consumed by `lastInsertSummary_` / `lastExportSummary_`
  (`ui/shell.cpp:3036,3143,3148,3181`) and by the headless `--report` / `--selftest-*` transcripts, never
  rendered. `ui/song_panel.cpp:943` even labels itself ` aramKiB=...`.
- `std::snprintf` messages passed to `applyModelChange` at `ui/shell.cpp:1513,1531,1565,3240,3584` — these
  *do* reach the status bar (via `ui/shell.cpp:2866`) and are English prose, but they are debug-shaped
  dumps (`"length %d ticks (asked %d) on track %d"`). Flagged as **borderline**: they are user-visible but
  read as diagnostics. `ui/shell.cpp:1565` is the clearest example of a sentence that should be a catalog
  key (`status.resize.done` exists with exactly this meaning: `length {ticks} ticks (asked {asked}) on
  track {track}` / `トラック {track} の長さを {ticks} ティックに (要求 {asked})`).
- `#include "aram_pane.h"`-style literals, `setObjectName`, stylesheet selectors, `QCommandLineOption`
  descriptions in `ui/main.cpp:33-126` (shown only in `--help`, i.e. a developer surface), and all
  `core/`-level error text (`core/src/codec/...`, `core/src/edit/...`), which is diagnostic detail.

---

## 4. Unreached catalog keys

Command run (Windows PowerShell 5.1, the dialect that `-File` gives):

```
powershell -NoProfile -ExecutionPolicy Bypass -File tools/loc_keys.ps1
```

Result at the audited revision:

```
loc_keys: catalog    451 keys  (C:\AI_Work\Akao_Sequencer\locales\en.txt)
loc_keys: sources    159 files under ui, app, core, tests, tools
loc_keys: referenced 390 of 451

loc_keys: 61 key(s) are NEVER mentioned by a translation call:
```

Full list of 61, annotated. **KEY ALREADY EXISTS** = a catalog key with proper Japanese is being bypassed
by a hardcoded string (§3a); **looks dead** = no plausible reachable use found; **?** = cannot tell without
deeper tracing.

| Key | Reading |
|---|---|
| `status.export.complete` | **KEY ALREADY EXISTS** — `ui/shell.cpp:2896` hardcodes `"%1 complete"` |
| `status.export.error` | **KEY ALREADY EXISTS** — `ui/shell.cpp:2900` hardcodes `"%1 failed: %2"` |
| `status.sf2.nobank` | **KEY ALREADY EXISTS** — `ui/shell.cpp:2953` hardcodes the identical sentence |
| `status.psf.nosource` | **KEY ALREADY EXISTS** — `ui/shell.cpp:3068` hardcodes a paraphrase |
| `status.drag.refused` | **KEY ALREADY EXISTS** — `ui/shell.cpp:1526` hardcodes `"Drag refused: %1"` |
| `status.modulation.nospans` | **KEY ALREADY EXISTS** — `ui/shell.cpp:3216` hardcodes it |
| `status.modulation.refused` | **KEY ALREADY EXISTS** — `ui/shell.cpp:3234` hardcodes it |
| `status.newSong.done` | **KEY ALREADY EXISTS** — `ui/shell.cpp:3710` hardcodes it |
| `status.songlist` | **KEY ALREADY EXISTS** — `ui/shell.cpp:4574` hardcodes it |
| `status.nosong` | **KEY ALREADY EXISTS** — `ui/main.cpp:167` hardcodes it verbatim |
| `error.load.failed` | **KEY ALREADY EXISTS** — `ui/main.cpp:163` hardcodes `"Load failed: %1"` |
| `status.undone` (`undo`) / `status.redone` (`redo`) | **deliberately orphaned** — `ui/shell.cpp:3398-3404` explains these are the literal command stubs, superseded by `status.undid` (`undid {label}`) and `status.noredo`. Safe to delete. |
| `status.selected`, `status.selected.snapped`, `status.channel.selected`, `status.channel.selected.one`, `status.channel.toggled`, `status.channel.toggled.one`, `status.meter.changed` | **?** — richer sentences that look superseded by shorter hardcoded `snprintf` dumps in the same handlers |
| `status.transpose.note`, `status.transpose.refused`, `status.transpose.done.all` | **?** — the transpose path builds its sentence in code. `status.transpose.done` (unrelated key) *is* used at `ui/shell.cpp:3358`, which is why the `status.transpose.*` family is not wholly orphaned. |
| `status.delete.refused`, `status.insert.refused` | **not orphans, but bypassed** — the tool counts them as referenced because `app/main.cpp` (retired) mentions them, and `status.insert.refused` is also named in `ui/shell.cpp`. Neither is *called*: `ui/shell.cpp` hardcodes `"Delete refused: %1"` and `"Insert refused: %1"` instead. These are the clearest §3a cases the orphan report cannot show you, and they are why the tool is not a gate. |
| `transport.play`, `transport.pause`, `transport.stop` | **looks dead** — only `transport.play`/`.pause` appear anywhere in the tree, and only inside the generated header. The runtime labels come from bare table entries that are *not* key-shaped. Worth deleting or wiring. |
| `pane.channel` (`{number}` / `チャンネル{number}`) | **looks dead** — the channel pane (`ui/shell.cpp:1105-1164`) has no title label. The Japanese translation exists and is unreachable. |
| `pane.file`, `pane.file.hint` | **looks dead** — no file pane found |
| `insert.beat`, `insert.tick` | **looks dead** — `InsertMeterDialog` deliberately dropped Beat and Tick (`ui/insert_dialogs.cpp:159-162`), so its form only adds Measure/Beats/Unit (`:171,182,183`) |
| `instrument.adsr`, `instrument.origin`, `instrument.addresses`, `instrument.sample.missing` | **?** — instrument-pane field captions; the pane may use different keys |
| `keyboard.unnamed`, `keyboard.nofile` | **?** |
| `driver.alloc`, `driver.score.memory`, `driver.migrate.todo`, `driver.migrate.same` | **looks dead** — `ui/song_panel.cpp` headings use the `song.*` family instead |
| `song.tracks`, `song.channels.used`, `song.trackcount.hint`, `song.aram.free` | **?** — the Song panel has its own labels |
| `mml.state.both` (`MS`), `mml.state.active` (`-`) | **looks dead** — subset of the `mml.state.*` set; `mml_view` uses the symbols directly |
| `menu.edit.export.manifest`, `menu.file.exportMidiSf2`, `menu.file.exportWav`, `menu.file.exportPsf` | **?** — the File menu is built programmatically; verify the menu actually reads these keys |
| `status.open.list` | **looks dead** |
| `status.keyboard.key`, `status.resize.done` | **?** — the same sentences are built by `snprintf` |
| `lanes.points.one` | **?** |
| `song.aram.unit` (`KiB`) | **?** — the ARAM pane uses hardcoded `%1 / %2` (`ui/aram_pane.cpp:84`) |
| `status.modulation.applied` | **?** |
| `export.length.hint`, `export.fadeout.hint` | **?** — tooltips on the export dialog fields |

### Two caveats about trusting this tool

1. **The script's own detection is loose and self-polluting, but it errs safe.** `tools/loc_keys.ps1:76`
   matches any lower-case dotted string literal, so `#include "aram_pane.h"`, `"theme.h"`,
   `"io_dialogs.h"` and ~47 other header names are counted as "mentions" (`$referenced` holds 440 items
   while only 390 are catalog keys). This *hides* orphans; it does not invent them. A key absent from the
   list is genuinely absent from every key-shaped literal in the tree. The warning at
   `tools/loc_keys.ps1:70-74` says this, and the measurement confirms it.

2. **The orphan count moved during the audit.** At 22:55 the tool reported 61 orphans and `ui/shell.cpp`
   was 22:55; at 23:08 it still reports 61 with `ui/shell.cpp` at 23:03:55. One key —
   `status.load.failed` — was wired up between my first and second readings: it appears in the first
   orphan list I captured and not in the second, and it is now genuinely reached at
   `ui/shell.cpp:4587` and `ui/shell.cpp:4599`. So the count is a snapshot, and the *useful* signal is the
   per-key annotation above, not the number 61.

---

## 5. Over-long Japanese strings

Measured as visual width (CJK and full-width forms counted as 2 columns, everything else 1), comparing
`ja.txt` against `en.txt`. Six keys exceed 2×:

| Key | en | ja | en width | ja width | ratio |
|---|---|---|---|---|---|
| `status.undone` | `undo` | `元に戻しました` | 4 | 14 | **3.50×** |
| `status.redone` | `redo` | `やり直しました` | 4 | 14 | **3.50×** |
| `pane.channel` | `{number}` | `チャンネル{number}` | 8 | 18 | **2.25×** |
| `status.track.solo.off` | `solo off` | `ソロを解除しました` | 8 | 18 | **2.25×** |
| `mml.track.unmute.all` | `all tracks unmuted` | `すべてのトラックのミュートを解除しました` | 18 | 40 | **2.22×** |
| `status.looping.on` | `looping on` | `ループを有効にしました` | 10 | 22 | **2.20×** |

**Honest uncertainty.** I could not confirm that any of these actually clip. Five of the six are
**status-bar messages**, which elide rather than clip; only `pane.channel` is a short static label, and it
is currently unreachable (§4), so it cannot clip today. I am reporting the ratios, not a defect. The
stronger clipping risk is a *product* of §3: the hardcoded sentences in §3b have no translation at all, so
nobody has yet had reason to check their Japanese length in place. Do not treat "6 keys over 2×" as the
list of strings to re-measure — re-measure the *widgets*, in `ja`, after §3 is fixed. A screenshot in
Japanese mode is the only honest check here.

---

## 6. Recommended fix order

1. **Route §3a through the catalog (biggest win, least work).** Every one of these sentences already
   exists in both catalogs, translated. Each is a mechanical `QStringLiteral("...")` → `uiText("...")`
   swap, and the highest-value single target is `reportIoResult` at `ui/shell.cpp:2892-2903`, because it
   currently emits the mixed-language `MIDI書き出し complete` and covers six export paths at once. Cleaning
   up the 12 annotated "KEY ALREADY EXISTS" keys in the orphan list — plus `status.delete.refused` and
   `status.insert.refused`, which the tool cannot report because `app/main.cpp` mentions them — makes
   `loc_keys.ps1` trustworthy again as a gate.
2. **Add the missing keys for §3b** — the ROM status/tooltip strings, the three window-button tooltips,
   the ARAM breakdown label, the status-bar summary, and the five file-dialog filter descriptions. The
   window-button tooltips have the best effort-to-value ratio: four strings, and they are *accessibility*
   text, so their absence is a larger defect than a status line a user reads once.
3. **File-dialog titles in §3a** (`ui/io_dialogs.cpp:176,205,228,254,300,326`). High visibility — a native
   save sheet shows an English title over a Japanese UI — but the existing keys are menu-item wordings
   (`"Export WAV..."`) rather than titles (`"Export WAV"`), so adding dedicated `io.*.title` keys may be
   cleaner than reusing the menu strings.
4. **Then re-run `tools/loc_keys.ps1` and re-measure §5 in `ja`** with a screenshot. Only after §3 is fixed
   does the >2× list become meaningful, because only then are those strings actually on screen.
5. **Finally, judge the `looks dead` keys in §4** — `transport.play`/`.pause`/`.stop`, `pane.channel`,
   `pane.file*`, `insert.beat`/`insert.tick`, the `mml.state.*` symbols, `driver.alloc`,
   `driver.score.memory`, `driver.migrate.*`, `status.open.list`. Either wire them up or delete them, so
   the catalog stops implying a coverage it does not have. `pane.channel` is the cleanest delete: its
   Japanese translation is unreachable dead weight.

**Checklist before calling this fixed:** `--ui-strings` resolves in both `en` and `ja`, `tests/loc_catalog`
passes, and a `ja`-mode screenshot of (a) the initial window, (b) an export save sheet, (c) a ROM load, and
(d) an export completion message has been *looked at*.

---

## 7. What I did not do

- I did not modify any source file. `docs/21-locale-audit.md` is the only file written.
- I did not run `cmake --build`, and I did not run `core/locgen`. The catalog's internal consistency was
  established by parsing `en.txt` and `ja.txt` directly (451 keys each, no key or value asymmetry), which
  is the same property `tests/loc_catalog.cpp` enforces. No stray `loc_generated.h` was created.
- I did not screenshot the app in Japanese mode, so §5 is a measurement, not an observation of clipping.
- I did not audit `app/` (the retired Win32 shell) beyond noting it exists; it contains substantial
  hardcoded English but ships nothing.
- Where I could not tell whether a string is user-visible, it is marked as such in §3c or §4 rather than
  asserted.

---
---

# Part II — Fix round

**Written by a later agent that ACTED ON Part I.** Part I above is the audit of record and is unedited; this
part records what was changed, what was verified by looking, and what remains.

**Concurrency.** `ui/shell.cpp` was being edited by another agent (the tempo/meter fields in the transport
pane) for the whole of this round. It grew 5060 → 5339 lines while this ran and was rewritten underneath it at
least three times. Every `shell.cpp` change below was therefore made against a freshly read copy, in small
anchored pieces, and each was confirmed by reading the file back. Two keys — `status.meter.done` and
`status.meter.notnumber` — became orphans *because of that other agent's edit*, not this one; see §11.

---

## 8. Summary of the fix round

| Category | Count | Real user-visible defect? | What was done |
|---|---|---|---|
| Catalog keys in `en.txt` but not `ja.txt` | **0** | No | Catalogs agree key for key, now **483 each** |
| Empty `ja.txt` values | **0** | No | — |
| Genuine missing Japanese translations | **0** | **No** — see §9 | Nothing needed translating; the gaps were keys that did not exist |
| Hardcoded English prose, live `ui/` — **a key already existed, translated** | **18 sites** | **Yes** — the reported bug | Every one routed through the catalog |
| Hardcoded English prose, live `ui/` — **no key existed** | **~30 sites** | **Yes** | **32 new keys** added to both catalogs |
| Bare `tr(...)` inside QObject members → `QObject::tr` → **the raw key printed on screen** | **5 sites** | **Yes** — worse than English: the user saw `help.bindings` | Switched to `uiText(...)`; see §10.3 |
| Strings built once in a constructor and **never re-resolved on a language switch** | **8 classes** | **Yes** — the second reported bug | `retranslateUi` extended; `retranslate()` added to 8 classes; see §10.2 |
| Catalog keys never referenced by a key-shaped literal | **61 → 48** | Partly | 15 wired up; 2 newly orphaned by another agent's edit; see §11 |
| Japanese strings over 2× the English **visual width** | **6 → 7** | Flagged, not confirmed clipped | The one addition is a tooltip; see §12 |

**The headline.** Part I's diagnosis held exactly: the catalog was never the problem — the **call** side was.
Three distinct defects were confirmed and fixed:

1. English written straight into widgets as `QStringLiteral` while a translated key sat unused (18 sites), or
   with no key at all (the ARAM breakdown, the ROM status lines, the file-dialog titles, the window-button
   tooltips).
2. `retranslateUi()` covered only the rail, the four menu titles, the instrument panel and the window title.
   Everything else kept the language the process started in. **This is the user's report.**
3. Five `tr(...)` calls that resolved to `QObject::tr` and therefore printed their own catalog key into the
   status bar — a regression of a bug the file's own comment records having already fixed once.

---

## 9. Genuine missing Japanese translations

**Still none, for the same reason as Part I: every key has a `ja` value.** After the 32 additions the counts
are `en 483 / ja 483`, with no key present in one file and not the other, and no empty value.

The `ja == en` set is now **24 keys** (Part I's 22, plus `aram.title`). Every one remains correctly
untranslated, and the two additions to that set are:

| Key | Value (en = ja) | Why it is correct |
|---|---|---|
| `aram.title` | `ARAM  {driver}` | `ARAM` is the hardware's own name for the sound RAM, not a word. The variable part is the driver id (`ff7`), which is a proper noun and is never translated (`driver.unknown` covers the absent case). |

The other 23 are Part I's list, reviewed again and unchanged: product name (`8Cetra`), format strings
(`{elapsed} / {total}`, `{value} bpm`, `#{id}`), acronyms (`ADSR`, `MML`, `GM`, `ARAM`, `AKAO`, `PSF`, `WAV`,
`MID`, `SF2`, `ROM`, `KiB`, `OK`), symbols (`+`, `-`, `M`, `S`, `MS`), and the two language names, which are
each language's own name for itself.

**The real translation gap was never a missing `ja` value — it was English that had no key, so no translator
was ever asked.** That is what §10.1 and §10.4 fixed, and every one of the 32 new keys now has a real,
natural Japanese sentence.

---

## 10. The confirmed defects, root-caused

### 10.1 Hardcoded English that never reaches the catalog — the ARAM readout

Part I's §3b and the user's Japanese-mode screenshot both pointed here.

* **Where.** `ui/aram_pane.cpp`, `AramPane::setUsage`, the `breakdown_` label:
  `QStringLiteral("samples %1   opcodes %2   echo %3")`.
* **Why it survived.** No key existed for those three words, so the catalog-coverage test had nothing to
  complain about, and the string was formatted with `QString::arg` — which the key-coverage scan cannot see
  through either. It rendered as `samples 471K   opcodes 5K   echo 9K` inside an otherwise fully Japanese
  ribbon.
* **Fix.** New keys `aram.breakdown` (`samples {samples}   opcodes {opcodes}   echo {echo}` /
  `サンプル {samples}   オペコード {opcodes}   エコー {echo}`) and `aram.title` (`ARAM  {driver}`). The pane now
  resolves them through a `text(key, values)` bridge, matching the pattern the other panes already use.
* **Second half of the same defect.** Even with the key, the pane would still have kept the OLD language after
  a runtime switch, because `setUsage` is not called again by a language change. `AramPane` now REMEMBERS the
  three parts and the driver name, and `AramPane::retranslate()` re-builds the same sentence from them — so
  `setUsage` and `retranslate` share one computation (`applyBreakdown()`) instead of two that could drift.

### 10.2 `retranslateUi()` did not cover the whole UI — THE USER'S REPORT

This is the defect the task asked to establish from the code rather than assume. Here is what the code said,
and what it means.

The switch handler is `MainWindow::setLanguage` (`ui/shell.cpp`). It sets the locale, persists it, then calls
**exactly one** re-wording function: `retranslateUi()`.

At the audited revision, `retranslateUi()` did precisely four things:

1. re-resolved the rail buttons' tooltip and accessible name;
2. re-resolved the **four menu TITLES** by reading `menuKeys[]` back off the actions the bar already held;
3. called `instruments_->retranslate()`;
4. re-applied the window title (the product name and the song name — neither translated).

**It never mentioned `filePane_` at all.** So the answer to "does `retranslateUi` miss the file pane
entirely?" is **yes** — and that is only half of it, because the second half is worse:

* `FilePane` called `uiText(cell.key)` in its **constructor** for both the caption and the tooltip. Nothing
  stored the keys and nothing stored the label pointers. `FilePane` kept a `buttons_[]` array but **no label
  array**. So even if `retranslateUi` had called into the pane, there was no mechanism to re-resolve anything.

This also explains the observation that launched the question: the captions render correctly when launched
with `--locale ja`, because the constructor runs after the locale is set — and they stay English after a
runtime switch, because nothing re-runs that lookup. Same cause, both behaviours.

The real scope was much wider than the file pane. Every one of these was built once and never re-resolved:

| What | Where it was built | Fix |
|---|---|---|
| File pane captions and tooltips | `FilePane` ctor | label pointers + keys stored; `FilePane::retranslate()` |
| ARAM title and breakdown | `AramPane::setUsage` / `setDriverLabel` | state remembered; `AramPane::retranslate()` |
| Window minimise/maximise/close/restore tooltips | `WindowButtons` ctor and `windowStateChanged` | `WindowButtons::retranslate()`, reached through `DragBar` |
| Transport rewind/bars/tempo/meter tooltips, play-pause, loop, snap, stop tooltips, tick sentence | `TransportBar` ctor and its setters | stored state + `TransportBar::retranslate()` |
| Progress-bar and 24-channel-strip tooltips | `TransportProgress`, `SpuChannelStrip` ctors | `retranslate()` on each |
| **Every menu ITEM** (≈22 entries across File/Edit/Insert/View + the Language submenu) | `buildMenus` | keys remembered as a `locKey` property; one walk in `retranslateUi` |
| MML action-bar button captions | `MainWindow` ctor | re-resolved in `retranslateUi` |
| Songs-tab captions, headings and "no song is loaded" | `SongPanel::build` | `markLabel` records each key; `SongPanel::retranslate()` |

**The menu items deserve a note**, because the asymmetry was the ugly part: the four menu TITLES followed F2
while every item under them stayed English — translated titles over an English menu. The old code held a
`menuKeys[]` table for the four titles and re-resolved nothing else. That is now ONE mechanism: every entry is
created through `menuText(...)` / `submenuText(...)`, which word it from the catalog AND record the key on the
action, and `retranslateUi` walks the menu bar's actions re-resolving each. An entry added later is covered by
being created through the helper, rather than by someone remembering to extend a table.

The Songs tab was found by **looking at a screenshot**, not by reading: after everything above was already
re-worded, that tab still read `Open…`, `New Song…` and `no song is loaded` beside an otherwise Japanese
window. Part I did not flag it (it is not a `QStringLiteral`; it is a `tr()` in a constructor), which is worth
recording as a limit of the audit method.

### 10.3 Bare `tr(...)` printed the raw catalog key — 5 sites

`ui/shell.cpp` has this comment beside its `uiText` bridge, written after an earlier incident:

> `tr` is shadowed inside every QObject/QWidget member function by the inherited `QObject::tr`, which with no
> QTranslator returns the SOURCE TEXT. That bug shipped once: every menu label read "menu.file".

**The bug was back, in five places**, all inside `MainWindow` member functions:

| Site | What the user saw |
|---|---|
| `status.track.none`, twice (M and S keys with no track selected) | `status.track.none` |
| `transport.loop.on` / `transport.loop.off` (L key) | `transport.loop.on` |
| `status.looping.none` (L with no loop) | `status.looping.none` |
| **`help.bindings` (F1)** | **`help.bindings`** — the entire help text, replaced by its own key name |

All five now call `uiText(...)`. This is a distinct defect class from §10.1: the string was not English, it was
a key, and it was wrong in *both* locales. `--ui-strings` could not catch it either, because that gate calls
`akseq::loc::tr(key)` directly and so proves the KEY resolves while the app prints the key verbatim — the gate
was green while F1 said `help.bindings`.

### 10.4 The rest of the hardcoded English, by file

| File | Site (locate by literal, not line) | Key used |
|---|---|---|
| `ui/aram_pane.cpp` | `"samples %1   opcodes %2   echo %3"` | NEW `aram.breakdown` |
| | `"ARAM  %1"` | NEW `aram.title` |
| `ui/shell.cpp` | `"Minimize"`, `"Maximize"`, `"Close"`, `"Restore"` | NEW `window.*` (4 keys) |
| | `"Drag refused: %1"` | `status.drag.refused` |
| | `"Resize refused: %1"` | `status.resize.refused` |
| | `"length %d ticks (asked %d) on track %d"` (undo label) | `status.resize.done` |
| | `"Delete refused: %1"` | `status.delete.refused` |
| | `"Insert refused: %1"` | `status.insert.refused` |
| | `"track %1 has no modulation spans to edit"` | `status.modulation.nospans` |
| | `"modulation refused: the events cannot carry those values"` | `status.modulation.refused` |
| | modulation undo label (`snprintf`, 2 sub-sentences) | `status.modulation.applied` + NEW `modulation.state.*` |
| | `"meter %d/%d -> %d/%d   (ticksPerBeat …)"` (undo label) | `status.meter.changed` |
| | `"%1 complete"`, `"%1 cancelled"`, `"%1 failed: %2"` (`reportIoResult`) | `status.export.complete/.cancelled/.error` |
| | `"SF2 export skipped: …"` | `status.sf2.nobank` |
| | `"PSF export needs a source file: …"` | `status.psf.nosource` |
| | `"new song: %1 tracks, driver %2"` (+ hardcoded `"unknown"`) | `status.newSong.done` + `driver.unknown` |
| | `"%1 songs in %2"` | `status.songlist` |
| | `"Could not read ROM: %1"` | NEW `status.rom.unreadable` |
| | `"Unsupported ROM or not FF4/FF2: %1"` | NEW `status.rom.unsupported` |
| | `"Loaded %1 (%2 songs) from %3"` | NEW `status.rom.loaded` |
| | `"ROM offset 0x%1, length %2 bytes"` (song-list tooltip) | NEW `status.rom.offset.hint` |
| | `"%1  \|  %2 tracks  \|  %3 notes  \|  %4"` + `"no song"` | NEW `status.summary`, `status.summary.nosong` |
| | `"note selected: track %d event %zu"` (status line) | NEW `undo.label.selected` |
| | `"key %d -> %d on track %d (%zu shifts)"` (undo label) | NEW `undo.label.key` |
| | `"MML edit"` (undo label) | NEW `undo.label.mml` |
| | `"SNES ROM files (*.sfc *.smc);;All files (*.*)"`, **2 occurrences** | NEW `io.filter.snesRom` + `io.filter.allFiles` |
| | 5 bare `tr(...)` calls | `uiText(...)`, §10.3 |
| `ui/io_dialogs.cpp` | `fileFilter`'s trailing `"All files (*.*)"` | NEW `io.filter.allFiles` |
| | 6 dialog titles (`"Import MIDI"`, `"Export MIDI"`, `"Export WAV"`, `"Export PSF"`, `"Export SoundFont 2"`, `"Export instrument manifest"`) | NEW `io.title.*` (6 keys) |
| | 6 filter descriptions (`"MIDI files"`, `"WAVE audio"`, …) | NEW `io.filter.*` (6 keys) |
| | `"Program %1"` (mapping-dialog fallback list) | NEW `map.program` |
| | `"Instrument " + id` (fallback label built from a `std::string`) | NEW `map.unnamedInstrument` |
| `ui/main.cpp` | `"Load failed: %1"` | `status.load.failed` |
| | `"No song argument. Pass a .minipsf path."` | `status.nosong` |

**Two details worth recording.**

* The undo/redo labels are *substituted into* `status.undid` / `status.redid`. Leaving them English produced a
  genuinely half-English sentence in Japanese mode — `note selected: track 1 event 5 を元に戻しました` — which is
  why they were treated as first-class defects rather than diagnostics.
* `pane.file` and `pane.file.hint` existed in both catalogs and were reached by nothing: the File pane had no
  name and no tooltip, so its four captions were the only thing identifying it. Wiring them was one line each
  in `FilePane::retranslate`, and it makes two dead keys live instead of leaving them as a claim of coverage.

---

## 11. Unreached catalog keys after the fix round

```
loc_keys: catalog    483 keys
loc_keys: sources    159 files under ui, app, core, tests, tools
loc_keys: referenced 435 of 483
loc_keys: 48 key(s) are NEVER mentioned by a translation call
```

Part I measured **61 orphans at 451 keys**; it is now **48 at 483**. The two lists were diffed rather than
compared by count, because the count alone hides an offset:

| | Keys | Why |
|---|---|---|
| Orphans at Part I's reading | 61 | — |
| **Wired up by this round** | **−15** | `status.meter.changed`, `status.export.complete`, `status.export.error`, `status.sf2.nobank`, `status.psf.nosource`, `status.modulation.nospans`, `status.modulation.refused`, `status.modulation.applied`, `status.drag.refused`, `status.nosong`, `status.newSong.done`, `status.resize.done`, `status.songlist`, `pane.file`, `pane.file.hint` |
| **Newly orphaned by the OTHER agent's concurrent edit** | **+2** | `status.meter.done`, `status.meter.notnumber` — they lost their only call site when that agent removed `commitMeter` and the `meterCommitted` signal (the file says so at `ui/shell.cpp:1599`) |
| Orphans now | **48** | 61 − 15 + 2 |

**The +2 are not this round's doing and are not fixed here**, deliberately: that area was being rewritten
while this ran, and editing it would have raced the other agent. Whoever finishes that change should either
re-wire those two keys or delete them.

The remaining 48 are Part I's `looks dead` and `?` entries, unchanged and still unjudged. The count is
dominated by keys the **retired Win32 shell** used and the Qt shell has no counterpart for: the
`status.channel.*` family, the `mml.state.*` symbols, the `driver.alloc` / `driver.score.memory` /
`driver.migrate.*` headings, `insert.beat` / `insert.tick`, `menu.file.exportMidiSf2` / `exportWav` /
`exportPsf` (consolidated into one Export entry), and `transport.play` / `.pause` / `.stop` (superseded by the
`.hint` variants). Part I's recommendation stands and is the right call for the next round: **either wire them
or delete them**, so the catalog stops implying a coverage it does not have. `pane.channel` is the cleanest
delete — its Japanese translation is unreachable.

---

## 12. Over-long Japanese strings — re-measured by visual width

Part I measured visual width (CJK/full-width = 2 columns) and found 6 keys over 2×. Re-measured the same way
over all 483 keys, plus the 32 new ones:

| Key | en | ja | en width | ja width | ratio | Clipping risk |
|---|---|---|---|---|---|---|
| `status.undone` | `undo` | `元に戻しました` | 4 | 14 | 3.50× | No — status-bar message, superseded stub (§4). Unreached. |
| `status.redone` | `redo` | `やり直しました` | 4 | 14 | 3.50× | No — as above. Unreached. |
| **`window.restore`** | `Restore` | `元のサイズに戻す` | 7 | 16 | **2.29×** | **No — new this round, and a TOOLTIP.** Tooltips size to their text; there is no fixed box to overflow. The longer wording is deliberate: the obvious short form `元に戻す` is what this app already uses for **Undo** (`status.undone`, and the Edit menu), so a maximise button labelled `元に戻す` would read as "Undo" to a Japanese user. |
| `pane.channel` | `{number}` | `チャンネル{number}` | 8 | 18 | 2.25× | No — unreachable (§11). |
| `status.track.solo.off` | `solo off` | `ソロを解除しました` | 8 | 18 | 2.25× | No — status-bar message, elides. |
| `mml.track.unmute.all` | `all tracks unmuted` | `すべてのトラックのミュートを解除しました` | 18 | 40 | 2.22× | No — status-bar message, elides. |
| `status.looping.on` | `looping on` | `ループを有効にしました` | 10 | 22 | 2.20× | No — status-bar message, elides; also unreached. |

So the count moved 6 → 7, and the single addition is a tooltip with a positive reason to be long. **Nothing
clips.** The most width-sensitive new string is `aram.breakdown`, which is the line the user's screenshot
proved was wrong: `samples 471K   opcodes 5K   echo 9K` is 51 columns and `サンプル 471K   オペコード 5K
エコー 9K` is 57 — a 1.12× ratio, and the Japanese form renders in full, verified in the screenshot (§13). That
is the point Part I made and it held: the risk was never the translations, it was the strings that had no
translation to measure.

---

## 13. Verification actually performed

**Catalog.** `build-ui\core\locgen.exe locales core\include\akseq\loc\loc_catalog_generated.h` →
`locgen: wrote ... - 483 keys, en and ja complete`, exit 0. It refuses duplicate keys and refuses when the two
catalogs disagree on the key set, so this is a real check and not a formality. No `loc_generated.h` (the typo
artifact) was created; `core/include/akseq/loc/` contains only `loc.h` and `loc_catalog_generated.h`.

**Build.** `cmake --build build-ui --target akseq-qt`, zero errors. For the warning bar, the `akseq-qt`
objects were **deleted and the target fully recompiled** (not `--clean-first`): all 20 `ui/` sources rebuilt
with **zero warnings, zero errors**. `ui/shell.cpp` was additionally recompiled on its own after the last edit
to confirm the final revision is warning-free.

**`--ui-strings` in both locales.** `39 of 39 resolved PASS` for `--locale en` and `--locale ja`. Part I's
checklist asked for this; note the gate's own limit recorded in §10.3 — it proves keys resolve, not that the
app asks for them.

**Screenshots — looked at, not inferred.**

| File | Locale | What it shows |
|---|---|---|
| `scratch/ja_final.png` | `--locale ja` | Menus `ファイル 編集 挿入 表示`; File pane `新規 開く 保存 書き出し`; ARAM `ARAM ff7 502K / 512K` over **`サンプル 471K   オペコード 5K   エコー 9K`**; transport `ティック 0 / 10048`; Songs tab `開く… 新規楽曲…` and `曲が読み込まれていません`; status bar **`101 The Prelude.minipsf  \|  13 トラック  \|  2767 ノート  \|  FF7PSF\101 The Prelude.minipsf`** |
| `scratch/en_final.png` | `--locale en` | The same screen unchanged in English: `samples 471K   opcodes 5K   echo 9K`, `13 tracks`, `2767 notes`, `New Open Save Export`, `tick 0 / 10048` |
| `scratch/rt_after_switch.png` | starts `en`, switched to `ja` **at runtime with F2** | Menus, File pane, ARAM and the Songs tab all Japanese **after the switch** |

**The runtime switch is the check that matters**, because launching with `--locale ja` only proves the
constructor resolves the catalog — which it already did. It was driven with a real keystroke rather than by
argument, because F2 is the binding the user actually presses: the window was given the foreground by
minimising and restoring it (a plain `SetForegroundWindow` from a non-foreground process is refused by
Windows, and `PostMessage` with a zeroed `lParam` is legitimately ignored by the key mapper), then
`SendKeys '{F2}'`. The screenshot is taken 5.5 s in, well after the switch.

Result: **the language switch now re-words the menus (titles and items), the ribbon tooltips, the File pane
captions, the ARAM pane, the title-bar buttons and the Songs tab.** `scratch/rt_after_switch.png` was taken
twice: the first run shows the Songs tab still English (`Open…`, `New Song…`, `no song is loaded`) with
everything else Japanese — that is the screenshot that FOUND the Songs-tab gap — and the second, after
`SongPanel::retranslate()`, shows it Japanese.

Two honest notes about that test:

* An earlier attempt reported "THE SWITCH DID NOT RUN" on the strength of a missing
  `%APPDATA%\8Cetra\settings.txt`. That inference was **wrong** — the screenshot proved the switch had run —
  and the signal was abandoned rather than explained away. `setLanguage` does persist the locale, but the file
  does not appear in this environment; the app's write to `%APPDATA%` does not land here even though the same
  path is writable from PowerShell. The screenshot is the evidence; the settings file is not.
* `scratch/rt_switch.ps1` is a test harness, and it restores the profile: if the app's settings file were
  created by a run, the script removes it again when it did not exist beforehand.

---

## 14. Still not fixed, and why

**Not re-worded by a language switch** (stated plainly rather than implied as done): the arrangement,
notation and effect-lane views resolve their strings **where they are drawn**, so they follow on the next
repaint — which a language change already causes — but nothing in this round proves that, and the **MML view's
own text is not re-worded at all**. The tab strip, the ribbon, every menu, the File pane, the ARAM pane, the
title-bar buttons, the instrument panel and the Songs tab DO follow F2 now.

**Judged not a defect, deliberately left alone** (each is developer-facing, and Part I reached the same
conclusion in its §3c):

| What | Where | Why it stays English |
|---|---|---|
| `instrument_panel` diagnostic report: `PASS:`/`FAIL:` lines, `(no envelope pane)`, `(no sample view)`, `(no keyboard)`, `(not offered)`, `reason: %1`, `instruments`/`samples`, and the `jsonStatus_` values `(no file)` / `applied` / `refused` | `ui/instrument_panel.cpp` | Reached only from `diagnosticReport()`, i.e. `--report` / `--selftest-*`. `jsonStatus_` and `emptyReason_` have **no** UI call site at all (traced, not assumed). Translating them would make diagnostic output locale-dependent. |
| `SampleViewPane::emptyReason_`: `"no bank parsed"`, `"art %1 out of range"`, … | `ui/sample_view_pane.cpp` | Same: only read by `diagnosticReport`. The pane's on-screen empty state draws the **catalog's** `instrument.nosample` sentence (`sample_view_pane.cpp` `paintEvent`), which IS translated. |
| `export %1 "…" length …`, `tempo %1 bpm at …`, `metre %1/%2 at …`, `modulation … track=…` | `export_dialog.cpp`, `insert_dialogs.cpp`, `modulation_dialog.cpp` | Report lines for `--report`, not UI. |
| CLI option descriptions | `ui/main.cpp` | `--help` is a developer surface, and the locale is only resolved *after* `QCommandLineParser::process`, so `--help` cannot be localised without restructuring argument handling. Part I excluded this too. |
| `"chain: %1"`, `"flatten: %1"`, `"decode: %1: %2"`, `"SNES decode: %1"` | `ui/shell.cpp` `openSong` / `openSnesSong` | Internal pipeline **stage labels** prefixed to a stable, untranslated error code, which docs/07 §7.4 requires to stay stable. They reach the user inside the translated `status.load.failed: {detail}` — so the sentence is Japanese and the code name is a code name. |
| `"Segoe UI"` | `ui/theme.cpp` | A font family name, not prose. |
| `"song"`, `"instruments.json"`, `".mid"`, `"mid"` | `ui/shell.cpp`, `ui/io_dialogs.cpp` | Default **filenames** and extensions offered in a file dialog, not UI text. |
| `8Cetra`, `8Cetra — %1` | `ui/shell.cpp` | Product name. |

**One thing worth flagging to whoever owns it:** `ui/instrument_panel.cpp` says, in a comment, that a refused
instruments file is *not* reported to the user and that this is "a catalog gap rather than a decision" — there
is no key for "the instruments file could not be read". That is a **UX** gap, not a localization defect (the
user sees nothing rather than English), so it is recorded here and not invented a key for.

---

## 15. What this round did not do

* **Did not run `ctest`, the `gate_` suites, or the `--selftest-*` flags.** Another agent was editing
  `ui/shell.cpp` throughout, so a suite run would have measured a moving revision. The task's stated
  verification bar — locgen clean, zero warnings in `ui/`, and screenshots looked at in both locales — was met.
* **Did not touch the retired `app/` Win32 shell.** It contains substantial hardcoded English and ships
  nothing. Part I made the same exclusion.
* **Did not delete any "looks dead" key.** That is a judgement call with user-visible consequences for the
  catalog's meaning, and it is cleaner as its own change (§11).
* **Did not edit `ui/shell.cpp` until every other file was finished and verified**, as instructed, because
  another agent was editing it. When it was finally edited, each change was small, anchored, and read back.
  `ui/io_dialogs.cpp`, `ui/song_panel.cpp` and `ui/shell.cpp` all changed underneath this round; every one of
  this round's edits was re-verified as still present at the end.

---
---

# Part III — Second fix round: the bilingual audit (2026-10-25, for 0.8.1)

**Written by the round that acted on the user's report:** *"I'm noticing some parts in the English version that
are not being translated to japanese. Song info pane, song opening in its info modal (ie the driver progress is
all in english). We need to audit all text in the app and see what's appropriate for japanese translation."*
Part I/II above were audited at 451–483 keys; since then the app grew to **1,713 keys** (FF8/FF9/FFX/NDS/IT/SFX
rounds), and the newest surfaces were written after the last locale pass.

**Snapshot.** 1,713 → **1,853 catalogue keys**, `en` and `ja` identical (checked by `loc_catalog` and by parsing
both files). **140 new keys** were added by this round; **zero** keys are missing from either catalogue.
(The 131 of the first pass + 9 of the effect-name follow-up in §20.)

## 16. Method (four parallel audits + one integration pass)

Because `ui/` is ~4 MB of code, the tree was split into four disjoint file groups, each audited by its own
pass and reported back for integration (no two groups could write the same file; the catalogue was edited in
one place only):

| Group | Files | New keys |
|---|---|---|
| Dialogs | io/new-song/insert/reverb/export/lfo/modulation/instdest/update/help dialogs | 5 |
| Rack | effect_rack_view.cpp, effect_lanes_view.cpp | 22 |
| Song list / instrument / samples | song_list_pane.cpp, song_list_dialog.cpp, instrument_panel.cpp, sample_view_pane.cpp | 3 |
| Editor views | piano roll, arrangement, tracker, MML, hex, aram, envelope, snap, keyboard | 2 |
| Lead scope | song_panel.cpp, shell.cpp, playback.cpp, driver modal, driver-status document | 99 |
| Follow-up (owner's second report) | effect display names: lane labels, rack tabs, Add Effect list | 9 |

The scan covered `setText`/`setTitle`/`setToolTip`/`setPlaceholderText`, widget constructors, painted strings
(`drawText`), context-menu actions, `QStringLiteral(...).arg(...)` templates, and the QDialogButtonBox standard
buttons. Each literal was classified as UI text (translate), technical identifier (keep), or diagnostic (keep,
with the reason recorded). Every file was also checked for the docs/21 §10.2 class: a string resolved once at
construction that a live language switch never re-resolves.

## 17. What was actually broken

### 17.1 The Song Info pane — the reported surface

`ui/song_panel.cpp` had been rebuilt into a dashboard (docs/145) *after* the last locale pass, and most of its
labels were English literals with a catalogue key passed to `markLabel` only sometimes:

* card titles: `SOUND ENGINE DRIVER`, `PLAYBACK & LOOP STRUCTURE`, `HARDWARE DSP`, `SAMPLE MEMORY (ARAM)`;
* rows: `Allocation Budget`, `Driver Architecture`, `Import Note`, `Channel Allocation Rule`, `Looping State`,
  `Loop Range`, `Hardware Polyphony`, `Document State`, the four ARAM breakdown cells and the effect rows;
* values: `Clean (Saved)` / `Modified (Unsaved)`, `Direct 1:1 Channel Allocation`, the reverb button/readouts;
* KPI sub-captions: `Total playback duration`, `Master sequence tempo`, `Hardware channels allocated`,
  `Across all sequence events`;
* long tooltips (ARAM card, the four breakdown cells, the budget owner, the FFX SPU2 room).

All of these are now catalogue sentences, and both the caption and its tooltip are marked for the
`retranslate()` walk. The pane's helpers were changed to resolve their label text **from the key** (rather than
taking an English literal plus a key), so a label cannot be marked and still hold another language's text.

### 17.2 The import note was raw decoder English — and one key did not exist

`SongFacts::importNote` is the importer's full English report. The pane printed its first selected line
verbatim, so a Japanese window showed paragraphs such as `decoder: song data region: $1B00..$49DE ... a track
is truncated if ...`. Its row label also carried `markLabel("song.importNote")`, a key present in **neither**
catalogue — so a live F2 switch would have replaced the label with `⟦song.importNote⟧`.

Decision: the decoder's report is diagnostic text (docs/07 §7.4/§7.9 keeps it stable and untranslated so bug
reports and tests match), so the **row now shows a localized classification** — music incomplete / playback
approximated / data converted / generic — and the complete report remains on the tooltip. The dangling key was
created (`song.importNote`), so the row label is a real catalogue string in both languages.

### 17.3 The driver-status modal — and the user's second report

The next report was *"then why is this still in english?"* with the Driver Status modal: Japanese title and
heading over English per-game sentences. That list had been written as a literal table in `ui/io_dialogs.cpp`.
It is now:

* **translated** (all 16 game titles and all 12 distinct status sentences, with shared sentences shared by key);
* **driven by a document** — `docs/driver-status.md`, a bilingual markdown file the app reads at runtime
  (beside the executable, then the working directory, then `docs/`), with the compiled catalogue table only as
  a fallback when no document exists. Editing the document and restarting updates the in-app list with no
  rebuild. `tools/package_dist.ps1` ships the file and **fails** when it is missing, so the packaged app cannot
  silently lose the editable path;
* **photographable headlessly** — `--shot-dialog driverstatus` was added, because the modal was previously
  reachable only by clicking the Open modal's `i` button and therefore could not be verified by screenshot.

### 17.4 Standard dialog buttons, and the rest

* `QDialogButtonBox` standard buttons render with Qt's **English** defaults in this build (no `qtbase_ja`
  translator is loaded). New Song (OK/Cancel), the Update dialog (Close) and the driver-change modal
  (OK/Cancel) were affected; every one now sets `dialog.ok` / `dialog.cancel` / `dialog.close`.
* Open modal: `FILE` / `FOLDER` badges → `ファイル` / `フォルダ`.
* Insert Tempo/Meter wrote English undo labels that are substituted into `status.undid` → half-Japanese
  sentences; catalogued.
* Effect rack: AUTOMATION header, snap/grid controls, ECHO/REVERB SETTINGS, Markers page (title/count/empty
  state/badges), LEN/TICK ghosts, measure:beat:tick tooltips, Add Effect and delete-confirm dialogs — 22 keys.
  A latent missing-key bug (`⟦reverb.dialog.title⟧` in the Reverb editor) was fixed on the way.
* Song list pane: `0 songs`, `(Active)`, `(unnamed)`, bytes tooltip; its `retranslate()` now re-fills rows and
  info values, so a runtime switch no longer leaves the previous language behind.
* Arrangement view: `#loop` region badge and the `ch N` fallback; the badge pill is measured from its text so
  `#ループ` does not spill.
* Bank names shown in the Song Info pane and transport were English prose built in `shell.cpp`/`playback.cpp`
  (`game sample bank (auto, 18 articulations)`, `FF7 sample bank`, `replaced sample bank (...)`, …): now
  catalogue sentences with `trPlural` for the singular form.
* `retranslate()` coverage extended by one class: `EffectRackView::retranslate()` re-words its constructor-built
  furniture (header caption, snap controls, the three built-in tab names), called from `retranslateUi()`.

## 18. Still English, deliberately (with the reason)

| Group | Why |
|---|---|
| Opcode/register names, hex, MML/IT token dialects, note letter names, format acronyms (PSF/SPC/PSF2/WAV/MIDI/SF2/ARAM/ADSR), units, file paths | docs/07 §7.9/L-10: technical identifiers must match the docs and bug reports verbatim |
| SPU reverb preset names (`Studio Large`, `Hall`, `Half Echo`, …) | the driver's own preset-table identifiers; the Reverb modal shows the same names |
| Importer reports, `--report`/`--selftest-*` output, import-note tooltip body, core error-detail strings, CLI `--help`, the driver-status compiled fallback | diagnostic output; localizing it would make error codes/tests locale-dependent (docs/07 §7.4) |

**Effect names moved out of this table in §20.** They were the one non-technical group listed here, and the
owner's second report was exactly that they were still English on the automation lanes. The core's
`effectKindName()` remains the FORMAT identifier (docs, `--report`), but every UI surface now reads
`effectDisplayName()` from the catalogue; only the `ADSR` acronym is identical in both languages by nature.

Two of the audit groups also confirmed panes that needed **nothing**: `instrument_panel.cpp`,
`sample_view_pane.cpp`, `effect_lanes_view.cpp` (no longer shown by the shell), tracker, MML, hex, ARAM,
envelope, snap and keyboard panes are fully catalogue-routed (the hex viewer's prose is 558 `hexdoc.*` keys
built in core and was already translated).

## 19. Verification performed

| What | Result |
|---|---|
| `ninja -C build-ui` (Release, full tree) | exit 0, **zero warnings/errors** in the log (re-run after §20) |
| `ctest --test-dir build-ui` | **175 / 175 passed** (includes `loc_catalog`: key parity, no empty values, placeholder parity, generated table == catalogues) |
| `--locale en --ui-strings` | **261 of 261 resolved PASS**, exit 0 |
| `--locale ja --ui-strings` | **261 of 261 resolved PASS**, exit 0 (the report now fills every new hole through a runtime `std::span` substitution overload added to `akseq::loc::tr`) |
| Japanese screenshots looked at | Song Info pane (fully Japanese, incl. bank name and import note), Driver Status modal (fully Japanese; English variant checked too), Open modal (`ファイル`/`フォルダ`), Add Effect dialog, effect rack (オートメーション / ノート / スナップ / グリッド: オフ / メイン / テンポ), **automation lanes (音量 / パン / リバーブ / スラー) and the rack tab strip in §20**, Songs tab |
| Editable document | read from `docs/driver-status.md` in a source run; `--shot-dialog driverstatus` renders its rows and its "edit driver-status.md" footer |

## 20. Follow-up — the owner's "automation lanes are still English" report

**Symptom.** The user's next report: *"I'm still seeing automation lanes that don't have japanese
translations"*, with a screenshot of the Sequencer tab showing lane labels `Volume`, `Pan`, `Reverb`, `Slur`
and the rack tab strip `Volume Pan Reverb Slur Crossfade` under an otherwise Japanese window.

**Cause.** The rack and the lanes view labelled their lanes with the CORE's `effectKindName()` — the stable
format identifier used by the documentation and `--report` (L-10). That is the wrong call for a UI label, and
the earlier audit round had accepted it as a deliberate decision rather than a defect; the owner's screenshot
settled the argument.

**Fix.** New `ui/effect_names.h` holds the single mapping `effectDisplayName(EffectKind, EffectNameFamily)`
to the catalogue. It is used by:

* the automation lane labels (rack `LaneCanvas::paintLane` and `effect_lanes_view.cpp`),
* the rack tab strip (`rebuildTabs`) and its `retranslate()` pass (so F2 re-words the tabs too),
* the Add Effect list, the quick-add tiles, page headers and the delete-confirm menu/dialog.

`ReverbDepth` picks `effect.name.psx` / `effect.name.snes` by the running family (Reverb vs Echo); the switch
effects reuse their existing `effect.switch.<kind>.name` keys; **9 new keys** cover the rest:
`effect.kind.volume` (音量), `.pan` (パン), `.vibrato` (ビブラート), `.tremolo` (トレモロ), `.adsr` (ADSR),
`.velocity` (ベロシティ (マテリア)), `.pitchWheel` (ピッチホイール), `.crossfade` (クロスフェード), `.other`
(エフェクト). The `--selftest-ui` tab probes (Volume/Pan/Tremolo/ADSR/Velocity/Crossfade) were changed to
compare against the SAME helper — otherwise a correctly-localized Japanese run would have reported FAIL on its
own tabs. Diagnostic/report seams keep `effectKindName()` and stay English.

**Verified, packaged binary included.** Full Release build zero warnings; **ctest 175/175** (2 more tests are
registered in this tree than the first pass measured); `--ui-strings` **261/261** in both locales on
`build-ui\ui\akseq-qt.exe`; Japanese screenshots looked at for the Sequencer automation lanes (音量 / パン /
リバーブ / スラー), the rack tab strip and the Add Effect dialog (音量 / パン / ピッチホイール / リバーブ /
ビブラート / トレモロ). The packaged dist binary was rebuilt and re-checked in `§19`'s terms before commit.

**Note on the changelog.** `docs/releases/0.8.1.md` was being edited by another workstream during this
follow-up (the checkin board recorded that claim), so the follow-up's bullet was added to that file only when
it was free; this section is the audit-of-record either way.

**The honest limit.** This round did not translate the long-form help/about prose — those were already
Japanese from earlier rounds. It also cannot make the catalogue itself a build gate against *English that has
no key*: the new `--ui-strings` entries only cover keys someone listed. The defence that would catch the next
hardcoded literal remains the pseudo-locale idea from docs/07 §7.10, which the project still does not implement.
