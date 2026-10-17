# Core audit 02 — bugs in `core/` (report-only)

Scope: `core/include/akseq/**` and `core/src/**` as they stand in the working tree (including the
uncommitted `akao_seq.cpp`, `akao_snes_v3*`, `nes_hub.cpp`, `nes_to_akao.cpp`, `player.cpp` changes).
Read-only: nothing was edited, built or run. Line numbers are from the files on disk at audit time.

Method: every claim below was checked by reading the enclosing function and the size of the buffer it
indexes. Suspicions that turned out impossible on closer reading are listed at the end of the detail
section rather than reported as findings.

Severity: CRITICAL = crash / memory corruption / security on untrusted input; HIGH = wrong output;
MEDIUM = edge case or measurable degradation; LOW = cleanup or latent fragility.

## Summary

| ID | Severity | File:line | One line |
|----|----------|-----------|----------|
| CORE-01 | CRITICAL | `core/src/emu/machine.cpp:157` | Unaligned 16/32-bit guest stores at RAM top write past `ram_` (heap OOB) |
| CORE-02 | HIGH | `core/src/edit/loop_regions.cpp:210` | `moveLoopRegion` changes `deltaTime`/`duration` but not the note byte, so the edit never reaches the bytes |
| CORE-03 | HIGH | `core/src/edit/song_edit.cpp:951` | `shiftFrom` mutates every offset and then fails on the 64 KB size check; failed insert corrupts the model |
| CORE-04 | HIGH | `core/src/edit/song_edit.cpp:951` | `shiftFrom` does not shift `Track::loopPoint`/`loopEnd`, so a length-changing edit strands the loop |
| CORE-05 | HIGH | `core/src/play/player.cpp:2897` | `framesRendered_ -= loop length` underflows `uint64_t` when one `render()` call spans the loop end |
| CORE-06 | HIGH | `core/src/psf/psf_file.cpp:528` | Unvalidated PS-X EXE `textVma` lets `flatten()` allocate ~4 GiB and throw `bad_alloc` |
| CORE-07 | MEDIUM | `core/src/codec/akao/akao_seq.cpp:610` | `measureCoverage` reads branch operands without checking they fit `available` |
| CORE-08 | MEDIUM | `core/src/codec/snes/snes_brr_bank.cpp:77` | ROM-wide BRR record scan is O(rom_size x blocks) per candidate; pathological images can stall |
| CORE-09 | MEDIUM | `core/src/play/player.cpp:1862` | Cue/mod trace rings are read without a seqlock re-check; a torn record is possible |
| CORE-10 | MEDIUM | `core/src/psf/psf_file.cpp:476` | `_lib` tag value is joined to the directory unchecked: `..\..` escapes the PSF's directory |
| CORE-11 | MEDIUM | `core/include/akseq/codec/snes/akao_snes_v3_rom.h:60` | 1.8 MB / 18,409-line generated table included from a public header, in 5 non-test TUs |
| CORE-12 | LOW | `core/include/akseq/play/player.h:1003` | `loopTick_` is never assigned; `Player::loopTick()` always returns 0 |
| CORE-13 | LOW | `core/src/psf/psf_file.cpp:580` | `_selfcontained` is set twice in `makeSelfContained` (second call is dead) |
| CORE-14 | LOW | `core/src/psf/psf_file.cpp:448` | `_libN` collection stops at the first missing number, silently dropping later entries |
| CORE-15 | LOW | `core/src/edit/effect_lanes.cpp:274` | 0xE4–0xE7 treated as Slur/Legato although AKAO V1 maps them to EVENT_UNIMPLEMENTED |
| CORE-16 | LOW | `core/src/edit/song_edit.cpp:526` | `transposeAll` builds and discards an unused `before` vector and `left` counter |
| CORE-17 | LOW | `core/src/play/player.cpp:1652` | `directArticulation` is trusted; a bank-less player with index >= 6 indexes the 6-entry preview table |
| CORE-18 | LOW | `core/include/akseq/play/player.h:1158` | `voicePitches_` is written on the audio thread and read on the UI thread as plain `uint16_t` |
| CORE-19 | LOW | `core/src/play/akao_bank.cpp:291` | The derived second-collection id (`id`) is computed under a uniqueness rule and never used |
| CORE-20 | LOW | `core/src/play/player.cpp:3195` | `writeWav` builds RIFF sizes in `uint32_t` without checking `pcm.size()` fits |

Counts: 1 CRITICAL, 5 HIGH, 5 MEDIUM, 9 LOW (20 findings).

## Detail

### CORE-01 — Unaligned guest access at the top of SPU/CPU RAM writes past `ram_`
Severity: CRITICAL. Confidence: CONFIRMED.
`core/src/emu/machine.cpp:157-181`, `:127-137`; `core/include/akseq/emu/machine.h:62,208`.

```cpp
// machine.h:62,208
static constexpr std::size_t kRamSize = 2u * 1024u * 1024u;
std::vector<std::uint8_t> ram_;          // machine.cpp:40  ram_.assign(kRamSize, 0);

// machine.cpp:173-181
void Machine::write32(std::uint32_t address, std::uint32_t value) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    ram_[i] = static_cast<std::uint8_t>(value & 0xFF);
    ram_[i + 1] = ...; ram_[i + 2] = ...; ram_[i + 3] = ...;
```

`write16`/`write32`/`read16`/`read32` mask the 8 MB mirror down to `kRamSize - 1` but never check the
access width or alignment. `i == kRamSize - 1` is reachable with `p == 0x001FFFFF` (a valid RAM address),
and then `write32` writes `ram_[0x1FFFFF .. 0x200002]` — three bytes past a 2 MB heap vector. `read32`
and `read16` read past it the same way.

Failure scenario: a crafted PSF/PS-X EXE (or any guest program) executes `sw`/`sh` at `0x001FFFFF`
(any odd address also works for `write16`); `psfinfo --emu` runs that guest. Result: heap corruption,
whose effect depends on the allocator — typically a crash in an unrelated later allocation. This is the
only memory-corruption path found that is driven directly by untrusted file bytes.

Suggested direction: reject or wrap unaligned / out-of-range widths in `read16/read32/write16/write32`
(the hardware raises an address error; a diagnostic tool can count it), or size `ram_` at
`kRamSize + 4` so the final word is representable.

### CORE-02 — `moveLoopRegion` writes the model but not the byte that encodes the length
Severity: HIGH. Confidence: CONFIRMED.
`core/src/edit/loop_regions.cpp:163-227` (write at `:210-218`).

```cpp
events[pred].deltaTime = predNew;
events[pred].duration = predNew;
const auto table = codec::akao::deltaTimeTable();
for (std::size_t i = 0; i < table.size(); ++i) {
  if (static_cast<std::int32_t>(table[i]) == predNew) {
    if (!events[pred].raw.empty()) events[pred].raw[0] = static_cast<std::uint8_t>(i);
```

The predecessor is guaranteed by `advancesTime()` to be a Note, Tie or Rest — and for those the length
lives in the **opcode byte** (`opcode = pitchClass * 11 + deltaIndex`, `akao_seq.cpp:309`), not in
`raw[]`, which is empty. The loop therefore changes `deltaTime`/`duration`/`raw[0]` but never
`opcode`; `akao::encode` writes `e.opcode` (`akao_encode.cpp:254`). The edit is model-only: export
re-emits the old length, and a re-decode produces different ticks from the edited model.

Two further faults in the same write: `duration = predNew` discards the decoder's two-tick cut
(`duration = delta - 2` unless slur/legato), and `Track::endTick` is not rebuilt after the new tick sum
(`:223-227` updates `e.tick` only), so track length and loop point disagree with the events.

Failure scenario: drag a loop region's start earlier by one table step, export, re-import — the loop
is where it was, while the editor shows it moved; the note's drawn length is two ticks too long.

Suggested direction: route the predecessor through the same opcode-rewriting helper `song_edit.cpp`
uses (`setDelta`, `song_edit.cpp:387-407`) and update `duration` from the measured adjustment, not from
`deltaTime`.

### CORE-03 — A rejected length-changing insert has already mutated the model
Severity: HIGH. Confidence: CONFIRMED.
`core/src/edit/song_edit.cpp:951-973`, caller `:1330`.

```cpp
bool shiftFrom(Sequence& seq, std::uint32_t at, int delta) {
  for (auto& track : seq.tracks) {
    if (track.offset >= at) { track.offset = ... + delta; }
    for (auto& e : track.events) {
      if (e.offset >= at) { e.offset = ... + delta; }
      if (e.target >= at && e.target > 0) { e.target = ... + delta; }
  ...
  const std::int32_t size = static_cast<std::int32_t>(seq.size) + delta;
  if (size < 0 || size > 0xFFFF) return false;      // <-- after every offset above has moved
```

The size check is last. `insertControlEventBytes` pre-checks `seq.size >= 0xFFFF` (`:1303`) but a
multi-byte span can still overflow: size `0xFFFE`, span 4 → `size` becomes `0x10002`, `shiftFrom`
returns false, and the caller returns an error while every event/track/branch offset at or after `at`
has already been shifted and `seq.size` is unchanged.

Failure scenario: at ~64 KB sequence length, insert a control event (0xA5 uses 2 bytes) at the end of
a track. The error dialog says the edit failed; the in-memory model now has offsets one past the bytes
their tracks point at, so the next export fails coverage (`emit` reports the gap) or, worse, encodes a
different stream if the shift happens to cover the gap.

Suggested direction: compute and validate the new size before touching any offset, or make the
mutation stage transactional (apply offsets only after the size check passes).

### CORE-04 — Length-changing edits do not move a track's loop byte offsets
Severity: HIGH. Confidence: CONFIRMED.
`core/src/edit/song_edit.cpp:951-974`; contract `core/include/akseq/codec/akao/akao_seq.h:140-144`.

```cpp
// akao_seq.h:140-144
// Both are BYTE offsets within the sequence, not ticks ...
std::uint32_t loopPoint = 0;     // the 0xC8 LoopStart the loop returns to
std::uint32_t loopEnd = 0;       // the 0xC9 LoopUntil that closes it

// song_edit.cpp:952-963 — only track.offset, event.offset and event.target move
for (auto& track : seq.tracks) {
  if (track.offset >= at) track.offset = ...
  for (auto& e : track.events) { if (e.offset >= at) ...; if (e.target >= at ...) ...; }
```

`insertNote`, `deleteNote` and `insertControlEventBytes` all call `shiftFrom`. Inserting or deleting a
byte before a track's `0xC8` leaves `track.loopPoint` pointing one byte early. The Player resolves the
loop by taking the first event whose `offset >= track.loopPoint` (`player.cpp:508-514`), so it picks
the event *before* the real loop start — a wrong loop tick, not a missing one. `loopEnd` normally has no
consequence because the Player unions it with the music end (`player.cpp:560`), but it is still stale
in the model.

Failure scenario: open an FF7 song with a counted loop, insert one note before its `0xC8`, play — the
loop wraps at the previous event's tick.

Suggested direction: shift `loopPoint`, `loopEnd` (and any other byte-offset field) in `shiftFrom`
alongside `event.target`; a single loop over the same fields is enough.

### CORE-05 — Loop wrap underflows `framesRendered_` when one render call spans the loop end
Severity: HIGH. Confidence: CONFIRMED.
`core/src/play/player.cpp:2887-2901`, `:3155-3156`.

```cpp
if (loopEnabled_ && loopEndFrame_ > loopStartFrame_ &&
    elapsedFrames_ + done < loopLimit && framesRendered_ + done >= loopEndFrame_) {
  framesRendered_ -= static_cast<std::uint64_t>(loopEndFrame_ - loopStartFrame_);
  ++loopCount_;
  resetToLoopStart();
  continue;
}
...
framesRendered_ += frames;   // only here, after the whole buffer
```

Inside the chunk loop, `framesRendered_` is never advanced by `done`; the wrap test adds `done`
to it and the subtraction does not. A call that starts at `framesRendered_ == 0` and renders past
`loopEndFrame_` (any `frames` larger than the loop end, e.g. `renderPcm`'s one-shot whole-song render,
`player.cpp:3178-3187`) subtracts the loop length from 0 and wraps to `~2^64`. The next iteration then
sees `current` near `UINT64_MAX`, applies every remaining cue at once, and `chunk` for the
`nextCue_` boundary is computed from wrapped values. The audio is wrong from the first wrap onward and
`resetToLoopStart()` does not repair `framesRendered_` (`resetToFrame` never assigns it, `:2633-2759`).

Failure scenario: `renderPcm(song, options, maxSeconds)` on any FF7 song with a counted loop while
`PlayerOptions::loop` keeps its default `true` (`player.h:88`); the whole song is one `render()` call.

Suggested direction: compare `framesRendered_ + done` but subtract from a local cursor that is advanced
with `done`, or advance `framesRendered_` by `chunk` inside the loop and derive `done` from it.

### CORE-06 — A crafted PS-X EXE address makes `flatten()` allocate ~4 GiB
Severity: HIGH (crash/DoS on untrusted files). Confidence: CONFIRMED.
`core/src/psf/psf_file.cpp:512-539`.

```cpp
std::uint32_t start = exes.front().textVma;
std::uint32_t end = exes.front().textVma + exes.front().textSize;
for (const auto& e : exes) { start = std::min(start, e.textVma);
                             end = std::max(end, static_cast<std::uint32_t>(e.textVma + e.textSize)); }
...
program.image.assign(static_cast<std::size_t>(end - start), 0);
```

`parseExe` validates `textSize` against the *member file's* size but never validates `textVma`
(`:291-303`). Two chain members — a `_lib` whose `textVma` is 0x1000/size 0x10 and a song whose
`textVma` is 0xFFFFFF00/size 0x10 — give `start = 0x1000`, `end = 0xFFFFFF10`, and
`image.assign(0xFFFFEF10, 0)` (just under 4 GiB of zeroes). `std::bad_alloc` then escapes through an
API that otherwise returns `Result<T>`; nothing catches it, so the process terminates.

The per-member fit loop at `:532-540` would have rejected the pair, but only after the allocation.
Reaching `flatten` needs two files (the chain loader accepts a crafted `_lib`), which is why this is
HIGH rather than an immediate crash on a single file.

Suggested direction: bound `end - start` before allocating (e.g. `kMaxProgramSize + kPsxExeHeaderSize`
or the SPU/RAM window), and validate `textVma` in the same 0x80000000-run window `parseExe` implies.

### CORE-07 — `measureCoverage` reads branch operands past the sequence window
Severity: MEDIUM. Confidence: CONFIRMED.
`core/src/codec/akao/akao_seq.cpp:604-621`.

```cpp
const OpInfo& info = kOpTable[op - 0xA0];
width = 1u + info.operands;
if (op == 0xEE || op == 0xEF || op == 0xF0 || op == 0xF1) {
  if (info.operands == 2) {
    const std::int16_t rel = static_cast<std::int16_t>(readLe16(base + cur + 1));
```

Every other loop in this file bounds-checks before reading (`:335`, `:543`, `:621`). Here the read
happens before the `cur + width <= available` test and even the `claimed` loop that follows guards with
`cur + i < available` — evidence the author knew the tail can be short. A branch opcode at
`available - 1` makes `readLe16(base + available)` read one or two bytes past the span; if the
sequence ends at the image end (`available == image.size() - seq.offset`), that is past the heap buffer.

Reachable: the multi-successor walk deliberately visits conditional destinations that the decoder never
walked, so a crafted (or merely truncated) track can land a `0xF0`/`0xF1` one byte before the end.
Callers: `ui/shell.cpp:12583`, `tools/psfinfo/main.cpp:700`.

Suggested direction: reject `hasTarget` when `cur + width > available` and count it as an unknown
reachable byte, as the `0x9A-0x9F` branch already does.

### CORE-08 — BRR record scan is quadratic in the worst case
Severity: MEDIUM (performance). Confidence: CONFIRMED.
`core/src/codec/snes/snes_brr_bank.cpp:24-41`, `:77-82`.

```cpp
for (std::size_t at = 0; at + 2u < rom.size(); ++at) {
  std::uint32_t length = 0;
  if (recordLengthAt(rom, at, &length)) { records[static_cast<std::uint32_t>(at)] = length; }
```

`recordLengthAt` reads a u16 length and then walks `length / 9` blocks checking END flags. For every
offset of the image. On real ROMs most candidates fail the `% 9` or size test immediately, but a crafted
image whose bytes at every offset encode a plausible length and an END only in the last block costs
`rom_size x 7281` byte reads (a 4 MB image is ~3 x 10^10 iterations) before the `kMinRunRecords` filter
can help. The map also holds up to one entry per offset.

Suggested direction: bound the block walk by `kMinRunRecords * 64` blocks (a real record is far
smaller), or preselect candidate offsets by the alignment/shape of a packed bank.

### CORE-09 — Trace rings are read while the writer may be overwriting the slot
Severity: MEDIUM (data race / torn diagnostic record). Confidence: CONFIRMED.
`core/src/play/player.cpp:1805-1859` (writer), `:1862-1892` (reader).

```cpp
// writer: fields first, then
cueTraceSeq_.store(seq + 1, std::memory_order_release);
// reader:
const std::uint64_t seq = cueTraceSeq_.load(std::memory_order_acquire);
...
out[i] = (*ring)[static_cast<std::size_t>(s % kCueTraceCapacity)];
```

This is a single-writer/single-reader seqlock without the reader's second sequence check. When the
render thread laps the GUI reader, the reader can copy a slot that is being overwritten: half old, half
new fields — and under the C++ memory model that is a data race (UB), not merely a stale record.
`peekModulation` (`:1924-1947`) has the same shape.

Failure scenario: debugging an MCP/GUI consumer that polls slowly while a dense song runs; the trace
shows a record whose frame belongs to one cue and whose kind/voice belong to another.

Suggested direction: copy into a local record, re-load `cueTraceSeq_` with acquire, and discard when it
changed (or when `oldest > s`).

### CORE-10 — `_lib` is a path traversal
Severity: MEDIUM (security, local file read). Confidence: CONFIRMED.
`core/src/psf/psf_file.cpp:467-481`.

```cpp
auto lib = tags.find("_lib"); ...
const std::filesystem::path libPath = dir / libNames[i];
if (!std::filesystem::exists(libPath)) { ... }
auto sub = loadChainRec(libPath, maxDepth, depth + 1);
```

`libNames[i]` is raw tag text. `_lib=..\..\..\somefile` resolves outside the PSF's directory and the
file is read and parsed as a PSF/PS-X EXE. Only `parseExe`'s signature check gates it, so the impact is
"read an arbitrary file into memory and possibly crash via CORE-06", not exfiltration.

Suggested direction: reject absolute paths and any `..` component in `_lib` values (psflib does the same).

### CORE-11 — The 1.8 MB generated FF5 table is included from a public header
Severity: MEDIUM (compile time). Confidence: CONFIRMED.
`core/include/akseq/codec/snes/akao_snes_v3_rom.h:60`.

```cpp
#include "akseq/codec/snes/ff5_rom_songs_generated.h"   // 18,409 lines / 1.8 MB
#include "akseq/codec/snes/ff5_rom_verified_generated.h"
```

Every translation unit that includes `akao_snes_v3_rom.h` parses 1.8 MB of tables: `akao_bank.cpp`
(3,500 lines), `ui/shell.cpp` (~12k lines), `akao_snes_import_driver.cpp`, `akao_snes_v3_rom.cpp` and
four tools/test files. The header itself only needs the constants; the arrays are used by
`akao_snes_v3_rom.cpp`. `ff6_slot_map_generated.h` (71 KB) is included from `.cpp` files only, which is
the pattern the FF5 header should follow (declare `extern` arrays, define in the `.cpp`). Note the
uncommitted changes add more tests that include this header, so the cost is growing.

### CORE-12 — `Player::loopTick()` is a getter for a member nothing assigns
Severity: LOW. Confidence: CONFIRMED.
`core/include/akseq/play/player.h:1003`, `:708`.

```cpp
[[nodiscard]] std::uint32_t loopTick() const noexcept { return loopTick_; }   // :708
std::uint32_t loopTick_ = 0;                                                   // :1003
```

A tree-wide search finds no assignment to `loopTick_` (the loop machinery uses `loopStartTick_`/
`loopEndTick_`). The accessor is unused today, so this is not wrong output yet — it is a trap for the
next caller.

### CORE-13 — Duplicate `_selfcontained` set in `makeSelfContained`
Severity: LOW. Confidence: CONFIRMED.
`core/src/psf/psf_file.cpp:580-585`.

```cpp
out.tags.set("_selfcontained", "1");
// The tag SECTION is carried verbatim by `serialize`, so it has to be rebuilt here ...
out.tags.set("_selfcontained", "1");
rebuildTagSection(out);
```

The first call is dead; the comment that explains the rebuild sits between the two.

### CORE-14 — `_libN` collection stops at the first gap
Severity: LOW. Confidence: CONFIRMED.
`core/src/psf/psf_file.cpp:446-453`.

```cpp
if (auto lib = tags.find("_lib")) names.push_back(*lib);
for (int n = 2;; ++n) {
  auto name = tags.find("_lib" + std::to_string(n));
  if (!name) break;
```

A file carrying `_lib` and `_lib3` but not `_lib2` silently loses `_lib3`. The spec's numbered libraries
are contiguous by convention, so this is a robustness nit rather than a wrong parse of real files.

### CORE-15 — `0xE4`–`0xE7` are interpreted although AKAO V1 rejects them
Severity: LOW. Confidence: CONFIRMED.
`core/src/edit/effect_lanes.cpp:273-291`, `:550-568`.

```cpp
case 0xCC:  // SlurOn
case 0xE4:
  addPoint(slur.points, e, e.tick, 1, 1);
```

`akao_seq.cpp:108-115` maps `0xE0-0xE7` to `nullptr` and `decodeTrack` treats those bytes as hard errors
(`UnknownOpcode`). These cases therefore cannot match a decoded AKAO track; they are either dead or, if
an imported source reuses those byte values, they invent a meaning the decoder refuses to give them.

### CORE-16 — Dead bookkeeping in `transposeAll`
Severity: LOW. Confidence: CONFIRMED.
`core/src/edit/song_edit.cpp:515-542`.

```cpp
std::vector<int> before;
before.reserve(1024);
...
(void)left;
```

`before` is filled by nobody and `left` is computed then discarded; the comment above the second loop
describes the comparison that was intended.

### CORE-17 — `directArticulation` is not validated against the table it indexes
Severity: LOW (defensive; no current caller reaches it). Confidence: CONFIRMED.
`core/src/play/player.cpp:1651-1655`, `:2003`, `:2254`; `player.h:112-114`.

```cpp
std::size_t Player::resolveProgram(std::int32_t program) const noexcept {
  if (directArticulation_.has_value()) return *directArticulation_;
```

The value is stored into a `uint8_t` (`programOfTrack_`) and used as an index into
`bank_->articulations` (`:2003`) and into the six-entry `previewInstruments()` vector on the preview
path (`:2254`). The only caller (`ui/playback.cpp:398,474`) bounds `sampleId` by `articulationCount()`
first, so today it is safe; a second caller would not be. The `uint8_t` narrowing also silently wraps a
future bank with more than 256 articulations.

### CORE-18 — `voicePitches_` is a plain array shared across threads
Severity: LOW. Confidence: CONFIRMED.
`core/include/akseq/play/player.h:1158`, `core/src/play/player.cpp:3150-3153`.

```cpp
std::array<std::uint16_t, 24> voicePitches_{};   // written on the render thread
...
voicePitches_[v] = v < chip_.voices.size() ? chip_.voices[v].pitch : 0;
```

The neighbouring level arrays are `std::atomic<std::uint16_t>`; the header argues a torn-but-whole 16-bit
value is acceptable, but a non-atomic read concurrent with a write is still a data race under the C++
memory model. Making it `std::atomic<std::uint16_t>` costs nothing measurable at this rate.

### CORE-19 — The derived second-collection id is computed and discarded
Severity: LOW. Confidence: CONFIRMED.
`core/src/play/akao_bank.cpp:290-300`.

```cpp
std::size_t id = best.articulations.size();
std::size_t matches = 0;
for (...) { if (memcmp(...) != 0) continue; ++matches; id = i; if (matches > 1) break; }
if (matches != 1) continue;
```

`id` implements the header's "derive 53, do not hard-code it" claim (`akao_bank.h:262-266`) but is never
read afterwards; `startingArtId` is set from `best.articulations.size()` at `:316`. The uniqueness test
still runs, so behaviour is correct, but the documented derivation is not what is used.

### CORE-20 — `writeWav` arithmetic is 32-bit
Severity: LOW. Confidence: CONFIRMED.
`core/src/play/player.cpp:3195-3200`.

```cpp
const std::uint32_t dataBytes = static_cast<std::uint32_t>(pcm.size() * sizeof(std::int16_t));
const std::uint32_t riffBytes = 36u + dataBytes;
```

A render longer than ~2 GB of PCM (about 3 hours at 44.1 kHz stereo) truncates both sizes and writes a
WAV header that disagrees with the payload. The code writes the samples regardless of the header.

## Checked and dropped

These were suspected while scanning and are **not** findings:

- `flatten()`'s `textVma + textSize` wrap: the later per-member `uint64_t` check rejects the section, so
  only the initial `end` is affected. The allocation bound is reported as CORE-06 instead.
- `snes_brr_bank.cpp:147` `rom[sample.offset + length - 9]`: `length >= 18` and the record was bounds
  checked in `recordLengthAt`.
- `akao_snes_v3.cpp:723/741` `spc.aram[a]`, `[a + 1]`: `a` is a compile-time address (0x1A80/0x1AC0),
  far inside the 64 KB ARAM image.
- `akao_snes_v4.cpp` reads of the header and tables: each is preceded by an explicit range check
  (`:216`, `:385`, `:402`) and the walk checks `pc` against its own region every iteration.
- `nes_ff3.cpp:151` `kFf3NoiseKeys[octave * 12 + pitchClass]`: a noise note byte is `< 0xC0`, so
  `pitchClass <= 11`; with `octave <= 5` the maximum index is 71, exactly the array's last entry.
- `nes_ff1.cpp:219/246` `kFf1TempoLengths[tempoTable * 16 + code]`: `$F9-$FE` give tables 0..5, matching
  `kFf1TempoTableCount`.
- `AkaoBank::find` pass-2 relocation to `0x80000`: `chip::spu::Ram` is 1 MiB
  (`spu_voice.h:60`), so the write is inside the buffer. The "512 KB" wording in `akao_bank.cpp:305-306`
  is stale, not a bug.
- `akao_snes_v3_convert.cpp` `pendingSlides`: both end-of-track paths flush (`:1385`, `:1972`), and a
  flushed slide's tick can never be behind the stream cursor, so the re-grid never has to move it.
- `song_edit.cpp` `Shift` application in `exportSong`: `Shift::at` is recorded in current coordinates and
  the byte vectors are shifted in the same edit order, so sequential application is consistent.
- `player.cpp:2003` `bank_->articulations[programOfTrack_]`: `resolveProgram` is bounded by
  `articulationCount()` on every reachable path; the `uint8_t` narrowing is CORE-17's note, not an OOB.

## Optimizations

1. **CORE-11** is the largest compile-time win: move the FF5 generated tables out of the public header.
   Same treatment for `ff5_slot_map_generated.h` in `ui/shell.cpp` (it includes it directly, `:38`).
2. `akao_seq.cpp:181` allocates `std::vector<bool> visited(len)` per track, and `measureCoverage`
   allocates three more `len`-sized vectors per call. For the 90-song census this is repeated allocation
   of the same sizes; a caller-provided scratch buffer would remove it. Measure first — this is not the
   audio path.
3. `snes_brr_bank.cpp` builds a `std::map` of every candidate offset and then scans it once per region
   (`recordsInRegion`, `:51-65`) on top of CORE-08. A single sorted vector plus one linear pass would be
   smaller and faster.
4. `player.cpp` `resolveProgram` is called per Program cue and per note (drum path); it is a modulo or a
   map lookup, so cheap — but `previewInstruments()` returns a function-local static built under a guard
   on every call. Hoisting the pointer into the Player would remove a thread-safe-static check from the
   note-on path.
5. `akao_encode.cpp:718-722` still computes and counts `needsResample`/`coarsenedRuns` although the
   resample was removed; the whole second half of `regridTrackToWritableTicks`'s pass-2 body (from the
   `windowEnd` calculation at `:680` to `:723`) now only advances an index. It can be deleted, with the
   report field either removed or set where the condition is first known.
6. `song_edit.cpp` `complete transposeAll`/`insertNote` re-scan `events` with `octaveAt` (`:922-935`),
   which is O(n) per inserted note. Building the octave state once per track during `insertNote`'s
   caller would make a multi-note paste linear instead of quadratic.

## Tested vs untested (from `tests/` names)

Strong coverage exists exactly where the historical defects were: `psf_robustness`, `playback_window`,
`gate_mcp_transport`, the `spu_*` chip suite, `ff5_*`/`ff6_*`/`nes_*` import suites, `undo`/`edit_undo`,
`loop_regions`, `modulation`, `volume_lane`, `mute_solo`, `vibrato_*`. Each finding above that touches
those areas is therefore a *survivor* of the current suite, not an untested corner.

Areas with no test that would have caught the findings here:

- `core/src/emu/` has no test at all — only `tools/psfinfo --emu` exercises `Machine`, which is why
  CORE-01 has lived.
- `exportSong`'s failure paths are untested: no test drives `shiftFrom`'s size-overflow return (CORE-03),
  and no test round-trips a *loop-region move* through encode/decode (CORE-02). `tests/loop_regions.cpp`
  checks the model only.
- No test includes `Track::loopPoint` in an edit-then-play scenario (CORE-04); `tests/exit`-style loop
  tests build the loop before editing.
- `render()` is exercised in small chunks by the device-path tests; CORE-05 needs a single call larger
  than the loop, which `renderPcm` does but only `tests/volume_lane.cpp` calls, with 0.8 s and no loop.
- `measureCoverage` is pinned by `gate_decoder_coverage` on real songs; a *crafted* short sequence whose
  conditional target sits at the last byte is not in the suite (CORE-07).
- No test constructs a two-member `_lib` chain with hostile `textVma` or `..` in `_lib` (CORE-06,
  CORE-10); `psf_robustness` covers header/CRC/size corruption of single files.
