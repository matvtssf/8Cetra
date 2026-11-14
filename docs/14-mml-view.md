# The MML view of the sequence model

**`core/include/akseq/mml/mml.h`, `core/src/mml/mml.cpp`, `tests/mml_roundtrip.cpp`.**

BRR890's donated compiler lives OUTSIDE this checkout, at
`C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\` (docs/20 §20.4 — it moved out of the repository
so a build can never depend on it, and so a scratch or build cleanup cannot delete it). It is integrated as a
**bidirectional view** of the one model 8Cetra already has, `codec::akao::Sequence`. The user's framing
is the specification, verbatim:

> *"We'll be building MML from the loaded sequence data. We should treat the MML data as an alternative
> to the sequencer tab (ie: everything that imported MML will update sequencer tab data, and vice
> versa)."*

So there is no second source of truth. MML is a way of looking at the sequence and a way of editing
it, and the two directions are the same table of token spellings read backwards.

## 1. MML is an OUTPUT format here, not a container

**AKAO VERSION_1_0 has no MML in the file at all** (format documented in docs/02; the old `docs/13` reference was
never written) — the format is binary, `0x00-0x99`
note bytes and `0xA0-0xFF` opcodes. A song can never be *read* as MML; the text is generated from the
decoded model and edited as a view of it. That is why the MML tab was added empty and why this work is
a renderer plus a parser rather than an importer.

## 2. What was ported, and what was not

The token spellings and the structure (`#MML`, `#reverb`, `#track`, notes with length suffixes,
`%`-control words, `[...]N` loops, raw `$XX` bytes) come from `akao_mml.py::_decompile_ps1_track` and
the handover's §5 "Common MML language" and §7 "Early PS1 AKAO profile". Every spelling is listed in
`mml.h` and pinned token-by-token in the test.

**Not ported, and each for a stated reason:**

| left out | why |
|---|---|
| `lN` default length | every note carries its own suffix instead; stricter, and unambiguous without parser state |
| dotted durations and their tie-splitting | they expand into ties and retime a track; that is an edit with a layout consequence |
| `#A=` / `#name=` macros, `!` compile-stop | text-shaping features a view does not need; `!` fails loudly rather than truncating |
| `%d1`/`%d0` percussion | the handover's `%d1` computes a relative pointer, and our model does not decode the drum table (see §4) |
| RS3 wave / EDL / `#DRUM` table language | `rs3_commands.json` is a different note format, a 38-byte header, eight tracks and a sample allocator this project has no model for |
| the `/` loop-destination marker | a jump prints its resolved destination instead, which is lossless and readable |
| `ps1_l_commands.json` | the handover itself calls it "partial" and "not a finished late compiler" |

## 3. The round trip, and what it refuses to do

The assertion is the strongest one available, and it is checked in both halves:

```
sequence -> toMml -> fromMml -> sequence'    must equal the original
```

* **event by event** — opcode, all three operand bytes, offset, tick, delta, duration, key, signed
  operand, branch target and category;
* **byte by byte** — the reparsed model is re-encoded through `encodePreservingSource` with the
  unclaimed-byte overlay measured from the original, and compared with the song's own bytes.

`fromMml` does not invent a layout. It writes the bytes the text determines **at exactly the offsets
the shape's model says the events are at**, so every byte the model does not determine (the ~21% of
each song the decoder's single-path walk never reaches — `akao_encode.h`) is carried through from the
source frame and the exporter can still reproduce the song.

**The one rule it enforces: a token must cover the same number of bytes as the event it lands on.**
Width is the whole safety argument. Every later byte keeps its offset, so a track pointer, a `0xC9`
loop count, a relative `0xEE`/`0xF0` jump destination and a `0xEC` drum pointer all keep meaning what
they meant. Within that width anything may change — a note's pitch and length both live in the one
note byte, so `c4 -> d8` is accepted, as is `v100 -> v42`.

A **width change** moves every byte after it and would retarget those relative addresses. Relocating
them is the compiler's job — BRR890 does it in `_patch_address_commands` from a compilation base
address, which is also what `Sequence::vma` carries — and it is not implemented, so `fromMml` refuses
it with `Code::UnsupportedValue` and a detail naming the track, the token and the model byte. Adding
or removing events, and re-timing, are refused the same way. That is the next step; it is the only
thing standing between this module and a full MML compiler.

## 4. Where BRR890 and this project disagreed, and what was done about each

The handover was written against a different decoder. Four of its readings differ from the one
VGMTrans and gate G2 pin for us, and each was resolved in favour of **our model**, with the reason
recorded rather than guessed:

| opcode | our decoder | BRR890 | resolution |
|---|---|---|---|
| `0xA2` NextNoteLength | **one** operand (VGMTrans `EVENT_ONE_TIME_DURATION`) | two: `_emit_length_override` writes `A2 ticks note`, and its decompiler reads the note byte as A2's second operand | both readings consume the same three bytes; only the SPLIT differs. 0xA2 occurs **2672** times across the 90 songs, so no merged `c=48` form was invented. It prints raw (`$A2 48`), the next note keeps its own byte, and the divergence is recorded |
| `0xEC` DrumOn | **two** operands, a signed 16-bit relative drum pointer (VGMTrans `EVENT_DRUM_ON_V1`) | its JSON says `args: none`; its decompiler consumes three bytes and computes the pointer from a signed 16-bit relative value | **the handover contradicts itself**, and its decompiler agrees with us. Our width is kept; the byte prints raw because the drum table is not in the model |
| `0xD4`/`0xD5` | PitchSideChainOn/Off (VGMTrans) | its JSON says `echo_on`/`echo_off`; its §7 control list mentions neither | unverified either way; kept ours, printed raw |
| `0xDB` | PortamentoOff, **no** operand (VGMTrans) | its JSON lists it twice — `detune` (s8) and `portamento_off` (none) — and its decompiler emits the no-operand form | its own decompiler agrees with us; the JSON's `detune` is the outlier |

Two more places where BRR890's tables are *less* complete than ours, which is why our widths are the
ones used:

* `0xDC` (FixedDuration), `0xEF` (CpuConditionalJump) and `0xF3`–`0xF7` have no entry in
  `PS1_AKAO_DECOMPILE_ARG_LENGTHS`, so its decompiler reads them as zero-operand bytes. `0xEF` is
  three operands in VGMTrans and in our table; a song containing one would desync its decompiler.
  (None of the 90 FF7 songs contains `0xEF`, `0xF0` or `0xF1`, so this is a latent bug rather than an
  observed one.)
* `0x83`, below.

## 5. The `0x83` tie boundary — a decoder bug BRR890's arithmetic found, and it was fixed

This started as a note in `mml.h` about a disagreement and ended as a fix in `akao_seq.cpp`, because
the user asked for the AKAO implementation to be corrected from these sources where they are right.

The note range is `0x00..0x99` = 154 bytes and the encoding is `pitchClass * 11 + lengthIndex`, so
fourteen classes of eleven lengths divide it exactly: classes 0–11 are the twelve notes, and the last
byte of pitch class 11 is `11*11+10 = 0x83`. Class 12 is the tie (`0x84..0x8E`) and class 13 the rest
(`0x8F..0x99`). Our decoder had VGMTrans' `op_tie = op >= 0x83`, which takes the last byte of `b` away
from the notes and gives the tie twelve lengths instead of eleven. BRR890's decompiler uses the
arithmetic. Three measurements say the arithmetic is right:

1. **The arithmetic itself** — and note that VGMTrans' own `VERSION_3_0` path computes
   `note_byte = (status - 0xF0) * 11`, i.e. always a multiple of 11, so `0x83` can never be a tie
   there. The threshold is loose where it cannot bite, which is what a loose threshold looks like.
2. **The census** over all **245,107** note-range events in the 90 songs: length index 10 occurs for
   **every** pitch class 0–11 (counts 429 114 17 15 6 15 5 21 3 22 42 **19**). Under the old reading
   pitch class 11 would be the only one of the twelve with no index-10 event at all, and `0x83`'s 19
   sit between its neighbours' 22 and 42. The tie's index 10 (`0x8E`) is 7.
3. **The music**, which decided it. Where `0x83` is visible in context it is a step of a chromatic
   scale, and the tie reading deletes that step:
   * `115 Oppressed People` `+0x73 key 60` → `+0x74 OctaveDown` → `+0x75 op 83` → `+0x77 key 58`:
     **C5 [octave down] B4 A#4**, a descending chromatic run;
   * `402 Weapon Raid` `key 70` (A#5) → `op 83` → `OctaveUp` → `key 72` (C6) → `key 73` (C#6):
     **A#5 B5 C6 C#6**, an ascending one.

**A method lesson, recorded because it nearly produced a wrong report.** The first census used
`psfinfo --disasm <file>` with no count argument, which **stops after about 1150 events**. It
therefore missed 94% of `417 World Crisis` and concluded that only two songs contained a `0x83` when
the true answer is three. `--disasm <file> N` is the spelling that shows everything. Handover method
rule 1, earned again: *a tool that does not show something is not evidence that the thing is missing.*
What caught it was the digest tool (§7), which has no cap.

**Blast radius, measured:** the byte stream is unchanged (one byte is consumed in both readings), so
this is a classification fix, not a walk change. `tools/vgmref/vgmcompare.py` is unaffected **by
construction** — its comparison keys on the opcode byte, the tick and note dur/delta, all identical
for a tie and a note of the same length — so the "0 of 90 parse-level divergences" result stands. What
did change is the canonical event text, and with it `tests/decode-digest.txt` for exactly the three
songs that contain a `0x83`: **115 Oppressed People, 402 Weapon Raid, 417 World Crisis**. The digest
was regenerated (§7).

## 6. The volume/expression swap is deliberately not ported

BRR890's decompiler emits `0xA3` (the driver's Volume) as `%x` and `0xA8` (Expression) as `v` when
producing FF7 workflow text, and its handover says plainly that this "output-only swap does NOT
change compilation's v=A3/%x=A8 mapping, so a generic binary-identical round trip is not guaranteed".
For FF7 its own decompiler therefore does not round-trip through its own compiler.

This module emits `v` for `0xA3` and `%x` for `0xA8` — the reading BRR890's **compiler** uses —
because that is the one that round-trips and because text from this tab is meant to be handed to that
compiler. A caller that wants the FF7-workflow spelling can swap the two tokens; a caller that wants
a round trip cannot.

## 7. Verification

`tests/mml_roundtrip.cpp` is fixture-free for everything except its last section.

* **The dialect, pinned**: 56 control tokens plus the note spelling, checked one by one, plus the
  big-endian `0xEA` reverb word at the byte level and the merged alternate key-on `@0xNN,D`.
* **Every opcode the decoder can produce**: a synthetic harness round-trips **84 of the 96** opcodes
  in `0xA0-0xFF` (the other twelve — `0xE0-0xE7`, `0xFA-0xFC`, `0xFF` — have no established meaning
  and the decoder rejects them, so no text exists for them). This is stronger than the fixture sweep,
  because **the 90 songs do not contain every opcode**: the census never meets `0xEF`, `0xF0`/`0xF1`,
  `0xDC`, `0xD2`/`0xD3`, `0xDA`/`0xDB`, `0xEA`/`0xEB` or `0xEC`.
* **Structure**: two tracks, a forward jump over a hole the walk never reaches, a counted loop, a
  reverb value, octave arrows.
* **Comments are content-free**: nested braces, `//` and `;` change neither the model nor the bytes.
* **The round trip can fail**: `v100 -> v42` and `c4 -> c8` must change the model (a `fromMml` that
  returned its input unchanged would fail here); deleting a token and widening a token must be refused
  with `UnsupportedValue` and a relocation message; and six kinds of rubbish must be refused.
* **The fixture sweep**: **90 of 90 songs round-trip exactly, text and bytes** (245,107 events), with
  an opcode census that names which opcodes are shown by name and which print raw.

The digest was regenerated for the three songs named in §5. `tools/psfinfo/main.cpp` does not compile
in the tree at present (pre-existing, mid-edit by another writer: `Machine::write32` private access at
line 3058 and a `probe` arity mismatch at line 3932), so `psfinfo --digest` could not be run.
`scratch/mml_digest.cpp` reproduces the two lines of that path that matter — `loadChain` → `flatten` →
`decode` → `Sha256::hexOf(toText(seq, true))` — and **it was checked against the gate**: it reproduces
**87 of the 90 committed hashes byte for byte**, and the three it disagrees with are exactly the three
songs whose `0x83` events changed classification. A tool that matched none of them would have been
measuring something else.

## 8. What is left

* **Address relocation**, which is what turns this from a view that can edit values into a compiler
  that can edit structure: inserting and deleting events, re-timing, and moving a jump destination.
  BRR890's `_patch_address_commands` and `_patch_ps1_relative_loop_jumps` are the reference for it.
* **The drum table** (`0xEC`), which would give `%d1` a meaning and make drum kits visible in the text.
* **`0xA2`'s operand count**, which needs the driver or a byte-identical compile against BRR890's
  compiler to settle. It is recorded, not guessed.
* **The tab itself** (`app/main.cpp`), which `ui-redesign` owns; this round delivers the engine only.
  §9 is the wiring, written down so it does not have to be rediscovered.

## 9. The tab — wired, read-only

**DONE — in the Win32 shell, since retired by Q7** (the Qt shell's equivalent is `MmlView` in
`ui/mml_view.cpp`, docs/17 §17.9.6). `app/main.cpp` now includes `akseq/mml/mml.h` and the
`sidebarTab == 3` block renders `akseq::mml::toMml(g_app.seq)` in a fixed-pitch face, over a dark
pane, wrapped to the pane. There is
no placeholder string any more: `mml.placeholder` ("MML export is not implemented yet…") was both
untrue and unused, so it was replaced in `locales/en.txt` **and** `locales/ja.txt` by `mml.nosong`, the
message for the one case that is still empty — no song open. `locgen` refuses to emit when the two
files disagree about their key set, so the pair has to move together; `loc_catalog` is the test that
holds it.

**Proof it works, rather than proof it compiles.** `tools/gui_shot.ps1` (which refuses to crop outside
its own bitmap and checks its region is still before attributing a change to a click) clicked the MML
tab and captured `scratch/mml_tab_new.png`; the pane shows `#MML 1`, the header comment, `#reverb 3`
and thirteen `#track` blocks of real MML. The same song's text from the engine, via
`scratch/mml_dump.exe`, is byte-identical to what the pane draws — including
`{ … id=96 reverb=3 size=0x14B0 length=0x14C0 trackBits=0x001FFF tracks=13 notes=2767
timestamp=1996-12-18 22:46:34 }`, which is the same sequence `psfinfo --disasm` reports for
`101 The Prelude`. So the tab is a view of the model and not a second copy of anything.

**Two build failures had to be fixed first, and neither was mine.** They are recorded here only so the
tree's history is readable; the details are in the commit message.

* `app/main.cpp` did not compile at all. The keyboard-audition feature was a half-landed migration
  **from** `PlaySound` **to** a slot-based second WASAPI output: the state (buffer, four slot atomics,
  reader cursor, output) was in place but `kAuditionSlotFrames`, `auditionRenderThunk` and
  `kAuditionTimer` did not exist, `kAuditionSlots` was an `AppState` member used unqualified, and
  nothing allocated the buffer the member's own comment promised. Completed: the two constants, the
  device-thread callback on the documented slot protocol, the timer that stops the device when the note
  is spent (with a deadline, because a machine with no device never renders), the one-time allocation
  in `wWinMain`, and a comment correcting the stale `PlaySound` note at the include.
* `tools/psfinfo/main.cpp` did not compile: `Machine::write32` was private at the VBlank-substitution
  call site, and `probe()` had grown a sixth parameter (`kickFlag`) that no caller passed. `write32` is
  now public with a comment saying why (the machine HLEs the kernel, so `--probe` has to stand in for
  interrupt delivery), and `--probe` takes the kick address as an optional final argument, defaulting
  to 0 = no substitution.

**Making it editable** is the next step, and it is bigger than it looks: `fromMml(text, g_app.seq,
g_app.flattened)` returns the edited `Sequence` and already reports, with a detail naming the track and
the token, the one edit it cannot do (a width change, §3). On success the app must adopt the result
*and* the frame it is expressed against, mark the song dirty and rebuild the piano roll; on refusal it
must show that message rather than a generic failure, because the message is the instruction for the
next round of work. Deliberately not wired yet: a surface that must reject some keystrokes is a UI
decision nobody has made.
