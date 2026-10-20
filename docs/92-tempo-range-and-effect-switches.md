# 92 — Driver tempo range on the Tempo tab, and Reverb/Echo as switches

**Status:** implemented and verified 2026-10-19. Two changes the user asked for in one message, both about
the effect rack's tabs. The user's words, verbatim:

> "a couple of effect changes.
> 1. We need to have the Tempo tab show the minimum tempo the driver can support, to the maximum tempo please
> 2. Reverb/Echo. The Echo tab needs to be an ON/OFF (where anything before the first EON/EOFF would be a
> faint off line like the other tabs). Reverb would also be an ON/OFF as far as I understand since I don't
> believe the PS1 can change the send settings per channel"

---

## 1. The Tempo tab now shows the RUNNING driver's supported BPM range

The tab used to show only the song's own tempo map; its axis was the song's own minimum/maximum (e.g.
`178-178` on a constant-tempo song). That says nothing about what the driver can express, which is the
question the user asked. The range now comes from the driver's own tempo encoding:

| Driver | Tempo encoding | Maximum BPM | Law |
|---|---|---|---|
| ff7 | `0xE8` u16 period | **304.8165** | `period / 214.998204` (`kBpmPerPeriod`'s inverse) |
| ff8/ff9 | `FE 00` u16 tempo | **299.9954** | `tempo / 218.453333` |
| ff4 | tempo operand byte (255) | **276.6927** | `ff4TempoToBpm(255)` = `60000000/(48*125*0x24)*255/256` |
| ff5 | tempo operand byte (255) | **276.6927** | `ff5BpmForTempoOperand(255)` (same V1-V3 timer target) |
| ff6 | tempo operand byte (255) | **255.4087** | `ff6BpmForTempoOperand(255)` (V4 timer target `$27`) |

**The floor is 20.0 BPM for every driver, and that is a stated policy rather than a field limit.** The
editor's `setTempo` refuses anything outside 20..400 ("the 20..400 the format can express", song_edit.cpp)
and the Player's tempo-map walk refuses a tempo event below 20 or above 400 (player.cpp). The tempo field
itself can name far smaller values (a 16-bit period reaches ~0.005 BPM), but this build neither writes nor
plays one; reporting that as "supported" would report the field width instead of the driver in use.

WHERE IT SHOWS: the Tempo page's header strip, FIRST, before the song's own events:

```
driver 20.0-304.8 BPM   0:178.3 BPM
```

The plot's y-scale is deliberately left on the SONG's own range: it is a tempo map, and rescaling it to a
~285 BPM driver span would flatten every mid-song tempo change into noise. The range is the capability fact,
the map stays the useful picture. The number follows `runningDriver()`, so an FF4/FF5/FF6 target shows its
own ceiling (`20.0-276.7 BPM`), and an FF5 import with the ff5 driver active shows the same.

CODE: `core/include/akseq/edit/tempo_range.h` + `core/src/edit/tempo_range.cpp` (`DriverTempoRange`,
`tempoRangeForDriver`, `tempoRangeForVersion`), pushed by the shell (`MainWindow::applyEffectNamesToUi`) into
`EffectRackView::setDriverTempoRange` and onto every `LaneCanvas`; the Tempo page's `pageValues()` prepends the
localized `effect.rack.tempoRange` sentence (`driver {min}-{max} BPM`). `tests/tempo_range.cpp` pins every row
against the law function it summarizes, including that ff7's ceiling equals `bpmForPeriod(65535, 48)` - the
player's own reader - and that the floors are all 20.

## 2. Reverb/Echo is an ON/OFF switch, with the faded OFF line before the first command

The user is explicit about the model: the tab should show a switch, not a depth curve. The canonical events
for that switch are `0xC2` (send on) / `0xC3` (send off): the per-track send, which is the S-DSP's **EON**
bit in this model's vocabulary (the SNES importers emit them from the source's echo-on/off commands, and
docs/31 records that a stock FF7 song carries one per track). So:

* `isSwitchEffect(EffectKind::ReverbDepth)` is now true, which means the View reuses the SAME switch painting
  Slur/Legato use - the ON/OFF guide labels, the ON plateau fill, and **the faded OFF line from tick 0 to the
  first command** (the user's "anything before the first EON/EOFF would be a faint off line like the other
  tabs"). No per-effect paint code was added.
* `effectLanes()` builds the lane from `0xC2` (point value 1) and `0xC3` (0) only. `0xEA`/`0xEB` (depth /
  depth fade) no longer draw points: they still mark the rack row `inUse`, so a track whose only evidence is
  a depth event keeps its tab, and the page then draws the faded OFF line across the whole track - the honest
  "no on/off command was ever written" picture.
* The rack row's `on` state remains the end-of-track status of `0xC2`/`0xC3`; `effectOnEvents`/`effectOffEvents`
  still write `0xC2`+`0xEA depth` on and `0xC3` off, because adding the effect must be audible (the depth is
  the value the driver multiplies in). **The depth is hidden from the lane, not from the model.**
* The tab name still follows the running driver (docs/87 §4.1): "Reverb" on PS1 targets, "Echo" on SNES.

WHY BOTH FAMILIES: the user's reading is that the PS1 cannot change the send setting per channel, and that is
exactly what this model stores - one ON/OFF send per track, no per-channel send amount. Whatever the depth
events describe, they are not a per-channel send; the tab's job is the switch. Recorded as a decision rather
than left to a later reader to reverse.

## 3. Validation

* `tests/tempo_range.cpp` (new, registered): **56 checks, 0 failed** - each driver's ceiling against its own
  law, the 20 BPM floor, the ff7 ceiling equal to `bpmForPeriod(65535,48)`, the ordering
  ff7 > ff8/ff9 > ff4/ff5 > ff6, and the registry rows the view actually calls.
* `tests/volume_lane.cpp`: **148 checks, 0 failed**. The two reverb blocks were rewritten knew: a depth-only
  track gets the tab with an EMPTY switch lane; `0xC2`/`0xC3` make ON/OFF points; a first command at tick 96
  leaves the 0..96 faded stretch; and `isSwitchEffect(ReverbDepth)` is pinned. The Volume/expression checks
  from docs/91 are untouched.
* Full `ninja -C build-ui`: zero warnings/errors; `ctest`: every test green (128 + tempo_range = 129).
* `--selftest-ui` in BOTH modes on 214 J-E-N-O-V-A:
  * PSX: `effect rack page 1: tab='Tempo' ... values='driver 20.0-304.8 BPM   0:178.3 BPM'`; the new check
    says `effect rack tempo: driver=ff7 range=20.0-304.8 BPM ... PASS: the Tempo page shows the running
    driver's minimum-to-maximum BPM range`; `page 6: tab='Reverb' ... values='2304:ON   5568:ON'`.
  * `--output-driver ff4`: same page reads `driver 20.0-276.7 BPM` with PASS, and the tab is `Echo`.
  * On an FF5 snapshot (`102 A Presentiment`, track 3): `tab='Tempo' ... driver 20.0-276.7 BPM` (the session
    is on the ff5 driver) and `tab='Echo' values='1632:ON   9024:ON   12864:ON'` (the imported EON sends).
* Screenshots LOOKED AT (canonical `build-ui/ui/akseq-qt.exe`):
  * Tempo tab PSX: `driver 20.0-304.8 BPM   0:178.3 BPM` on the strip, tempo map unchanged;
  * Tempo tab SNES target: `driver 20.0-276.7 BPM`;
  * Reverb tab (J-E-N-O-V-A track 6, first send at tick 2304): ON plateau from 2304, and the faded OFF line
    measured in the PNG - the pre-command baseline pixels are the FadeOut blend over the row guide
    `(23,50,89)`, against `(33,58,82)` after the ON command, so the faint stretch is really drawn and not
    merely intended;
  * Echo tab on the same track in SNES mode: identical switch with the Echo name.
* `tools/verify_checks.ps1`: every `--selftest-*` exits 0 with no FAIL; UI strings resolve in both en and ja
  (the new range sentence is `{driver}`-style, no new keys in the ui-strings list).

## 4. Honest notes

* The 20 BPM floor is this project's musical floor, not the field's; the doc says so in both the header and
  the test so a future round cannot quietly relabel it as a hardware limit.
* The depth events (`0xEA`/`0xEB`) are no longer visualised anywhere. They remain in the model, in the
  rack's `inUse`, and in `effectOnEvents`' on pair. If a later round wants a depth display it belongs in the
  effect's settings, not in a lane the user has asked to be a switch.
* "EON/EOFF" in the user's message is the SNES driver's echo-on/off (the model's `0xC2`/`0xC3`); the S-DSP's
  EON register is the mask those commands drive. The tab shows the per-track command state, not the
  instantaneous global mask from a snapshot.
