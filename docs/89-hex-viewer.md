# The MML tab's hex viewer

Status: written 2026-10-19. The feature is implemented and verified; §6 is the reproduction recipe and §5
lists the limits rather than hiding them. This document is the design record of the hex viewer and, in §7,
the record of two pre-existing defects the work found.

The user's request, verbatim:

> "someone told me that they would love to have a hex viewer to see the details of an SPC or PSF. I'm thinking
> it would be nice if we included that in our MML tab in that extra space. Could you add that please, and show
> real time changes, as well as if possible, have the ability to click on hex numbers in the SPC/PSF/ROM and
> give an explanation of what effect/function/note/etc that the user is looking at when that hex number is
> clicked."

That is three requirements, and they are one feature: a hex dump of the document the session has loaded
(SPC/PSF/ROM — the container, not only the decoded model), which reflects edits as they happen ("real time
changes"), and which answers a click on any byte with what that byte IS in its format ("effect / function /
note / etc"). §1 is what was built for each, §2 is what a click can say per format, §3 is how the three are
wired into the existing shell, and §4 is the measurement.

## 1. What was built

### 1.1 The pane lives in the MML tab, in the right column, with the explanation below the grid

`MainWindow::buildUi` now puts the MML tab's page in two parts: a **horizontal** `QSplitter`
(`objectName "mmlHexSplit"`, non-collapsible, equal stretch, initial 720/640) with the existing `MmlView` in
the left column and the new `HexPane` in the right column. Inside `HexPane` a second, **vertical** splitter
(`hexSplitter`, 3:2, initial 520/300) holds the hex grid on top and the byte explanation below it.

**THE LAYOUT IS THE USER'S, AND IT CHANGED ONCE.** The first version stacked the MML text over the hex pane
with the explanation beside the grid; the user's correction:

> "put the hex viewer on the RIGHT now the bottom. Please split the top pane into two columns, and put the hex
> viewer in the right column. The byte explanation section can go BELOW. It makes no sense to put two thin
> views of text vertically, it leaves too much open space on the right side."

So the tab body is two columns — MML text left, hex viewer right — and the explanation is the bottom half of
the right column, where it can use the column's full width for a long format rule.

This is the "extra space" the user meant: the MML tab had a full-height text pane and nothing else.

### 1.2 `HexPane` — the widget (`ui/hex_view.h`, `ui/hex_view.cpp`)

The pane the shell inserts. It owns three things:

* **the source selector and follow toggle** — a `QComboBox` (`hexSourceCombo`) whose rows name the documents
  the shell offers, and a checkable "Follow playhead" button (`hexFollow`, checked by default);
* **the grid** — a custom-painted `QAbstractScrollArea` (`hexGrid`) with a zero-padded address column, sixteen
  `%02X` bytes per row, an ASCII column, one colour per `hexdoc::ByteRole` from the Theme's new `hex*` fields,
  the live span bytes filled with `theme.hexLive` under the text, and the selected byte with
  `theme.hexSelection`. Clicks and the full keyboard (arrows / Page / Home / End / Ctrl+Home/End) move the
  selection; the follow scroll is forward-only, for the reason `MmlView::applyHighlight` records;
* **the explanation panel** (`hexExplanationTitle`, `hexExplanation`) — filled from
  `HexDocument::explain(offset)` on every selection: the one-line answer, the paragraph, and the structured
  fields.

No colour literals: every `QColor` is a Theme field, and stylesheets interpolate tokens (`theme.paneBg.name()`
etc.). The grid paints only visible rows, so a 64 KiB ARAM (4,096 rows) and a multi-megabyte ROM are the same
cost per frame.

### 1.3 `core/hexdoc` — the explanation model (`core/include/akseq/hexdoc/hex_document.h`)

The format knowledge lives in core, not in the widget, so the answers are testable without a `QApplication`.
A `HexDocument` is:

* `bytes` — the data as loaded (the program image, the `.spc`, the `.psf`, a ROM);
* `regions` — named, coloured spans ("AKAO sequence header", "track 3 stream", "ARAM $1C00 song data",
  "S-DSP register 0x4C", "iNES header") with the address the span starts at;
* `notes` — a per-byte explanation where the format defines one;
* `timelines` — one per decoded track: tick → byte range, so the playhead can highlight the bytes of the
  events that are sounding right now.

The public reads are `regionAt`, `roleAt`, `addressAt`, `explain`, and `spansAtTick`. `explain` is total: an
unannotated byte still names its region and says so; a past-the-end offset says that too. Five builders:
`sequenceImage` (AKAO V1 program image), `psfContainer`, `spcContainer`, `nesRom`, `snesRom`.

### 1.4 Which documents the shell offers

`MainWindow::buildHexSources` builds the selector's rows from the shell's own state, in this order, and only
when each one is really this song's data:

1. **Sequence program image** — only when the loaded model IS the image's own FF7 AKAO sequence. The gate is
   `hexSequenceMatchesImage_`, set by the native FF7 decode path in `openSong` and cleared by every load that
   converts (FF8/FF9/SNES/NES/MIDI, new song). For a converted song `flattened_` is the FF7 *host* image and
   `seq_` is a conversion; annotating those bytes as the song's notes would be a confident explanation of the
   wrong bytes, so the row is not offered.
2. **The loaded container** — the PSF file, the `.spc`, or a ROM, kept in `documentBytes_` by the load path
   (`openSong`, `openSpcBytes`, `openRom`, `openNesRom(ForCheck)`; cleared by new song and MIDI import). This
   is what makes "the details of an SPC or PSF" the CONTAINER's details, not only the model's.
3. **The supplied `.spc` snapshot**, when it is a different document — an FF5 ROM song is synthesised from
   the cartridge into a real snapshot (`sourceSpcBytes_`), so both the snapshot (the music's own bytes) and
   the cartridge (what the user opened) are offered.
4. **The open ROM**, when the ROM is not already row 2.

### 1.5 Real time

Two clocks, both wired to existing sites:

* **The model.** `refreshFromModel` (every load and every edit that goes through it) marks the documents
  dirty and rebuilds immediately when the MML tab is visible. `applyModelChange`, undo and redo call the new
  `refreshModelViewsForEdit`, so the panes show the edited model — a transposed note's explanation names the
  new key while the immutable source byte is unchanged, which is exactly what "the view follows the model"
  means here.
* **The playhead.** The transport poll calls `refreshHexLiveSpans(tick)` with the same tick the MML pane gets.
  The shell asks the CURRENT document for `spansAtTick`, so the highlight comes from the document on screen,
  not a second rebuild. A document without a timeline (a container source) ignores it.

Rebuilds are deferred while the tab is hidden (`hexNeedsRefresh_`): decoding a 64 KiB SPC per keystroke while
the user is on the Sequencer tab would be work nobody can see.

### 1.6 Click → explanation (and seek)

`HexPane::byteSelected` carries the offset; the pane has already filled the explanation from `explain`. The
shell's `onHexByteSelected` then does what the MML pane's click already did: if the byte belongs to a decoded
event, `seekTo(event.tick)` and say so in the status bar. A byte that is not an event (a header field, a
driver table, a sample byte) explains itself and moves nothing.

### 1.7 Headless surface

* `--selftest-hex` — the end-to-end check in §4.4 (exit 3 when the fixtures are absent, never a pass).
* `--hex-show <sourceIndex>:<offset>` and `--hex-note` — put a real byte under the selection before a
  screenshot; `--hex-note` finds the first note so a photograph needs no knowledge of a fixture.
* `--report` prints one `hex:` line and one `hex-source N:` line per document (kind, bytes, regions, notes,
  selected offset, explanation title).
* ctest: `hex_document` (fixture-free, 319 assertions) and `hex_view` (the app's `--selftest-hex`).
* `tools/selftests_all.ps1` gains the `selftest-hex` row with its two fixture folders, so the
  "every `--selftest-*` flag exits 0" bar covers it.

Localization: the pane's labels and source rows are catalog keys (`hex.*`, in `en` and `ja`);
`retranslateUi` rebuilds the source rows so the names follow a runtime language change. Byte explanations
are diagnostic text and stay English, like the engine's other reports.

## 2. What a click says, per format

### 2.1 The AKAO V1 program image (FF7 PSF)

The whole program image, annotated from the decoded `Sequence`:

* **header** — "AKAO", id, size and declared length, reverb type, the six-byte BCD timestamp
  ("1996-12-18 22:46:34"), and the 24-bit track mask, each byte named;
* **track pointer table** — every entry, the stored offset, and the destination computed by the format's own
  rule (the value is relative to the END of the two-byte slot), in sequence and PSX addresses;
* **every event byte** — opcode: track, tick, mnemonic; for a note the musical name and length and the key
  and sounding ticks; for a command the decoded operand and meaning; the detail carries the format rule
  (a note byte is pitch class × 11 + length index, indexed into the delta-time table; a tie extends the
  previous note; a rest advances the clock). Operand bytes get their own notes with index, value in decimal
  and hex (signed where it differs), and for the four relative branch opcodes the computed destination;
* **bytes the decoder did not reach** — inside a decoded track's span but not claimed by any event (a
  conditional-branch-only destination or alignment) are `Unmapped`, named honestly rather than given a
  guessed meaning.

### 2.2 The PSF container

The 16-byte header field by field (magic, version, reserved size, program size, CRC-32), the reserved block,
the stored program (a zlib stream whose decompressed size is named, from `parsed.exe.size()`), and the tag
section: `[TAG]` then every raw `key = value` line (title, artist, length, fade, `_lib`, `utf8`) at its own
offset with the value decoded.

### 2.3 The SPC snapshot

* the 0x100-byte header: the 27-byte signature, the ID666 tag-format text, the CPU registers at the offsets
  `loadSpc` itself reads (PC included), the 32-byte ID666 title and the game title;
* ARAM as a nested region whose address is the ARAM address (`fileOffset - 0x100`);
* the song, when the driver inside is one this build decodes: for FF5 (and FF4 through its own decoder) the
  relocation header, the song-data range, every note and command byte at its own ARAM address with track and
  tick, the driver's note-length / command-length / handler tables, the sample-directory entries and each
  sample's measured BRR range, and the echo buffer from the DSP's ESA/EDL registers; bytes of the song region
  the decoder did not reach are `Unmapped`;
* the 128 S-DSP registers by name: the per-voice block (VOL L/R, PITCH L/H, SRCN, ADSR1/2, GAIN, ENVX, OUTX),
  the globals (MVOLL/R, EVOLL/R, KON, KOFF, FLG, ENDX, EFB, PMON, NON, EON, DIR, ESA, EDL) and the eight FIR
  taps.

A snapshot whose driver is neither is still readable — generic regions, and a subtitle that says why the song
was not decoded.

### 2.4 ROMs

* **iNES**: signature, PRG/CHR bank counts, flags6 (mirroring, battery, trainer, four-screen, mapper low
  nibble), flags7 (mapper high nibble, NES 2.0 bits), the trainer block, the PRG and CHR ranges, and the
  engine bank at the offset `probeNesRom` found the driver's tables in, named by game.
* **SNES cartridge**: the internal header at 0x7FC0 (LoROM) or 0xFFC0 (HiROM), validated by map mode and by
  checksum + complement = 0xFFFF, with title, map mode, cartridge type, ROM/SRAM size, region, developer,
  version, checksum pair and the reset/IRQ vectors; the rest is cartridge data. **No per-song annotation**,
  and the subtitle says so: this build converts a ROM's music into its editing model and does not retain the
  ROM address of every note.

### 2.5 The shared vocabulary

`ByteRole` is the colour key and is deliberately coarse: `Header`, `PointerTable`, `Opcode`, `Operand`,
`Unmapped`, `Container`, `ContainerData`, `Ram`, `Driver`, `Sample`, `Dsp`, `RomHeader`, `RomData`. The Theme
carries one colour per role (`Theme::hexOpcode` …), so the grid's colours and the explanation cannot disagree
about what a colour means.

Note names use the same octave convention as the piano roll (`key / 12 - 1`, MIDI 60 = C4): two views of one
model must not name the same note an octave apart. This was a defect found during the screenshot review —
§7.2.

### 2.6 The explanation page is localized

The user's follow-up: *"please don't forget the jp locale for the explanations page."* Everything the page
SAYS now goes through the project's locale catalog (`akseq::loc`): every title, every detail paragraph, every
field name and its prose values, every region name — **558 `hexdoc.*` keys** with a real Japanese translation,
English reproduced character for character. The English output is unchanged, measured two ways: the 322
pre-localization assertions still pass, and a pre-change baseline hash of every explanation across 24 documents
(synthetic AKAO/PSF/SPC/iNES/SNES plus the real FF7 Prelude image, an FF5 and an FF4 `.spc`) differs by zero
lines after the change.

Identifiers stay identifiers in both languages: opcode mnemonics (`ProgramChange`, `LoopEnd`…), S-DSP register
names and ids (`KON`, `EON`, `SRCN`…), hex spellings, note names (`E4`), format signatures and code identifiers
quoted in explanations. A Japanese sample for the synthetic sequence's first note byte:

```
0x8001011A: トラック1、ティック0: 音符 E-1（16分音符、12 ティック）
音符バイトは 音階クラス * 11 + 音長インデックス です。このバイト 0x30 = クラス 4、インデックス 4 なので、
デルタタイム表から 16分音符、12 ティック が得られます。 … (フィールド: カテゴリ = 音符, キー = 4, …)
```

The documents are built with the locale in force when they are built, and the shell's language-change path
already ends in `hex_->retranslate(); refreshHexView();`, so switching the UI to Japanese re-words the page in
place. A new fixture-free test section (section [7] of `tests/hex_document.cpp`) asserts it: Japanese title,
detail and field names, the identifiers preserved, no English "Track" left behind, and English restored when
the locale switches back.

## 3. Wiring, in one paragraph

`buildUi` builds the splitter and connects `HexPane::byteSelected` to `onHexByteSelected` and
`HexPane::sourceChanged` to a live-span refresh. `refreshFromModel` marks the documents dirty and rebuilds if
the MML tab is visible; `onRailChanged` consumes the flag when the tab is shown; the transport poll calls
`refreshHexLiveSpans(tick)` next to `MmlView::setPlayheadTick`. The load paths call `setLoadedDocument` with
the file bytes they already read, and `clearLoadedDocument` when a load has no document (a new song, a MIDI
import). It is a VIEW: nothing in it writes bytes; the editor's writes go through the undo stack and the
sequence model, and the hex documents are rebuilt from the result.

## 4. Verification (measured 2026-10-19)

### 4.1 Build

**0 warnings, 0 errors** — the ui target builds with `/W4 /permissive- /WX` (a warning is a build failure) and
core with `/W4 /permissive- /we4062`.

The FINAL build/test/screenshot/package evidence of this round was taken from a **clean git worktree checked out
at the commit that landed this feature** (`git worktree add … 540f304`, Release/Ninja, the same Qt kit and the
main tree's fixture directories linked in). That was deliberate rather than convenient: the shared main
checkout was carrying another workstream's in-flight edits (`ui/shell.cpp`, `ui/playback.cpp`, a new
`snes_sample_transplant` test) from about the middle of this round, and an earlier attempt to rebuild
`build-ui` hit `LNK1104` because the user's running 8Cetra window held its executable (reported, never worked
around by killing the app). A clean worktree at this commit is the only tree whose build proves THIS change
rather than a mixture — the same technique docs/88 §10 records for the previous round. The packaged binary
(§4.7) is the artefact every claim below was re-checked against.

One environment finding, recorded because it made the first packaged run look broken while the product was not:
the **cwd-local `akseq-settings.txt` had `mcpActive=1`**, and with that setting every akseq-qt binary in this
checkout — including one built before this feature — completes its work and then exits `0xC0000409` at
shutdown, regardless of the working tree. Runs from a clean working directory (no settings file) exit 0. It is
an in-app-MCP shutdown issue (docs/47's server), not a hex-viewer one, and it is reported here rather than
silently worked around: the verification commands in §6 therefore run with `--exit-after` from a directory
without that settings file.

### 4.2 The fixture-free unit test

`.\build\tests\hex_document.exe` (clean worktree) → **`checks: 346 passed, 0 failed`**, seven sections (AKAO
image, PSF, SPC, iNES, SNES cartridge, degenerate inputs, Japanese explanation page), exit 0. Three assertions
were added by the layout/format review pass: a note byte's detail must state the pitch-and-length rule (not the
generic fallback), the same byte must spell the note's octave the way the piano roll does, and a negative
octave must use one hyphen (`E-1`, not `E--1`). Twenty-four more are the localization section: Japanese title,
detail, field names and fallback sentences, identifiers left alone, and English restored after the locale
switches back.

### 4.3 The suite

`ctest --test-dir build --output-on-failure -j 4` (clean worktree) → **121/121 passed**, including
`hex_document` and `hex_view` (the app's `--selftest-hex`). The count is 121 rather than 120 because the other
workstream's `snes_sample_transplant` test is in the same commit. `--selftest-ui` is green in the same suite;
`loc_catalog` → **9800 checks passed, 0 failed** (the 558 new `hexdoc.*` keys are in both catalogs with
matching placeholders, and the generated table matches both files).

`tools\selftests_all.ps1 -BuildDir build` → **11 run, 0 failed, 0 skipped** — the eleven flags include the new
`selftest-hex` row with its FF7PSF + FF5SNES fixtures — and the two `--ui-strings` runs resolve 73/73 strings in
`en` and `ja` and differ (so the one-locale bug cannot pass).

### 4.4 `--selftest-hex`, the end-to-end check

It loads `FF7PSF\101 The Prelude.minipsf` through the shipping `openSong`, then opens
`FF5SNES\101 Ahead on our Way.spc` through the shipping `openSpc`, and asserts (excerpt of the transcript):

```
PASS the hex pane exists
PASS a sequence program-image source is offered for a native FF7 song
PASS a PSF container source is offered for the loaded .minipsf
PASS every event opcode explains as Opcode with its own track and tick (5262 event bytes checked)
PASS every event operand explains as Operand
PASS the pane shows the document's own explanation for the clicked byte
PASS the note's explanation explains the pitch-and-length encoding (not the generic fallback)
PASS the note's name matches the piano roll's own octave convention (E4)
PASS spansAtTick at the note's tick returns the note's own byte range
PASS every byte of the sequence frame has a non-empty explanation
PASS an edit through the shipping path rebuilds the hex document (the note byte's explanation followed the model)
PASS the rebuilt explanation names the NEW key
PASS the PSF magic and version are explained
PASS a PSF tag-section region exists and names itself
PASS the PSF title tag byte explains itself: 0x53E: tag "title" = "The Prelude"
PASS the S-DSP KON register is named: 0x1014C: S-DSP register 0x4C: KON = 0x80
PASS the S-DSP DIR register is named: 0x1015D: S-DSP register 0x5D: DIR = 0x1B
PASS every FF5 ARAM event address explains with its mnemonic and track (391 unique addresses, 1051 decoded events)
PASS the --report hex lines are populated
hex selftest: PASS
```

The live-edit assertion is the "real time" half stated as a measurement: the source image is IMMUTABLE while
editing (only an export re-encodes it), so an edit changes what a byte MEANS. The check transposes a note
through `transposeSelection` (the shipping handler), re-reads the same byte's explanation, requires the key to
have followed the model, and transposes back.

### 4.5 ASan

`build-asan\ui\akseq-qt.exe --selftest-hex` → **exit 0, no AddressSanitizer report**. Before §7.1's fix the
same run reported a heap-use-after-free; the ASan run is what found it, and it is what proves the fix.

### 4.6 Looked at, not only measured

Screenshots (in the gitignored `scratch/shots/`, reviewed one by one, in the FINAL two-column layout the user asked
for): the sequence source with a note selected and its explanation in one frame (`hex-en-sequence.png`), the
same while playing so the live spans and the follow scroll are visible (`hex-en-live.png`), the PSF container
at its `title` tag (`hex-en-psf.png`), the FF5 `.spc` at an ARAM event (`hex-en-spc.png`), the Japanese UI
(`hex-ja-sequence.png`), and the packaged binary's own capture (`hex-dist-sequence.png`).

The layout was changed once, on the user's steer — the first version stacked the MML text over the hex pane
with the explanation beside the grid, the user asked for columns with the explanation below (§1.1) — and the
review after that change is what caught the Japanese status line being clipped in the narrower column: the
label now reads `{offset} / {total} - {address}` in both locales, measured to fit.

### 4.7 The packaged binary

The packaged `dist\8Cetra\8Cetra.exe` is the artefact checked, because a fix verified only in a build tree has
been wrong in this project before (AGENTS.md §5). It was built from the clean worktree at the feature commit
(`tools\package_dist.ps1 -BuildDir build`), then promoted into the main tree's `dist\`. Measured on the promoted
binary:

* `dist\8Cetra\8Cetra.exe --selftest-hex --exit-after 40000` (run from a clean working directory) →
  **`hex selftest: PASS`**, exit 0 (the same transcript as §4.4, including the octave, note-rule and FF5-ARAM
  assertions);
* a capture from the packaged exe with `--locale ja --hex-note` (`scratch/shots/hex-ja-dist.png`, reviewed) shows the
  two-column MML tab, a selected note byte, and a **fully Japanese explanation page** — title, rule, field
  names and values;
* `tools\package_dist.ps1`'s own gates passed on the package: launch + screenshot, `--selftest-edit`,
  `--selftest-ui`, and `--ui-strings` 73/73 in `en` and `ja`;
* the zip is `dist\8Cetra-540f304-win64.zip`, SHA-256
  `32C39BF7F23538D8A0DE9ED177410E668A9B40FFB10D104FB2D919A60C2D25F0`, with its `.sha256` beside it; 25 files,
  36.4 MB unpacked.

The binary is unchanged by any later documentation-only commit. `run-cetra.cmd` still builds `build-ui` from the
same sources, so the next build there produces the same application.

## 5. Honest limits

* **FF4 `.spc` note bytes are not individually annotated.** The FF4 decoder carries no ARAM address on a
  note, so the commands, the `$2000` track pointers and the driver tables are annotated and notes are not;
  the document's subtitle says so.
* **A SNES/NES ROM has no per-note annotation.** The ROM rows explain the cartridge and its header; the
  music's bytes are converted into the editing model and their ROM addresses are not retained.
* **A converted song offers no sequence-image source** (FF8/FF9/SNES/NES imports, MIDI imports, new songs):
  the image and the model are different objects and annotating one with the other would be a lie.
* **The PSF program is stored compressed**, so a click inside it explains the container (a zlib stream and
  its decompressed size), not an opcode. The decompressed view is the sequence-image source.
* **Live spans exist only for the sequence-image source.** The container documents have no timeline, because
  the editor's tick and the container's own timeline are not the same clock for an import.
* **Rebuild cost.** A sequence-image document copies the whole program image (~1.9 MB for the FF7 fixture)
  plus its per-byte notes. Rebuilds happen on load/edit and only while the MML tab is visible; that is
  measured to be responsive, but it is not free, and it is the reason the dirty-flag deferral exists.
* **No editing.** The pane writes nothing; it is a view, by design (§3).

## 6. Reproducing

```
. .\tools\devshell.ps1
cmake --build build-ui                                   # zero warnings
ctest --test-dir build-ui --output-on-failure -j 4        # the whole suite, hex_document and hex_view included
pwsh -NoProfile -File tools\selftests_all.ps1 -BuildDir build-ui
build-ui\ui\akseq-qt.exe --selftest-hex --exit-after 40000
build-ui\ui\akseq-qt.exe "FF7PSF\101 The Prelude.minipsf" --rail 5 --hex-note `
    --screenshot shots\hex-en-sequence.png --exit-after 6500
build-ui\ui\akseq-qt.exe --spc "FF5SNES\101 Ahead on our Way.spc" --rail 5 --hex-show 0:7627 `
    --screenshot shots\hex-en-spc.png --exit-after 6500
build-ui\ui\akseq-qt.exe --locale ja "FF7PSF\101 The Prelude.minipsf" --rail 5 --hex-note `
    --screenshot shots\hex-ja-sequence.png --exit-after 6500
build-ui\ui\akseq-qt.exe --report --exit-after 6000         # hex: / hex-source lines
```

The verification runs of §4 were made from a directory with no `akseq-settings.txt` (§4.1's `mcpActive`
finding); `--exit-after` makes every check self-terminating.

## 7. Defects found on the way (and fixed)

### 7.1 A pre-existing heap-use-after-free: the instrument panel's raw bank across an edit

`InstrumentPanel` holds a raw `const AkaoBank*`. `Playback::load` destroys the previous Player, and for a
native FF7 song the Player is the bank's only owner, so the bank is freed with it. The load paths re-point the
pane (and `onDriverChange` does, fixed on 2026-10-18 after the same ASan finding); the EDIT paths —
`applyModelChange`, undo, redo — did not, because they do not call `refreshFromModel`. The pointer then stayed
stale until the next load, where `applyOutputTarget` → `InstrumentPanel::setOutputDriverId` read it.

The ASan build found it while diagnosing an apparent crash in `--selftest-hex` (the hex viewer's live-edit
probe does a transpose, and the extra allocations made the freed block get reused deterministically):

```
ERROR: AddressSanitizer: heap-use-after-free ... READ of size 8
  #1 akseq::play::AkaoBank::articulationCount()
  #2 akseq::ui::InstrumentPanel::bankCarriesNames()
  #5 akseq::ui::InstrumentPanel::setOutputDriverId(std::string const&)
  #6 akseq::ui::MainWindow::applyOutputTarget(...)          [on the NEXT song load]
freed by ... std::shared_ptr<AkaoBank const>::~shared_ptr
  #7 akseq::play::Player::~Player()
  #8 akseq::ui::Playback::load(...)
  #9 akseq::ui::MainWindow::applyModelChange(...)           [the transpose/edit]
```

Fixed by `MainWindow::syncInstrumentPanelBank()` called immediately after each edit-path rebuild
(`applyModelChange`, `undoEdit`, `redoEdit`), the same rule the load paths and `onDriverChange` already
follow. `build-asan\ui\akseq-qt.exe --selftest-hex` now exits 0 with no report (§4.5).

### 7.2 Two view defects the screenshot review and the check caught

* **The hex and MML panes did not follow edits that skip `refreshFromModel`** (transpose, undo, redo): the
  model changed and the text and explanation kept showing the pre-edit meaning, which made "real time
  changes" a claim rather than a behaviour. `refreshModelViewsForEdit` now refreshes exactly the two panes
  whose content IS the model, without `refreshFromModel`'s session reset (which would jump the playhead to
  zero on every keystroke). This also fixed the pre-existing MML staleness on the same paths.
* **A note byte's explanation showed the generic fallback** ("No decoded meaning for this byte") while its
  title named the note: the builder had the note rule function but never called it for `Category::Note`. The
  `--selftest-hex` check now requires the rule's own vocabulary, so the regression is visible.

### 7.3 Found while verifying, NOT fixed here (out of scope, reported)

With `mcpActive=1` in the cwd-local `akseq-settings.txt`, every akseq-qt binary in this checkout finishes its
work and then exits `0xC0000409` (STATUS_STACK_BUFFER_OVERRUN — a fail-fast) at shutdown; the same binary run
from a directory without that file exits 0, and a package built at an older commit (dab7fc5) reproduces it, so
it is not a hex-viewer or this-round regression. It is an in-app-MCP server shutdown issue (the server is
docs/47's), and it is left to that workstream: this round neither touched `ui/mcp/` nor disabled the feature,
and its own verification runs were made from a clean working directory (§4.1). Recorded so the next round finds
it with the measurement instead of re-discovering it.
