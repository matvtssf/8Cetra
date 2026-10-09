# 20 — Diagnostic tools outside the repository

Two tools used to diagnose this project live **outside the checkout**. They were moved out of
`Akao_Sequencer\helper_sources\` so that they are not deleted when scratch or build trees are cleaned,
and so that more than one project can use them.

| Tool | Lives in |
|---|---|
| PSF SPU Player | `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\` |
| AKAO MML Compiler source | `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\` |

The PSF SPU Player was originally in `C:\AI_Work\helper_sources\` and was moved to `C:\AI_Tools\` at the
user's request (2026 round). Both remain outside the checkout; §20.5 applies unchanged to both.

Neither is a dependency: nothing in the build, the tests or the packaging reads these paths. They are
**oracles** — independent implementations we compare against when our own output is wrong.

> **Nothing in this repository may hardcode these paths.** They are outside the checkout deliberately, so a
> build must never depend on them. The one place they are named is this document and the comments that cite
> them as the origin of a measurement.

## 20.1 PSF SPU Player — the playback oracle

| | |
|---|---|
| **Executable** | `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\PSF SPU Player\PSF SPU Player.exe` |
| **Version** | Ver 1.62 (32-bit; runs natively or under WOW64 on 64-bit Windows) |
| **Source** | `…\PSF SPU Player\source\` — C and C++ with a `build.ps1` and `CMakeLists.txt` |
| **Readme** | `…\PSF SPU Player\README_EN.txt` (and `README_JP.txt`) — the authority on controls; read it before guessing |
| **Licence** | GPL-2.0-or-later. `licenses\` carries every third-party notice |
| **Provenance** | Authored by/for BRR890. Its own README says "created using AI" |

**Why it matters here.** It plays PSF/miniPSF while displaying **live SPU voice state** — per-voice ADSR
state and rate registers, envelope level, left/right volume, pitch, and flags for key-on, release, noise and
reverb. That is precisely the internal state our re-synthesiser (`akseq::spu`, `core/src/chip/`) computes and
that our own UI cannot show, because we are a sequencer rather than an emulator (docs/08 §8.1).

**It is already an oracle in this dossier.** Findings recorded as "measured from a real PSF SPU player"
(docs/13 §handover, the vibrato ~150 ms / ~6.6 Hz cycle and the 1.98 s melody note) come from this class of
tool. docs/12 §instrument-sample-model also compares against "the user's PSF SPU Player scan values".

### How to run a diagnosis

1. **Launch it and open the fixture directly** — File ▸ Open, or drag the `.minipsf` from `FF7PSF\`.
   Archive formats (`.zip`, `.7z`, `.rar`, `.lha`, `.lzh`) open too; every song inside is added to the
   playlist. Keep the `archive\` folder beside the exe or extraction silently does nothing.
2. **Open the SAME fixture in our shell** (`run-cetra.cmd`) and get to the same moment. Comparing two
   different songs is not a comparison — that mistake is recorded in docs/11 and it produced a wrong reverb
   diagnosis that took a round to unpick.
3. **Solo the voice or track under suspicion.** Click a **`Vo` number** to mute that voice; **Shift-click** to
   solo it. `0` clears all mutes, `1` mutes all. *This is the single most useful control here* — it turns a
   dense mix into one voice, which is the only way to hear a single envelope or pitch.
4. **Read the state, do not just listen.** See §20.2 below.
5. **Change one thing at a time.** `Settings ▸ Debug` unlocks editing of ADSR, pitch, volume, noise clock and
   reverb *from the display*. Changing a value there and hearing which difference it makes is how a
   suspected register is confirmed or eliminated.

### Controls that matter for diagnosis

| Key / control | Effect | Why it is useful |
|---|---|---|
| `P` | Pause / resume | Hold a moment to read the voice table |
| `M` / `R` | Main out / Reverb out on-off | **Isolates the reverb** without touching anything else — the direct test for a reverb diagnosis |
| `V` | Playback-only mode | Hides the display so the UI is not redrawing during a listen |
| `K` | Cycle PS1 display modes | Values/meters → values+keyboard → keyboard only |
| `1` / `0` | Mute all / clear all | Start from silence, then unmute one voice |
| `←` / `→` | Seek ∓5 s | Get to the same instant in both players; tempo/beat/bar keep updating during the seek |
| `+` / `-` | Playback speed 10–200% | Slow a fast passage down to hear an envelope's shape |
| `Numpad +/-` | Application volume | — |

`Settings ▸ Samples Scan` then double-clicking a sample row opens the **keyboard preview**, which shows
Attack/Decay/Sustain/Release, Pitch and Vol L/R for a single sample. That is the direct comparison for our
instrument and envelope panes.

### 20.2 How to read the display

The top line carries song-level facts; the voice rows carry per-voice facts.

```
Speed / Vol / active / A-D-S-R counts / reverb L,R / noise clock
tempo / time signature / beat / bar      <- ONLY for a detected PS1 AKAO or PS1 standard driver
```

That last group is itself a check: **if our decoder believes a fixture is an AKAO driver and this player does
not show tempo/beat/bar for it, the driver identification disagrees** and that is worth chasing before any
audio comparison.

Per-voice row:

| Column | Meaning |
|---|---|
| `Vo` | Voice number (0–23 on PS1) |
| `On` | `*` while the envelope is 0x0001 or higher — i.e. the voice is producing output |
| `ADSR` | Current envelope **state** |
| `Vol L/R` | Left/right volume |
| `Pitch` | Pitch value |
| `Env` | Envelope value, with a bar |
| Flags | `K` key-on pulse, `R` release, `N` noise, `P/F` PS2 pitch-mod or PS1 FM/PMOD, `Rv` = reverb on/off for the voice |
| `AR DR SL SR RR` | The five ADSR **rate/level registers** |

`Rv` per voice, next to the top line's `reverb L/R`, is what separates "reverb is enabled on this voice" from
"the reverb buffer is returning something" — two different faults that sound similar.

### 20.3 Limits, stated by its own README

Do not over-claim a result from this tool. Its README is explicit:

- Samples Scan and keyboard preview **"do not guarantee complete sample detection, classification, or exact
  reproduction of the original performance."** Samples may be missed or grouped incorrectly; timbre, pitch,
  ADSR or playback may differ.
- `Frame Advance` is **"for inspection and may sound different from normal playback."**
- Some songs may not open or may not play correctly.
- Windows may show a security warning on first launch.
- **No BIOS and no copyrighted data** are used or included. PSF files and game assets are not shipped with it.

So it is an oracle for **structure and state**, and a strong one. It is not a bit-exact reference for output
samples, and "the player does X" does not by itself prove "X is correct".

## 20.4 AKAO MML Compiler source — the MML dialect reference

| | |
|---|---|
| **Path** | `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\` |
| **Also** | `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05_2026-10-07.zip` (the as-received archive) |
| **Provenance** | Donated by BRR890. `AKAO_MML_Compiler_Handover.txt` is its own handover note |

Contains `akao_mml.py`, `akao_late.py`, the GUI (`akao_mml_gui.py` / `.pyw`), command tables
(`ps1_e_commands.json`, `ps1_l_commands.json`, `rs3_commands.json`) and `test_tick_display.py`.

This is the authority for **the MML dialect** in docs/14 — it is where the `0xA3` vs `0xA8` reading, the
`0x83` tie boundary and the `_patch_address_commands` relocation behaviour were resolved. When our emitter
and this compiler disagree, its behaviour is the tie-breaker, and docs/14 §4 records each disagreement and
how it was settled.

## 20.5 What belongs in the repository, and what does not

**Vendor the finding, not the tool.** A measurement taken with either program goes into the docs as a tagged
claim (docs/README §"Verification legend"), with the fixture name, the moment, and the exact control used to
isolate it. The tool itself stays out of the checkout, and no test, build file or launcher may reference it.

**Do not copy these into the repo to make a test pass.** A test that asserts against a GPL binary we do not
ship is a test that cannot run anywhere else, and docs/06 §D9 already forbids shipping third-party sample
data. If a finding needs to be permanent, it becomes a fixture-based test or a documented constant — not a
call into `C:\AI_Work\`.
