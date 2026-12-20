# 86 — Output targets corrected: FF9 output is reachable, every game targets its own writer, and FF8/FF9 keep their tracks

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

This is the verification companion to `docs/83` (the plugin/allocator design), `docs/85` (the FF8/FF9 output
round) and `docs/78`/`docs/82` (the measured allocators). It records one round: the user's correction of the
output drivers after using the build the previous round packaged.

The user's request, verbatim:

> - We don't have FF9 output yet, we need that
> - Every game's driver set should target its corresponding output target if it exists. If FF8 is loaded,
>   FF8's output needs to be targeted. If FF7's song is input, it should be targeting the FF7 output.
>   Currently there's no FF1 to 6 output driver (requires more work) but it should use the lowest target by
>   default, so that would be FF7
> - If FF8 or 9's output driver is used, we need to ensure that we use the dynamic channel priority in the
>   hardware VU meter, keeping the tracks.

## 1. What was actually wrong (measured, before this round)

The FF9 writer **existed** and passed its end-to-end check (`docs/85` §2). What did not exist was a way for a
user to reach it, and three related facts were wrong:

1. **The Song List's output-driver list was a literal `{"ff7", "ff8"}`** (`ui/song_list_dialog.cpp`). The FF9
   row was simply absent from the one place a session chooses its target — the literal is the user's "We
   don't have FF9 output yet". Worse, `selectedOutputDriverId()` had **no caller**: even the two rows the combo
   did offer changed nothing about the load.
2. **The session target never followed the loaded game.** Opening `FF9PSF/105 Vivi's Theme.psf` left the
   session on FF7, so the transport played it as a 1:1 FF7 document
   (`spuChannels lit=5/24 mask=0x000F80` — the static mapping) and an Export with no flags wrote an **FF7**
   PSF into the FF7 host image. The same was true of FF8, and an FF4/FF5/FF6/NES import left whatever target
   the previous session happened to have.
3. **The importers still merged >24 tracks into 24.** `akao_ff8_import` / `akao_ff9_import` carried
   `kMaxModelTracks = 24` and consolidated parts onto shared channels (or kept the busiest 24) even though the
   FF8/FF9 output drivers allocate voices dynamically and have no per-track voice. Measured: FF8 `102 Balamb
   Garden` had 26 source tracks imported as 24; FF9 `416 Final Battle` (32 source tracks, five empty) came
   through the default path reduced to 24. That is the opposite of "keeping the tracks".
4. **FF9 export demanded a driver base even when the loaded song already was one.** The export asked for a
   file through a picker (`io.title.driverBase`), so an FF9 PSF on screen still needed its own path typed into
   a second dialog — a writer nobody could reasonably reach.

## 2. The rule, in one place

`core/include/akseq/driver/registry.h` now publishes the user's rule as one function, so the shell, the dialogs
and the tests cannot each invent it:

```cpp
// Which output driver a song's game targets. A game's own writer wins when one is registered under the same
// stable id; otherwise the LOWEST target, which is the first registered output driver (ff7).
[[nodiscard]] const OutputDriver* outputTargetForSource(std::string_view sourceDriverId) noexcept;
```

`core/src/driver/registry.cpp` implements it as "registered id match, else `outputs.front()`". Registration
order **is** the catalogue order (`builtinOutputDrivers()` returns FF7 first), and `plugin_registry` asserts
that order is the fallback rather than assuming it. So FF7 -> ff7, FF8 -> ff8, FF9 -> ff9, FF4/FF5/FF6 -> their
own writers, and FF1/FF2/FF3 (no writer yet) -> **ff7**, exactly as the user specified.

**N-SPC joins it too (2026-10-22, docs/132).** The three N-SPC targets — `actraiser`,
`actraiser2` and `smw` — are registered output drivers under exactly the ids their input drivers land
under, so the same-id rule gives the user's ruling with no special case: an ActRaiser snapshot targets
the ActRaiser writer, an ActRaiser 2 snapshot targets ActRaiser 2's, and Super Mario World's targets
SMW's. The user's words: *"input drivers must target same output target if it exists (ie: ActRaiser
N-SPC targets ActRaiser N-SPC if there's an output with it). NOT FF7 by default"*, and *"this is not
to be mapped to FF7, it's to be mapped to ITS OWN OUTPUT DRIVER ... It can convert to FF7 later"*.
Their models carry the N-SPC bytes (`SourceDriver::NinSnes`), so the AKAO writers refuse them by name —
which is the same rule, stated from the other side.

**Chrono Trigger joins that rule one level down (2026-10-20, docs/94 §8).** CT's driver is a rearranged AKAO
SNES V4 ("V4-CT"), so its songs keep arriving through the V4 import path, but the SESSION's source id is `ct`
(the shell sets it from the probe's variant, not from a file extension) and `outputTargetForSource("ct")`
resolves to the `ct` writer added under that id. An FF6 source keeps `ff6` and therefore keeps targeting FF6's
driver — the rule itself is unchanged: an id match wins, then the configured preference, then the lowest
target.

`ui/shell.h` adds the session half:

* `outputTargetForLoadedSong(sourceId)` — the rule, plus an **explicit choice** when one was made;
* `outputTargetUsesDynamicAllocation(id)` — FF8/FF9 `LowestPriority`, FF7 `OneToOne`;
* `applyOutputTarget(id)` — the one write putting a target in force: session id, PSF-export default, the
  Player's allocation policy, FF9's reserved-voice cursor, and the instrument pane's destination table.

`pendingOutputDriverId_` carries a deliberate override for exactly one load: the Song List's combo (only when
the **user moved it** — a per-song suggestion is not an instruction) and the headless `--output-driver` seam.
The load consumes it; the next song resolves from its own game again. Every load path calls `applyOutputTarget`
**before** `playback_.load`, because the allocator policy is read when the Player is constructed: `openSong`
(PSF FF7/FF8/FF9), `openSpcBytes` (FF5/FF4), `openNesSong`, both `openSnesSong` branches, and `newSong`.

The Song List dialog builds its combo from `driver::outputDrivers()` (intersected with `Current` catalogue
rows), shows the source game's driver and AKAO version for FF8/FF9 documents (the V1.0 decode cannot answer for
them), and **suggests** the source game's target per highlighted row. The shell consumes the suggestion only
as a suggestion.

## 3. Keeping the tracks

### 3.0 The mapping modal is the translation controller — so a matching load skips it

The user's follow-up after trying the build: *"why is the mapping modal popping up when an input driver
imports music for an output driver that matches? it shouldn't need to right?"* — and then the clarification:
*"well the modal is a translation controller, whether you want to use FF5 on FF7, or later on it'll be used
to downgrade FF9 to FF5 if we want, etc."*

That is the rule now: the modal maps one **music system's** instruments onto another's, so it opens exactly
when a translation is needed. `sourceMatchesTarget` (source system id == resolved output target id) is the
test:

* **FF8 → FF8 / FF9 → FF9:** the song is already in its own system. The import keeps its own bank, the
  writer writes it back; there is nothing to translate, and the modal is **skipped**.
* **FF8/FF9 → FF7** (or any static target that needs FF7 programs): a cross-system translation, so the
  modal **opens** as before.
* **FF8 → FF9, FF9 → FF5** and other cross-system targets: translation *is* needed, but today the modal's
  output column can only name FF7 **project** programs (`lockedFf7ProjectBank`), so there is no target
  instrument catalogue yet and the load is skipped rather than shown with a column that would be a lie.
  This is the user's "later on": when those targets gain their own catalogues, the modal is the thing that
  does the work and the condition is already `sourceMatchesTarget`. FF5 → FF7 continues to use the SNES
  mapping modal, which is the same translation-controller idea for a different source.

`--selftest-ui` records the decision as a durable line (the mapping modal is suppressed in headless runs, so
"nothing blocked" would prove nothing): `mapping modal: skipped: FF8 -> FF8 needs no translation (PASS)` for
a same-system load, `... shown: cross-system translation to FF7 needs instrument mapping` for a forced FF7
target, and `not applicable` for a native FF7 source.

## 3.1 Keeping the tracks

Three coordinated changes, because "keep the tracks" is meaningless without somewhere to put them:

1. **The model's ceiling is 32, not 24** (`akao_seq.h`): `kMaxTracks` stays 24 as the VERSION_1_0 format limit
   (FF7's 24-bit mask, one voice per track); `kMaxModelTracks = 32` is the V3.x mask width and the number of
   parts a dynamic driver may keep.
2. **The Player honours it only where the hardware does**: in `LowestPriority` it runs up to 32 tracks over the
   same 24 voices (each note is allocated); in `OneToOne` it keeps the old clamp to 24, because that driver
   sounds one static channel per track. The alternate-voice table is now bounded by the clamped track count
   (it walked `sequence.tracks` and would have run past the end for a 32-track model under FF7).
3. **The importers take the target's ceiling**: `Ff8ImportOptions::maxModelTracks` / `Ff9ImportOptions::
   maxModelTracks` (default 24, the static/FF7 conversion). The shell passes `kMaxModelTracks` **and**
   `mergeEmptyTracks = false` whenever the resolved target is dynamic; the mapping modal then hides its merge
   switch (there is nothing to merge) and a re-import only runs if the answer actually changed the decision.
   The importers' `trackBits` is now recomputed from the tracks the sequence really holds — an empty source
   part is dropped, and a mask wider than the track list would claim parts the model lacks.

A manually-chosen FF7 target on a kept-track song is still possible (`--output-driver ff7`, or the Song Info
change dialog). The Player clamps to 24 and the status bar names the loss
(`status.target.tracksNotHeld`, en+ja), and an FF7 PSF export refuses through the encoder's own 24-track check
rather than writing a truncated file.

## 4. FF8/FF9 export: the loaded document is the driver base

`exportPsfWithOutputDriver` now resolves its base in this order: a valid explicit base (file dialog,
`--driver-base`, or an earlier export that still serves this driver) > the **loaded source document** when its
game is the target > `ff8.psflib` beside the song > ask. An FF9 document *is* its own 0xF0000-byte prefix, and
an FF8 MiniPSF flattens together with the psflib it names, so the user has already supplied the base by opening
the song. A remembered base that cannot serve the current driver is skipped rather than used and failed. The
app still never ships or embeds Square's driver: every byte of the base comes from the user's own file.

## 5. Evidence (2026-10-18, `build-ui`, the app the package ships)

| Claim | Command | Measured |
|---|---|---|
| FF9 song targets FF9 output by default | `akseq-qt "FF9PSF/105 Vivi's Theme.psf" --selftest-ui` | `output target: source=ff9 target=ff9 session=ff9 allocation=lowest player=lowest PASS` |
| The rule is real, not a label: FF7 unchanged, FF9 dynamic | `--play --report` | FF7 Prelude `spuChannels mask=0x002400` (static channel labels); FF9 105 `mask=0x00001F` (dynamic track labels, staggered). Both screenshots looked at: [ff7-default-static.png](images/ff7-default-static.png), [ff9-default-dynamic.png](images/ff9-default-dynamic.png) |
| FF9 output reachable with **no flags** | `akseq-qt "FF9PSF/105 Vivi's Theme.psf" --export-psf out.psf` | `psf export: driver ff9 base 105 Vivi's Theme.psf` / `driver=ff9 form=self-contained`; re-imports as 22 tracks, 1804 notes, driver=ff9 |
| …and through the Export dialog | `--export-psf-dialog out.psf` | same writer, written from the button path |
| FF8 keeps its tracks | `"FF8PSF/102 Balamb Garden.psf" --play --report` | `songTracks=26`, `bank="FF8 sample bank (26 channels, 26 programs)"` (was 24 after merging); export without flags writes a MiniPSF `_lib=ff8.psflib`, re-imports as 26 tracks / 901 notes |
| 32 source tracks survive | `"FF9PSF/416 Final Battle.psf" --play --report` | `songTracks=27` (the five empty source parts carry nothing), `mask=0x0000FF` dynamic (was clamped to 24) |
| FF4/FF5/FF6/NES use the lowest target | FF5 `.spc`, FF4 ROM `--snes-song 5`, FF1 NES | `info tab content: ... driver=ff5 currentDriver=ff7`, `driver=ff4 ... currentDriver=ff7`, `driver=ff1 ... currentDriver=ff7` |
| Explicit override still wins | `--output-driver ff7` on FF9 105; `--output-driver ff9` on the FF7 Prelude | first restores `mask=0x000F80`; second plays dynamically and exports FF9 with `--driver-base` |
| The translation controller only opens when needed | `--selftest-ui` on FF8 102 / FF9 105, then the same songs with `--output-driver ff7` | FF8: `mapping modal: skipped: FF8 -> FF8 needs no translation (PASS)`; FF9: `... FF9 -> FF9 needs no translation (PASS)`; forced FF7 target: `... shown: cross-system translation to FF7 needs instrument mapping`; a native FF7 source: `not applicable`; and `output target: source=ff9 rule=ff9 target=ff7 session=ff7 ... PASS` records the override honestly |
| Song List offers FF9 and suggests by song | `--shot-dialog songlist` | looked at [songlist-ff9-target.png](images/songlist-ff9-target.png): DRIVER MODE `FINAL FANTASY IX`, AKAO `VERSION_3_2`, TARGET DRIVER `FINAL FANTASY IX`, "PLAYABLE. 24 HARDWARE CHANNELS; AKAO VERSION_3_2." |
| Tests | `ctest --test-dir build-ui` | every test listed by `ctest -N` green, `gate_` included; the final clean-tree run at `e7281d3` (see Packaging) was **103/103 passed** with the fixtures present |
| New unit checks | `player_dynamic_alloc` 244 checks (was 205), `plugin_registry` 54 (was 42), `ff8_import` 283, `ff9_import` 2424 | 0 failures |
| Selftests | `tools/selftests_all.ps1 -BuildDir build-ui` | 10 run, 0 failed, 0 skipped — re-run against the **packaged** `8Cetra.exe` with the same result |
| Strings | `--ui-strings --locale en/ja` | 65 of 65 resolved in both |
| Warnings | `cmake --build build-ui` | zero new warnings |
| Packaging | a **detached worktree at `e7281d3`** (the pushed commit, with the fixture sets copied in) was built and packaged, because the shared working tree held another round's in-flight edits at that moment; those edits were not touched, committed or packaged | `dist/8Cetra/8Cetra.exe` SHA-256 `199B19C7…43CF2F8`; `dist/8Cetra-e7281d3-win64.zip` SHA-256 `3145F8E0…6B5189AC` matches its `.sha256`. The **shipped** exe was then re-run: `mapping modal: skipped: FF8 -> FF8 needs no translation (PASS)`, `… FF9 -> FF9 needs no translation (PASS)`, forced FF7 target `mapping modal: would show for an FF7 target (suppressed in this headless run)` with `rule=ff9 target=ff7 … PASS`, and its no-flag FF9 export still writes a self-contained PSF. |

## 6. Honest limits

* **FF1–FF6 have no output writer** and are not claimed to: they target the lowest target (ff7) by design, as
  the user said ("requires more work").
* **Converting a non-FF9/FF8 source to FF9/FF8 still needs a driver base.** The automatic base only applies
  when the loaded document's own game is the target; a converted FF7 song exported to FF9 asks for the user's
  FF9 PSF through the same picker as before (`--driver-base` in the headless seam). The app must not ship that
  file (`docs/83` §6).
* **A kept-track model under a manual FF7 target plays 24 tracks.** The warning names the count; the FF7
  export refuses rather than truncating. The user's rule routes FF8/FF9 songs to their own writers, so this is
  the manual-override corner, not the default path.
* **Allocator ordering remains per note onset**, not the measured driver's 240 Hz voice-sync pass; `docs/83`
  §9's limit is unchanged by this round.
* The Song List's selected-row highlight does not follow a song opened from a path that differs in spelling
  from the folder listing (pre-existing, cosmetic, unrelated to the target rule).

## 7. Radical Dreamers joins the rule (2026-10-24, docs/137)

The round's target policy, applied to a game that had no driver at all before it:

* **`rd` is a `Current` catalogue row and a registered `SpcSnapshot` output writer.** The catalogue row is
  `{"rd", "driver.title.rd", AkaoVersion::SnesV4, DriverStatus::Current, ChannelAllocation::OneToOne,
  {8, 64 KiB, 8}, ...}`; `isSnesWriterDriverId("rd")` is true; `config::kSourceOutputTargets` carries
  `{"rd","rd"}` so a table-only reader agrees with the registry.
* **The same-id rule does the work, unchanged:** `driver::outputTargetForSource("rd")` finds the registered
  `rd` writer and answers `rd`. No special case was added to the rule, and the fallback order (ff7 first) is
  untouched — so an RD session targets its own native writer by the SAME mechanism FF8/FF9/FF4/FF5/FF6/CT use.
* **`ff7` is a first-class selectable target and never the default for an RD session.** The BSGAME -> FF7
  conversion is what makes PSF export possible (docs/137 §5); it is reached by an explicit target choice
  (`--output-driver ff7`, the Song List's target selector), not by falling through.
* **Evidence (headless, `build-rd/ui/akseq-qt.exe`):** `--spc "RDSNES/01 Summer Day.spc" --report` prints
  `spc-mapping: skipped: Radical Dreamers (SNES AKAO V4 BSGAME) -> rd needs no translation (PASS)`,
  `target bake target=rd source=rd baked=no` and `hardware limits: output target 'rd' (chip SNES/SFC,
  8 channel(s), 64 KiB ARAM)`; the Song List's TARGET DRIVER for an RD document is RADICAL DREAMERS
  (`docs/images/rd-rom-songlist.png`). Forcing `--output-driver ff7` keeps FF7 first-class: it converts the
  RD song and `--export-psf` writes a 377,216-byte PSF that `psfinfo` re-decodes as 7 tracks / 934 notes /
  endTick 8160. `rd_spc_export` asserts the same-id rule, the never-ff7 default, and the negative check that
  an unregistered source still falls back to ff7.
