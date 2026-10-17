# 55 — Do FF6's slurs work the same as FF7's?

**The short answer: the mechanism is the same, and the size is not.** Both drivers slur a note the same
way — one voice is held across the note boundary, the key-off is skipped and the next note RETUNES the
sounding voice instead of re-attacking it. What differs is how the composer writes one down and how long
one therefore is: FF7 has an explicit on/off pair, FF6 has a sticky flag. On our own converted output an
FF6 slur window holds **2.6× as many notes** as an FF7 one (16.52 against 6.46), with the same long tail.
So a reader moving between the two games sees a *different figure* for the same gesture, and that is a
property of the two sources, not a defect in the conversion.

Every number below is measured; the probe and the command that produced it are named beside it.

---

## 1. What each driver does to a sounding voice (the mechanism)

| | FF7 (PSX AKAO, `VERSION_1_0`) | FF6 (SNES AKAO V4) |
|---|---|---|
| written as | `0xCC SlurOn` … `0xCD SlurOff`, 0 operands | `$E4 SlurOn` / `$E6 LegatoOn` **flags**, 0 operands |
| how it ends | the driver's own `0xCD` | **a REST clears both flags, and nothing else** — `$E5`/`$E7` point at a 4-byte `ret` stub at ARAM `$0FD3` (`docs/49` §8.1/§8.2) |
| the cut | inside the span the driver's `duration - 2` release cut is not applied (`docs/10` §10.5) | same: the two-tick key-off lands on the pass that reaches 2 (`docs/49` §8.4) |
| the attack | **retune, not re-key** — A/B on the real driver: `314 Tango of Tears` with slur **on** keys on **93** times against **167** with it off, writing the **same** 1060 pitch values; the slurred voice takes **9** key-ons against **126** pitch writes (`docs/10` §10.5.3) | **retune, not re-key** — live headless Mesen on `119 The Serpent Trench`, voices 1–2 while the `$E4` flag is set: **18** KON writes against **445** PITCH writes each, a **24.7:1** retune-to-attack ratio (`scratch/lead/ff6_live_slur_rekey.py` + `.json`) |
| the note-off | the pending release is retargeted to the end of the slurred-into note, so one voice gets one note-off (`core/src/play/player.cpp:1038-1053`) | the held latch `$0059`/`$005A` is re-set by **every note byte** while the flag is on, so `$034C` `bne`-skips the key-off and the voice is never released mid-run (`docs/49` §8.4) |

**So the answer to the mechanism half is yes.** Both are "hold the voice, bend it to the next key", and a
slur is *not* a tie in either game — a tie has no pitch of its own, a slur does (`docs/10` §10.5.3).

## 2. The one difference in expression, which is where a conversion can go wrong

FF7's slur is a **span the file states**; FF6's is a **flag the file leaves set**. Concretely, in FF6:

* `$E4` sets the per-voice slur flag and clears legato; `$E6` does the mirror (`docs/49` §8.2);
* only a REST reaches `tclr1 !$005b` / `tclr1 !$005f`. A note byte deliberately branches *over* those two
  clears, so a slur survives from `$E4` across every following note (`docs/49` §8.1);
* therefore a run is as long as the phrase, and FF7's `0xCC..0xCD` is the honest target for it — that is
  Rule S-1 (`docs/50` §13), and it is what the converter emits: the flag-run is turned into a span, and the
  span is closed **before** the rest that ends it (`core/src/codec/snes/akao_snes_v4_convert.cpp:805-848`,
  pinned by `tests/ff6_slur_windows.cpp`).

## 3. The measured sizes, side by side

Both numbers are the same statistic — Note events whose tick falls inside a `0xCC`..`0xCD` window —
counted from the shipped decoder's own output. FF7: `scratch/lead/ff7_slur_shape.py` over the 90
`FF7PSF/*.minipsf` via `psfinfo --disasm`. FF6: `scratch/lead/slur_ff6_vs_ff7.cpp` over all 77 ROM songs
(`build-ui/tools/psfinfo.exe` is the same reader for the FF7 side).

| | FF7 (90 files) | FF6 → FF7 conversion (77 songs) |
|---|---|---|
| SlurOn..SlurOff windows | 1,575 | **601** (in 53 songs) |
| Note events inside them | 10,181 | 9,929 |
| **mean notes per window** | **6.46** | **16.52** |
| median notes per window | 3 | 2 |
| windows holding exactly 2 notes | 778 (49 %) | 184 |
| longest window | **545 notes** / 6,912 ticks (`417 World Crisis` t4) | **629 notes** / 8,376 ticks (the `3.15` TSSF test entry) |
| windows ≥ 100 notes | 6 | 25 |

Read together, the honest shape of the difference is: **the two distributions share their mode — a short
2-note figure is the commonest slur in both games — and differ in the middle and at the top.** FF7's mean
of 6.46 is dragged up by four tracks of one song (`417 World Crisis`, 545 notes each), and that song's long
run is not short: its track 4 writes `SlurOn` at tick 24864 and `SlurOff` at 31776, a **6,912-tick span**
holding 545 notes. **So FF7 can also write one window per phrase; it is FF6 that does so by default**,
because its flag survives every note until a rest, where FF7's composer had to bracket each phrase. Our
mean is larger because at 16.52, with a longer 100+-note tail (25 windows against FF7's 6) and the
commonest window still 2 notes.

The `119 The Serpent Trench` case is the extreme and it is real: **one window per slurred track, 384 notes
each** (`scratch/lead/dis_ff6_119_slurred.txt`, from the app's own exported PSF).

**And the player reproduces the hold.** The Player's own cue trace — the channel `akseq_cue_log` reports —
for `119 The Serpent Trench`, 40 s at 44.1 kHz
(`scratch/lead/ff6_slur_player_cues.exe 65 1764000`):

| track | notes inside its window | NoteOn cues | of which marked **slur** (retune, no re-attack) |
|---|---|---|---|
| 1 | 384 | 204 | **203** |
| 2 | 384 | 204 | **203** |
| 0, 3–6 | 0 | ordinary | 0 |

203 retunes against **1** attack on each of the two slurred tracks — 99.5 % of the run is a continuation,
not a chain of notes. The same probe on a song that is almost all ordinary notes (song 74, 8 notes in
windows) reports 4 slurred cues out of 38, so the figure is not a property of the probe.

## 4. What this means for the two things a user actually looks at

* **The sound** is the same kind of gesture in both games, and our conversion preserves it — the exported
  file's own driver agrees: with the FF6 export's 2 `SlurOn` events removed (A/B, one variable), the
  reference driver keys **216** times instead of **182** over 20 s of `119 The Serpent Trench` with
  **identical** note bytes and the same 728 key-offs. That is what a slur is, measured from the far side.
* **The notation** necessarily looks different, because it is drawn from the sequence: 383 arcs over 384
  notes on that FF6 track against a chain of small 2–6-note figures on an FF7 track. Both figures are
  correct for their source; the FF6 one *is* one long slur.

## 5. Two things left CONTRADICTORY or OPEN, recorded rather than smoothed over

1. **The two documents disagree about FF6's key-on gate, and the code sides with the measurement.**
   `docs/49` §8.3 and `docs/50` §6.1 read the branch at `$046F`–`$0475` as a **one-shot** gate: "the first
   slurred note consumes it and a later note while the flag is still set RE-KEYS". `docs/49` §8.4 then
   says the opposite in its own summary — that the key-off is the primary gate and the key-on is secondary.
   `Ff6Note::keyOnSuppressed` and `tests/ff6_slur_windows.cpp` still pin the one-shot reading (**5,008**
   notes suppressed, one per `$E4` site + all notes under `$E6`, where the emitted windows cover
   **9,929**). The converter emits the **sticky** rule anyway, for a reason recorded in code
   (`akao_snes_v4_convert.cpp:723-738`): the gate rule was implemented, measured against the cartridge and
   reverted, because the live watch found ~7 % of the notes re-attacking where the one-shot rule predicts
   50 %, and the held latch `$0059` re-set by every note byte is the driver's own reason the voice is never
   released. **The static reading and the live behaviour are not reconciled in the docs, and that is a
   documentation defect, not a code one.** The measurement that would close it is a note-resolved KON trace
   against the same run with the held latch sampled beside it; the Mesen watch above already has the
   second half.
2. **A caveat on the FF6 side of §1's attack column, stated so no later round over-claims.** The 24.7:1
   figure comes from a 2,500-frame (~42 s) window of one song, sampled every frame. It is decisive for that
   window and consistent with the `docs/10` A/B on the FF7 side, but it is one song, and the KON counter it
   uses counts the DSP's key-on register rather than a musical note.

## 6. Reproducing every number here

```powershell
# FF7 shape (uses the ff7dis cache; psfinfo is the shipped decoder)
python -u scratch\lead\ff7_slur_shape.py

# FF6 shape, all 77 songs (needs the ROM fixture)
.\scratch\lead\slur_ff6_vs_ff7.exe

# FF6 gate sites and the one-shot reading, all 77 songs
.\scratch\lead\ff6_slur_gate_sites.exe

# what the PLAYER does inside a window, from its own cue trace
.\scratch\lead\ff6_slur_player_cues.exe 65 1764000 74

# the live cartridge measurement of the slur (headless Mesen; MOTW-checked, own PID only)
python -u scratch\lead\ff6_live_slur_rekey.py 2500 "FF6SNES\119 The Serpent Trench.spc"
```

The FF6 probes build with the recipe in their own headers (`. tools/devshell.ps1`, then `cl` against
`build-ui`'s `akseq_core.lib`, `zlibstatic.lib` and `akseq_chip.lib`).
