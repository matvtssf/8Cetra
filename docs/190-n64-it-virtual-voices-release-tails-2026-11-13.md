# 190 — N64/IT virtual voices and release tails: the measured capability, and the target note (2026-11-13)

**Status: measured capability + the target-note declaration landed; the release-tail PLAYBACK belongs to the
active central-format rework.** The user's 2026-11-13 follow-up to [docs/187](187-n64-reverb-data-and-virtual-channels-2026-11-12.md),
after confirming where they hear the problem: **in-app playback with the N64 output driver selected** — "there
are some sounds clicking because they're getting cut off, possibly because notes playing back from the same
channel (especially Majora's mask)".

Two asks, verbatim:

> "based on document 187, we should configure our output driver to work the same way as the measured outputs
> as the N64 game capabilities. … we need to support it saying how many virtual voices can play at once."

> "just like impulse tracker and what not, I am wondering if Zelda has the ability to play more than one sound
> (ie: the ADSR release) on the same channel that another note is playing because it sounds like that's how it
> plays on real hardware. You can measure the driver to be sure, but we need to support that on the N64 output
> drivers and the IT output driver."

## 190.1 The measurement: yes, the engines sound more than one note per channel [V]

Read from the decompiled drivers in `scratch/n64/decomp/`, with the note-pool figures from the game audio
specs (the same sources as docs/187 §187.3):

* **OoT/MM — a new note RELEASES the previous one, it does not cut it.** `oot/src/audio/internal/seqplayer.c`
  `AudioSeq_SeqLayerProcessScriptStep1` (the original `__Stop_Note`) calls `Audio_SeqLayerNoteDecay(layer)`
  when the next command runs; `AudioSeq_SeqLayerProcessScriptStep5` (the original `__SetChannel`) calls
  `Audio_SeqLayerNoteDecay` if the sound changed and then `layer->note = Audio_AllocNote(layer)`. The decayed
  note stays in the note pool and keeps sounding its release while the new note plays. Same shape in SM64:
  `seq_channel_layer_note_decay(layer)` followed by `layer->note = alloc_note(layer)`.
* **How many can sound at once is the NOTE POOL, not the channel count.** OoT `gAudioSpecs[18]`:
  `{32000, 1, 24, 4, …}` — 24 notes, 4 sequence players. MM `gAudioSpecs[21]`: mostly
  `{32000, 1, 24, 5, …}` — 24 notes, 5 players (a few specs state 28/22/16). SM64's US audio spec: 16 notes,
  3 players (`data.c:63`). Each player has 16 channels × up to 4 layers, so the script-side capacity is 64
  monophonic lanes per player, while the release-inclusive sounding limit is the pool (16 / 24).
* **IT:** 64 channels; IT2's player sounds up to 256 virtual voices. A retriggered channel keeps the previous
  note when the instrument's New Note Action is **note off** (instrument byte 0x11 = 2 per
  `core/include/akseq/codec/it/it_module.h`: 0 cut, 1 continue, 2 note off, 3 note fade).

So the user's ear is right: on real hardware a released note continues under the next note. Our PSX-fallback
playback cuts it — that is the click.

## 190.2 Why the click happens today in-app

The selected output driver declares its playback engine (`config::PlaybackProfile`, docs/189 D189-2), but the
N64 profile's renderer is **not built** (`kN64Playback.rendererBuilt == false`), so the session plays the
documented PSX SPU fallback (docs/189 D189-6). That fallback maps the model's **one track → one voice** and a
retrigger resets the voice, so the previous note's release tail is destroyed at the exact moment the next
note starts — precisely on the dense Majora's Mask material, where a channel's layers carry overlapping
phrases. The real engine would have kept the released note in the pool.

This is therefore a **playback-engine** capability, not a writer one (the exported N64 stream already gets
release overlap from the hardware's own note allocation when it is played by the game). The release-tail
playback lands with the central-format rework's engines:

* docs/189 **P4** (software-mixer renderer, IT): the NNA note-off path above, virtual voices.
* docs/189 **P5** (N64 audio renderer): per-ABI note pools (16 SM64 / 24 OoT+MM) allocating a note per
  trigger, released notes kept until their release ends, the pool's priority/steal rule applied.

**Requirement to those phases, in the user's terms:** a note that starts while another note on the same
channel is still sounding must *release* the earlier note and allocate a further voice from the engine's own
pool; a released note keeps sounding until its ADSR release ends; the engine's declared simultaneous-voice
figure is the pool, and the target driver says that figure to the user (below).

The playback files are held by the active `hub-playback-rework` row; this round changed nothing under
`core/src/play/`, `core/include/akseq/play/`, `ui/playback.*` or `ui/shell.cpp`.

## 190.3 What landed in this round [M]

1. **The target-driver note now states the virtual-voice count.** The same note the user read on 2026-11-12
   ("16 software channels over 2 hardware output channels") now continues with the measured engine limit:
   * N64: `PLAYABLE. 16 SOFTWARE CHANNELS OVER 2 HARDWARE OUTPUT CHANNELS; 16-24 VIRTUAL VOICES (THE GAME'S
     NOTE POOL); N64 MML (AUDIOSEQ).`
   * IT: `PLAYABLE. 64 SOFTWARE CHANNELS OVER 2 HARDWARE OUTPUT CHANNELS; UP TO 256 VIRTUAL VOICES;
     IMPULSE TRACKER IT2.`
   The numbers live in the new `core/include/akseq/config/output_driver_voices.h` (`virtualVoicesForDriver`),
   measured facts commented with their decomp sources; the note is catalogued in en+ja
   (`newsong.driver.virtualVoices.*`) so a language switch cannot leave it half-translated.
2. **The measured capability is pinned.** `tests/n64_output.cpp` `checkVirtualVoices()` asserts the N64 pool
   floor/ceiling (16/24), the IT 64 channels / 256 virtual voices, and that a hardware-voice row (ff7) claims
   no software fact. A drift in the numbers the target note prints fails this test.
3. The decomp evidence, the fallback explanation and the two renderer-phase requirements are recorded here for
   the rework session; the `PlaybackProfile` will own the per-ABI pools once it grows them (docs/189 D189-5),
   at which point `output_driver_voices.h` folds into it and goes away.

## 190.4 Verification

**Build [M].** `build-ui` `akseq-qt` target exit 0, no warnings in `ui/` (the new header is exercised by the
test TU and the dialog; the app relinked after the previous session's app released the exe).

**Tests [M].**

* `n64_output` — **101 checks, 0 failures**, including the new `checkVirtualVoices()`: N64 pool floor 16 /
  ceiling 24 / virtual-voice count 24; IT 64 channels and 256 virtual voices; `ff7` answers empty facts.
  (The test run is `build-ui\tests\n64_output.exe` from the fresh build.)
* `--selftest-n64` on `build-ui\ui\akseq-qt.exe` with `AKSEQ_N64_DIR`/`AKSEQ_LIBRARY_DIR` redirected to
  scratch: exit 0, `n64 import self-test: PASS`, and the docs/181 voice-length line plus all three docs/187
  rendered-readback PASS lines (reverb delay/buffer filled, AL aux bus named, Tracks tile says software
  channels) unchanged.
* `--locale en --ui-strings` and `--locale ja --ui-strings`: **344 of 344 resolved PASS** in each language, so
  the three new catalogue keys resolve.

**What the user sees [M, screenshots `scratch/n64/work/voicegate/rev_modal_voices.png` and
`rev_modal_voices_ja.png`].** The open-preview modal's target note for the N64 row, rendered:

* en — `PLAYABLE. 16 SOFTWARE CHANNELS OVER 2 HARDWARE OUTPUT CHANNELS; 16-24 VIRTUAL VOICES (THE GAME'S NOTE
  POOL); N64 MML (AUDIOSEQ).`
* ja — 「再生可能。ソフトウェアチャンネル 16（ハードウェア出力 2）、仮想ボイス 16～24（ゲームのノートプール）、
  N64 MML (AUDIOSEQ)。」

(The IT row takes the same path: 64 software channels, up to 256 virtual voices.)

**Package [M].** `tools/package_dist.ps1 -BuildDir build-ui` exit 0 (rebuilt, deployed, in-package
`--selftest-ui` PASS; the later New Song-dialog fix is in the same package). Deployed
[dist/8Cetra](../../dist/8Cetra) `8Cetra.exe` sha256
`0549C4464B7901A57DAB3455A1F3245D51CAD11D9146CB6582A9C36C870DC711`; zip
`dist\8Cetra-5983fd62-win64.zip` sha256
`F112601EB07B2CBD4C90025F4FE2F88B0AB08DB87F942B0A117F2C8B32FB655E` (this checkout is shared: the package builds
the working tree at the round's commit, so it also carries the other active sessions' compiling work, as
previous rounds' packages did). The DEPLOYED exe re-ran `--selftest-n64` (exit 0, `n64 import self-test: PASS`,
all docs/181/187 lines PASS), `--locale ja --ui-strings` (344 of 344 PASS), the target note was re-read off it
(`scratch/n64/work/voicegate/rev_modal_voices_pkg.png` — the "16-24 VIRTUAL VOICES (THE GAME'S NOTE POOL)"
clause), and the **New Song dialog's fixed note** was re-read off it too
(`scratch/n64/work/voicegate/newsong_note_pkg.png` — "Playable. 24 hardware channels; AKAO VERSION_1_0." for the
default FF7 row, where the missing-key placeholder used to be).

## 190.5 Follow-up: the New Song dialog carried the same note — and the key rename broke it [M]

Found while checking the other driver-picker surfaces after the virtual-voice round: **the New Song dialog's
note no longer rendered a sentence at all.** It kept its own copy of the template logic, and when the playable
keys split into `newsong.driver.playable.hw` / `.sw` (docs/187 §187.2), only the open-preview modal was
updated; the New Song copy still called the removed bare key `newsong.driver.playable`, so it rendered a
missing-key placeholder (the same defect class docs/177 measured for driver lists: two copies of one rule).
That copy would also still have printed the bare version name (so an N64 row could have read "AKAO N64 MML")
and had no virtual-voice clause.

**Fix:** the note now has ONE owner, `akseq::ui::driverPlayableNote(const MusicSystemDriver&)` in
`ui/driver_picker.h`. It composes the playable/roadmap sentence, the hardware-voice vs software-channel word
(`driverChannelsAreSoftware`), the measured virtual-voice count (`config/output_driver_voices.h`) and the
display-name version string (`akaoVersionDisplayName`); the open-preview modal
(`ui/song_list_dialog.cpp refreshDriverNote`) and the New Song dialog (`ui/new_song_dialog.cpp`) both call it,
so they cannot disagree again. No locale change was needed — the keys the shared function uses are the ones
already catalogued in docs/187/190.

**Verification [M].** `--shot-dialog newsong` on `build-ui\ui\akseq-qt.exe` renders the sentence (screenshot
`scratch/n64/work/voicegate/newsong_note.png`); `--shot-dialog songlist` is unchanged
(`rev_modal_voices.png`); `grep` shows no source still references the removed bare key; `--locale en|ja
--ui-strings` PASS. A build-blocking warning in another active session's `ui/playback.cpp` held the app link
for part of this round; the dialog objects themselves compiled clean (`song_list_dialog.obj`,
`new_song_dialog.obj`, `driver_change_dialog.obj`), and the screenshots were taken once that session's tree
built again.

**Check gap named:** `--ui-strings` does not scan source `tr("…")` literals — it resolves a fixed list — so a
renamed or removed key can linger in an unexercised branch. The shared-function consolidation removes the
duplicate call site, but a source-literal/catalogue cross-check is still missing; recorded here rather than
claimed fixed.

## 190.6 Open

1. **The release-tail PLAYBACK itself** is the rework's P4/P5, as stated above; until then the PSX fallback
   still cuts released notes at a retrigger, and this note does not claim otherwise.
2. **Per-ABI voices in the target note:** the N64 row quotes the measured 16-24 range because one `n64` row
   covers SM64/OoT/MM. Once the N64 renderer selects its pool from the song's ABI, the note can state the
   song's exact pool instead of the range.
