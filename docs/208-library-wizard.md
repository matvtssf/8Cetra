# 208 — The library wizard: derive a game's instrument list and driver templates from its own songs

The user, 2026-11-17:

> we would need to make instrument lists for all other drivers and games and that would take way too much work
> lol.. what we should do is eventually make a wizard that kinda mimics our old python scripts that basically
> creates the same instrument jsons etc.. Maybe you can include that as a modal for when a rom, iso or
> psf/usf/2sf/whateversf library is loaded

This is the design for that. It is a plan, not an implementation: nothing in this document ships yet.

## 208.0 Runtime constraint: this is C++, and nothing may call Python

The user, 2026-11-17, on the first draft of this design:

> well just keep in mind people running this won't have python installed so this should be built directly into
> the app

So the `tools/*.py` scripts are the **specification and the dev-time regenerator for the compiled tables**, never
a runtime dependency. Verified on the shipped tree: `dist/8Cetra` contains no `.py` file and no shell/core source
launches an interpreter (the only mentions of "Python" in `core/` are comments naming it as the reference
implementation). The wizard is a C++ module in `core/` with a modal in `ui/`, and it must run from a clean install.

What that means for the port, honestly:

| the scripts do | already C++ in the app? |
|---|---|
| decode a ROM/ISO/set into songs and banks | yes — the shipping importers |
| build a bank (sample library, slot map, tuning, ADSR) from a cartridge | yes — `akao_bank.cpp`, `snes_auto_bank.cpp` |
| classify a row as melodic/drum | yes — `config::inferInstrumentKindFromName` |
| the ROM song tables (`kFf5RomSongs`, `kFf6RomSongs`, ...) | yes — generated headers, compiled in |
| **poll many songs and reduce to a mode** | **no — this is the new work** |
| **score a sample's pitch/loop/decay/brightness into a name suggestion** | **no — needs porting if wanted** |

`tools/sample_namer.py` turns out to be a **tkinter audition GUI** (Loop, play, "is this a trumpet?"), not an
automatic classifier: naming is a human act. In the app that step already exists — the Samples tab's audition
row — so the wizard has no naming automation to port; it lists the unconfirmed rows and links the user to the
tab they already use.

## 208.1 What already exists (so this is assembly, not new science)

Most of the work exists as one-off scripts under `tools/`:

| need | existing generator |
|---|---|
| sample library (per-slot sample bytes, loop points) | `make_ff5_sample_library.py`, `make_ff6_sample_library.py`, `make_ct_sample_library.py`, `sample_namer.py` |
| slot map (program → sample) | `make_ff5_slot_map.py`, `make_ff6_slot_map.py`, `make_ct_rom_slot_map.py` |
| tuning (per-sample base key / rate) | `make_ff6_tuning.py` |
| per-slot ADSR | `make_ct_slot_adsr.py`, `measure_ff4_gain_envelopes.py`, `measure_snes_adsr_mesen.py` |
| names + General MIDI patches | `fill_ff5_gm.py`, `name_ff6_samples.py`, `make_snes_sample_names.py` |
| echo templates | `make_ct_rom_echo.py` |
| ROM song tables | `make_ff5_rom_songs.py`, `make_ff6_rom_songs.py`, `make_rd_rom_songs.py` |

And their **outputs are already consumed at run time** by the app, from `library/banks/`:

```
library/banks/ff4.instruments.json          { "1": { gm_bank, gm_patch, is_drum, name, source }, ... }
library/banks/ff5.names.json                { "<1-based position>": "<name>" }
library/banks/ff5.sample_library.json
library/banks/ff6.sample_library.json       read by akao_bank.cpp:3342 as the single source of FF6 row names
library/banks/ct.sample_library.json
library/banks/<game>psx.sample_names.json
```

`instrument_catalog.cpp` searches `library/banks/` in the working directory and its parents; `driver_repository.cpp`
also accepts a loose `<gameId>.*` JSON there. So a wizard that writes these files needs **no new consumer
plumbing** — the bank builders already prefer them.

There is also already a modal at exactly the right moment: `ui/library_cache_prompt.h`, the "save a local library
cache?" question the user themselves asked for on 2026-11-12 ("all input drivers should be asking the user if
they want to save a local cache when a folder or ROM is loaded"). It fires on a ROM, disc, N64 set or driver
engine, and knows whether the load is a whole library or a single song.

## 208.2 The wizard

**When.** Inside that same modal, as a second step after the cache answer — not a second prompt. The load has
already parsed the source; the wizard is the only thing that spends time, and it is a choice.

**What it does**, per source family:

1. **Enumerate.** Load every song the source offers (the ROM's table, the ISO's AKAO/SEQ files, the PSF/USF/2SF
   set's members) through the shipping import path. This is the same loop `--selftest-mapping-matrix` runs.
2. **Poll.** For each song, record per program and per driver parameter:
   * the instrument each program selects (the bank slot, its sample, its tuning words);
   * the ADSR the source states for that slot (`$5D`-family writes on SNES, the VAB/ADSR fields on PSX);
   * every vibrato/tremolo LFO the sequences actually use (rate, depth, delay, shape) and how often;
   * every echo/reverb register set (SNES `$6D`+; PSX reverb type/depth) and how often;
   * the note range each program is played in, and whether it is used as a drum.
3. **Reduce to "typical".** The mode (most frequent), with the count and the spread kept as provenance — the same
   honest style `ff4.instruments.json` already uses in its `source` field ("measured: looped ... 0.336 s ...").
   A parameter with no clear mode is written as `-1`/"not established" rather than invented.
4. **Write** three files per game into `library/banks/`:
   * `<driver>.instruments.json` — the schema above, with a new `templates` block per row carrying the polled
     ADSR/LFO;
   * `<driver>.names.json` — the positional name map, seeded from the script's `SUGGESTED_NAMES` and marked
     unconfirmed (the app already renders unconfirmed names differently);
   * `<driver>.echo.json` — the echo templates, most common first.
5. **Show the result.** Counts per file, how many songs were polled, what could not be established, and the
   per-slot disagreements (e.g. "program 12's ADSR differs between 40 of 77 songs").

**What it cannot do.** It cannot name an instrument. Pitch, loop, decay and brightness narrow a slot to a family
(`tools/sample_namer.py` is exactly that scorer), but "this is a trumpet" needs ears or a catalogue. The wizard
should therefore write `name` as the best guess with `"confirmed": false`, and never overwrite a name the user
has edited.

## 208.3 What this fixes

* An **arranged** song currently gets the target's palette but not the target's *behaviour* — no per-instrument
  ADSR, no LFO defaults, no echo. That is the user's 2026-11-17 report about FF4 → FF6. With `<driver>.echo.json`
  and the per-row `templates`, `target_library.cpp` can hand the arrangement the target's own typical settings
  instead of the format defaults.
* A **non-cached** target falls back to the "app-supplied export base" (19 unnamed rows, unity key 72, default
  envelope `$FF/$E0` — see docs/207 §C). A polled library replaces that placeholder with the game's real rows.
* Every driver/game pair stops needing a bespoke Python round: the wizard is the same loop for SNES, PSX, N64,
  GC/Wii, NDS and the SF sets, differing only in which import path it drives.

## 208.4 Staged plan

| stage | deliverable | why first |
|---|---|---|
| 0 | a C++ `core/library_poll` module: enumerate the source's songs through the shipping import path, histogram per program (slot, ADSR, vibrato/tremolo, echo, drum use, range), reduce to a mode with provenance | nothing else can be written until the statistics exist in C++; the scripts are the reference for which numbers to collect |
| 1 | `library/banks/<driver>.templates.json` schema + a reader the arrangement uses for LFO/echo/ADSR | fixes the reported symptom with no new UI |
| 2 | the poller behind a check seam (`--poll-library <source> <driver> <out-dir>`) | measurable in ctest, no modal risk |
| 3 | the wizard as the second step of the existing cache modal | the user's ask; only after 1-2 are proven |
| 4 | per-family pollers for PSX sets, N64 sets, GC/Wii BRSAR, SF sets | breadth last |

Stage 1 is the one that changes what the user hears; stage 3 is the one they asked for. Neither is started.

