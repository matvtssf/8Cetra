# 216 — The input-driver edit audit: the AKAO-byte refusal is gone from every family

Date: 2026-11-20. Status: **implemented and measured.** The owner's report was the status line

> cannot move: insertControlEventBytes: this document is written in its source driver's own bytes, not AKAO's, so
> the AKAO byte editor cannot edit it

on a note drag of an imported song, with the ruling that this app is not "just outputting to AKAO": its purpose is
to edit, then output to another format or only to `.8ct`, which means every input's notes must be editable once the
song is in the app's central model.

## 216.1 What the sentence was, and why it was wrong

The sentence came from `akaoByteEditRefusal` in `core/src/edit/song_edit.cpp`. Five primitives splice or rewrite
AKAO **bytes** — `insertControlEventBytes`, `moveControlEventToTick`, `deleteControlEvent`,
`setControlEventOperand`, `replaceControlEventBytes` — and on a source-byte document (a `Sequence` whose
`SourceDriver` is not `Akao`) those bytes are the *source driver's* language, so using them would corrupt the
stream. The 2026-11-12 guard stopped that corruption by **refusing the edit**, which was the wrong answer to a
user gesture: docs/158 §158.8 already records the owner's ruling that imported music is always editable as the
output music and that nothing is read-only because of its source. The refusal then leaked into the status bar as
"cannot move: …" whenever a gesture reached a primitive.

The concrete path that produced the owner's message: **Lufia (Neverland)** was never added to
`edit::isSourceByteDocument`, which listed N-SPC, Suzuki and NES by name. A Lufia note dragged in pitch therefore
took the AKAO branch of `MainWindow::noteMoved` → `setNoteKeyAcrossOctaves` → `insertControlEvent` →
`insertControlEventBytes` → the refusal. Two further Lufia defects were hiding behind the same gate: the decoder
never filled `Event::deltaTime`, so every Lufia note looked one tick long to the model-field editor, and
`setSourceNoteKey` applied AKAO's `opcode += delta` law to a driver whose long-note byte *is* the key and whose
`raw[0]` is the duration.

## 216.2 The fix: one predicate, one dispatch, per-driver laws

1. **`isSourceByteDocument` is the enum's meaning, not a list.** `driver != Akao` — a family added later is
   covered the day it lands. Every shell route that already branched on this predicate (note move, group drag,
   resize, insert, delete, split, transpose, effect-tab add/delete) inherited Lufia at once.
2. **The five byte primitives dispatch by document** (`core/src/edit/song_edit.cpp`). An AKAO document keeps the
   AKAO byte editor unchanged; anything else is routed to the new
   `core/include/akseq/edit/source_control.h`, which edits the **model's own fields**: a move rewrites
   `Event::tick` and keeps the track in tick order, a value edit writes the command's own operand byte (a
   Neverland command carries its length first, so its value is resolved to the right byte), a delete removes the
   event and remaps branch targets through their offsets, a replace keeps the dialect's command and sets its
   value, and an insert maps the requested AKAO effect onto the dialect's own command where one exists.
   The note primitives dispatch too: `setNoteKey`, `setNoteKeyAcrossOctaves`, `setNoteDuration`,
   `moveNoteStart`, `insertNote`, `deleteNote`, `transposeTrack`/`transposeAll`, `setTempo`.
3. **Per-driver note-byte laws** (`core/src/edit/source_notes.cpp`, `rewriteSourceNoteByte`): N-SPC's command
   byte (`$80..$C5`), Suzuki's `durationIndex*14 + noteIndex` pair, Lufia's resolved key or `0x80|key` (leaving
   the duration byte alone), and the NES model's `key` field. A target a driver's byte cannot name is refused
   **by that driver's own law**, with a sentence about the pitch, not about provenance.
4. **The Lufia decoder fills `deltaTime`** from each timed command's length byte, so a move holds the note's end
   instead of treating every note as one tick.
5. **The UI routes its inserts by family.** `RackNodeEdit` carries the page's `EffectKind`; on a source-byte
   document the rack's insert/stroke calls `addSourceEffect` (the dialect's own command), and the Tempo page's
   freehand stroke is not offered (a tempo change is the Insert dialog). `Insert ▸ Tempo Change` writes the
   N-SPC tempo command through the measured law `BPM = 625 * operand / 256` (`insertSourceTempo`); the transport
   tempo field rewrites the song's existing tempo command (`setSourceTempo`). A metre change on a source document
   is refused with the dialect's own reason: those streams carry no time-signature command.
6. **The refusal is deleted.** `akaoByteEditRefusal` and its sentence no longer exist in the tree; the guarded
   primitives have source-model implementations instead. A request a dialect genuinely cannot express is
   answered with a sentence naming the driver and the command.

## 216.3 A crash the first real Lufia edit exposed (fixed)

`Playback::load` destroyed the native S-DSP engine (`sdspEngine_.reset()`) and cleared its flags **before**
`stopAudio()` joined the device thread. Every Lufia edit had been refused, so this ordering had never been
reached with the native engine live; the first successful edit (the group drag) freed the engine inside the
render callback and the process died with `0xC0000005` in `stopAudio`. The teardown now happens **after** the
join (and, in the seamless branch, the outgoing engine is kept alive until the swap has happened). This is a
pre-existing lifetime bug in `ui/playback.cpp`, not a consequence of the dispatch.

## 216.4 The audit, per input family

"Lands" is what `Sequence::driver` the document has after import; a family that lands `Akao` is already on the
byte editor and needs no dialect path.

| Family | Lands | Notes editable | Effect nodes | Tab add/delete | Tempo |
|---|---|---|---|---|---|
| FF7 / FF8 / FF9 PSF | Akao | yes (byte editor) | yes | yes | yes (0xE8) |
| FF4 / FF5 / FF6 / CT / RD SNES | Akao | yes | yes | yes | yes |
| N64 (Audioseq/USF), NDS, FFX PS2, Sony SEQ/VAB, TOSE SNTp, SMD/WDS, IT, MIDI | Akao (converted at import) | yes | yes | yes | yes |
| N-SPC (SMW, All-Stars, ActRaiser) | NinSnes | yes (model fields) | drag/delete/value | yes | yes (vcmd `$E8`/`$E2`) |
| Suzuki (SD2, SD3, SMRPG) | SuzukiSnes | yes | drag/delete/value | yes | named limit (not measured) |
| Neverland (Lufia 1/2) | LufiaSnes | yes | drag/delete/value | named limit (no command table yet) | named limit |
| NES (FF1/2/3) | Nes (or Akao via the ROM route) | yes (model fields) | drag/delete/value | named limit | named limit |

Measured with `--selftest-ui` against the deployed-vs-new binaries on the same songs:

| Song | Driver | Refusal hits, before → after | Group drag | Note drag |
|---|---|---|---|---|
| Lufia II 101 Time of Judgement | LufiaSnes | (old binary never completed an edit) → **0** | **2/2 PASS** (moved 2 notes by 2 ticks) | not measured: the Lufia bridge stamps no model binding |
| SMW 005 Game Select | NinSnes | 0 → **0** | 0/2 (pre-existing FAIL, unchanged) | 2/2 PASS |
| SD3 101 Not Awaken | SuzukiSnes | old binary **crashed** → **0** | not measured (one note on the track) | not measured (same) |
| FF1 Final Fantasy (USA) | Nes → Akao | 0 → **0** | 0/2 (the documented NES tick-authoritative residual, unchanged) | 0/2 (same) |
| FF7 101 The Prelude | Akao | 0 → **0** | 0/2 (pre-existing FAIL, unchanged) | 3/3 PASS |

Every row's after-run greps clean for `source driver`, `insertControlEventBytes` and `cannot move:`.

Fixture-free coverage: `tests/source_notes.cpp` now walks all five `SourceDriver` values through the public
primitives (value edit, move, delete, pitch drag, insert) and pins that a source document edits its model, that
an AKAO document keeps the byte editor, and that the retired sentence is never produced;
`tests/lufia_spc.cpp`'s 2026-11-12 refusal pin is inverted to the same contract. Both pass
(`ctest -R "source_notes|lufia_spc"`).

## 216.5 Named residuals (not fixed here, and not hidden)

1. **NES drags** remain on the documented tick-authoritative path (docs/158's named residual): an imported
   FF1/2/3 song through `--nes-rom` lands the AKAO-converted model, whose ticks are not the running sum of
   deltas, so a move retimes a block. Unchanged by this round and reported by the check.
2. **The Lufia bridge does not stamp the model-event binding** into its playback copy (`target`), so the
   piano-roll note-drag check reports "not measured" for Lufia; the real-mouse group drag does run and passes.
   The other three source bridges stamp it.
3. **Lufia/Suzuki/NES effect-tab add/delete** still answer with their named capability limit
   (`addSourceEffect`/`deleteSourceEffect` wire N-SPC and Suzuki; Lufia's command table is not written yet).
   Node drag/value/delete work for every source family through `source_control`.
4. **A source document has no metre command**; `Insert ▸ Metre` says exactly that.

## 216.6 Files

`core/include/akseq/edit/source_control.h`, `core/src/edit/source_control.cpp` (new);
`core/src/edit/source_notes.cpp`, `core/include/akseq/edit/source_notes.h` (predicate + per-driver laws);
`core/src/edit/song_edit.cpp` (dispatch, `setTempo`); `core/src/edit/source_effects.{h,cpp}` (insert index);
`core/src/codec/snes/lufia_spc.cpp` (`deltaTime`); `ui/shell.cpp`, `ui/effect_rack_view.{h,cpp}`,
`ui/insert_dialogs.cpp` (routing); `ui/playback.cpp` (engine lifetime); `ui/main.cpp` (per-line selftest flush);
`tests/source_notes.cpp`, `tests/lufia_spc.cpp`; `core/CMakeLists.txt`.
