# 64. FF8 AKAO driver — the code map

This is the code-level reference for the FF8 sound driver as it exists in the PSF image:
`FF8PSF\ff8.psflib` (decompressed payload = base PS-X EXE, text VMA `0x80010000`, text size
`0x190800`, entry PC `0x80011534`) plus one song overlay per PSF (text VMA `0x80100000`, text size
`0x70800`).

It is the companion to:

* `docs/62-ff8-bank-and-sample-format.md` — the data/bank side (instrument sets, regions,
  articulations, sample collections).
* `docs/10-akao-driver.md` — the FF7 AKAO reference this project already implements.
* `docs/61-ff8-akao-driver-reference.md` — the Lead's synthesis.

**Confidence tags used throughout.** `[MEASURED]` = read out of the running driver (PC trace,
register/argument trace, or emulator trace) — an execution fact. `[READ-FROM-DATA]` = read out of a
table or immediate in the image at a named address. `[READ-FROM-CODE]` = a direct disassembly reading
of a named function. `[INFERRED]` = a consistent interpretation with evidence but not proven.
`[UNVERIFIED]` = a hypothesis the code map does not settle. Section 11 lists the open items.

All addresses are PSX virtual addresses in the **base image** unless prefixed `0x801`-something.
The mapping between VMA and file offset in the decompressed payload is
`file_offset = vma - 0x80010000 + 0x800`; for an overlay it is
`file_offset = vma - 0x80100000 + 0x800`.

---

## 1. Method and tooling

Everything in this document was produced either by static disassembly of the two images or by
instrumenting the reference emulator. All scripts are in `scratch\ff8\driver\` and are re-runnable.

### 1.1 Static tooling

| script | what it does |
|---|---|
| `scan_layout.py` | decompresses both `ff8.psflib` and `FF7PSF\Final Fantasy 7.psflib`, prints PS-X EXE headers, AKAO signatures, pointer-table runs and 64 KB page classification |
| `xrefs3.py` | whole-text disassembly with per-register constant propagation inside basic blocks; emits `xrefs3.out` (jal target table, global references, SPU-register references) |
| `hwrefs.py` | hardware/interrupt register references (`0x1F8010xx`, `0x1F8011xx`, `0x1F801Cxx-0x1F801Exx`) |
| `scan_disp.py` | scans for all loads/stores at a given struct displacement (used to find every write to `track+0xF4`) |
| `ff8re.py` / `mdis.py` | focused VMA-range disassembler (byte + mnemonic + operands) |
| `dump_tables.py` | dumps the sequencer tables: command handler table, `0xFE` sub-opcode table, command-length table, note-duration table, pitch table |
| `extract_handlers.py` | extracts the body of every command/`0xFE` handler into `handlers_all.txt` |
| `handler_summary.py` | LFO pointer-table dump + per-handler store summary |
| `lfo_compare.py` | compares the FF8 LFO shape tables with this project's `core/include/akseq/play/lfo_forms.h` (the published FF7 `LFO_FORMS[]`) |
| `ff7_compare.py`, `ff7_fingerprint.py` | FF7 psflib extraction, table/byte-pattern comparison (section 9) |
| `verify_overlay.py` | dumps the overlay header, sequence header, instrument set and sample-collection headers |
| `dis_handlers.txt`, `dis_exec.txt`, `dis_tick.txt`, `dis_voicelayer.txt`, `dis_api.txt` | full disassembly text of the sequencer / tick / voice layer / sound API regions |

The image is disassembled with Capstone 5 (`CS_ARCH_MIPS`, `CS_MODE_MIPS32 + CS_MODE_LITTLE_ENDIAN`);
the Python install is the one from `load_workspace_dependencies`, with `sys.path.insert(0,
scratch\ff8\pylibs)`.

### 1.2 Dynamic tooling — a PC/argument/store tracer for the driver

Static reading cannot settle which of the many candidate functions is the per-tick sequencer, nor
which array a pointer argument belongs to. The PSF-SPU-Player reference emulator was therefore
instrumented **in its own checkout** (`C:\AI_Work\PSF-SPU-Player`, writable; 8Cetra is untouched):

1. `source/third_party/psf2_core/upstream/audacious-plugins-master/src/psf/psx.cc` — a nullable
   diagnostics hook was added to `mips_execute()`:

   ```c
   void (*psx_pc_hook)(uint32_t pc, uint32_t op, const uint32_t *regs) = 0;
   ...
   mipscpu.op = cpu_readop32( mipscpu.pc );
   if (psx_pc_hook != 0)
       psx_pc_hook(mipscpu.pc, mipscpu.op, mipscpu.r);
   ```

   It is `NULL` in normal builds, so the player and `psf_spu_trace.exe` are behaviourally unchanged.

2. `source/app/ff8_pc_trace.c` (new tool, new CMake target `ff8_pc_trace`) links the same
   `psf2_provider_imported` core and runs it headlessly with three modes:

   * **PC mode** — records the executed-PC stream as run-length pairs `(pc, count)` in a binary file,
     with `(0xFFFFFFFF, samplePos)` records every 60 Hz frame; PCs outside
     `[0x80010000,0x800B0000)` collapse to `0xFFFFFFFE` so the idle spin compresses to nothing.
   * **args mode** — given a list of function-entry addresses, logs
     `pc a0 a1 a2 a3 ra` on every entry (this is how the array bases, voice indices and callback
     provenance in this document were established).
   * **store mode** — given `base:stride:low:high`, logs every `sw/sh/sb` whose effective address
     lands in `[base+low, base+high)` at that stride (this is how every writer of `track+0xF4`, the
     voice table and the register cache was enumerated).

   Build (the msys64 mingw32 DLLs must be on PATH or `cc1.exe` dies with `0xC0000135`):

   ```powershell
   $env:PATH = 'C:\msys64\mingw32\bin;' + $env:PATH
   cd C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release
   & C:\msys64\mingw32\bin\ninja.exe ff8_pc_trace
   ```

   Run (from the 8Cetra workspace root, so `ff8.psflib` resolves beside the song):

   ```powershell
   $T = 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\ff8_pc_trace.exe'
   # PC trace
   & $T 'FF8PSF\102 Balamb Garden.psf' scratch\ff8\driver\traces\pc-102-3s.bin 3.0
   # argument trace
   Set-Content scratch\ff8\driver\watch.txt "800151C4`n8001AA28`n8001BAA8"
   & $T 'FF8PSF\102 Balamb Garden.psf' - 3.0 scratch\ff8\driver\watch.txt scratch\ff8\driver\args.txt
   # store trace on the 32-track array, fields 0xF0..0x10F
   Set-Content scratch\ff8\driver\store.txt '80070D60:110:F0:110'
   & $T 'FF8PSF\102 Balamb Garden.psf' - 3.0 scratch\ff8\driver\store.txt scratch\ff8\driver\stores.txt
   ```

3. Analysis scripts: `pc_analyze.py` (per-frame PC paths, hot PCs), `pc_calls.py` (call-edge
   extraction), `pc_tree.py` (precise `jal`/`jalr` call trees per frame).

The instrumented checkout is a separate directory from 8Cetra; no 8Cetra source was modified.

### 1.3 What the trace already proved before any code was read

12 s of `102 Balamb Garden` with the player's own core (`tools\psf_trace.ps1`) reports
`akaoDetected=1, akaoDriverType=2` (= `AKAO_LATE`), 13 simultaneous voices and 37 key-ons. The PC
trace shows why: the PSF driver's main thread **parks in a two-instruction self-branch at
`0x800B0194`**, and every musical action happens in an interrupt callback. The driver is not polled;
it is interrupt-driven.

---

## 2. Boot and driver lifecycle

### 2.1 What the PSF container actually loads

The PSF1 loader is generic (`source/third_party/psf2_core/upstream/audacious-plugins-master/src/psf/eng_psf.cc`, `psf_start`):

* the lib (`ff8.psflib`) is decoded and its text copied into PSX RAM at its own text VMA;
* the song file is decoded and its text copied into RAM **over** the library (`memcpy(&psx_ram[offset/4], file + 2048, plength)`);
* **PC, GP and SP are taken from the library's PS-X EXE header** (main file first, then overwritten
  by the lib if a `_lib` tag exists), so execution starts at the base image's `0x80011534`;
* the SPU is initialised by the emulator and the program is left to run.

**Consequence:** the FF8 "PSF" is a real FF8 executable (US `SLUS_008.92`, with `CdInit` and menu
overlay names in its strings) that has been patched so that it does not boot the game, but instead
initialises the sound library and parks. The song overlay is *data* at `0x80100000`; the base image's
appended stub knows the overlay addresses as constants.

### 2.2 The boot path, traced end to end `[MEASURED]` + `[READ-FROM-CODE]`

```
0x80011534  C runtime (PSY-Q libetc crt0):
              clears BSS 0x8005F0F0 .. 0x8008E958 (loop at 0x80011544..0x80011554)
              SP = 0x80200000, GP = 0x8005EC24, saves RA at 0x8005F0F0, FP = SP
0x800115C0  jal 0x80047184          ; a PSY-Q A0 syscall thunk (jr $t2, $t2 = 0xA0, $t1 = 0x39);
                                    ; patched by the PSF ripper so that it returns
0x800115D4  jal 0x800B0038          ; the appended PSF bootstrap  <- the hook that makes the PSF play
0x800115DC  break 0, 1              ; never reached
```

The appended region at VMA `0x800B0000` is the PSF patch itself. Its content is unmistakable:

```
0x800B0000  "dummy"
0x800B0008  "FF8PATCH.EXE"
0x800B0018  "Final Fantasy 8 psf driver v1.0"
0x800B0038  bootstrap A: sums u32 over 0x800B0000..0x800B8000, calls 0x800B0088, returns sum+ret
0x800B0088  bootstrap B (the actual driver start):
              jal 0x800471D4(2)         ; PSY-Q A0 thunk
              jal 0x80042938            ; game/library init
              jal 0x80042844
              jal 0x8003DE24            ; library init
              jal 0x80012CC8            ; <-- sound library init (see 2.3)
              jal 0x80013A5C(0x800C0000, 1)              ; load shared sample collection id 0
              jal 0x80013A5C(0x800D0000, 1)              ; load shared sample collection id 5
              a0 = 0x80100000 + *(u32*)0x8010000C
              jal 0x80013A5C(a0, 1)                      ; load this song's sample collection
              a0 = 0x80100000 + *(u32*)0x80100004
              jal 0x80012EAC(a0)                         ; start sequence
              jal 0x800B0194                             ; exit to the idle spin
0x800B0144  "PSF_DRIVER_INFO:" descriptor block: stub base 0x800B0000, entry 0x800B0038,
              version string, checksum 0x10579AF0, overlay base 0x80100000, ...
0x800B0194  idle: "b 0x800B0194" (2 instructions, 60 Hz forever)   [MEASURED: hot PC]
```

The descriptor word at `0x800B0174` is `0x80100000` — the overlay base is a **constant in the
patched image**, which is why a song overlay simply being present in RAM is enough for a PSF to play.

### 2.3 Overlay header, sequence start, bank load

The overlay's first 5 dwords are the song header `[READ-FROM-DATA]` (verified for `102` in
`verify_overlay.py`, and consistent with every other fixture via `probe1.py`):

```
0x80100000  u32 = 2            overlays/format marker (observed 2 in every song)
0x80100004  u32 = 0x14         relative offset from overlay base -> AKAO sequence
0x80100008  u32 = 0xB90        sequence size (matches the sequence header's +6)
0x8010000C  u32 = 0xBA8        relative offset -> this song's AKAO sample collection
0x80100010  u32 = 0x3FB40      sample collection size
0x80100014  "AKAO"             sequence (VERSION_3_1 layout)
```

Sequence header, `102` (`[READ-FROM-DATA]`):

```
+0x00 "AKAO"     +0x04 u16 id = 27        +0x06 u16 size = 0xB90 (+0x08 u16 reverb type = 4)
+0x0C u16 0      +0x14 u16 sample-set id = 29
+0x20 u32 track bitmask = 0x03FFFFFF (26 tracks)
+0x30 u32 instrument-set relative pointer = 0xA10 -> 0x80100A54
+0x34 u32 drum-set relative pointer = 0 (song has none)
+0x40 26 x u16 track pointers, relative to their own slot (VERSION_3_0+ rule, no +2)
```

`0x80012EAC` is the "play sequence" entry of the sound library `[READ-FROM-CODE]`:

```
0x80012EAC  sw a0, 0x80075058     ; the sound-command argument slot
            jal 0x8001A1E8(0x10)  ; command 0x10 = "start sequence" (see 2.4)
```

The bank loader `[READ-FROM-CODE]`:

```
0x80013A5C(collection, wait)
   loop: jal 0x80014860(collection, wait) until it stops returning 1
0x80014860(collection, wait)
   jal 0x80014740(collection)          ; magic check
   if bad -> return -1
   jal 0x800148B0(collection, wait, *(u32*)(collection+0x10) /* SPU dest */,
                                   *(u32*)(collection+0x18) /* first art id */)
0x80014740(collection):  return *(u32*)collection + 0xB0BEB4BF   ; 0 iff the magic is "AKAO"
                                                               ; (0x4F414B41 + 0xB0BEB4BF = 0x1_0000_0000)
```

The sample-collection headers in the fixture `[READ-FROM-DATA]`:

| collection | address | id | SPU dest `+0x10` | section size `+0x14` | first art `+0x18` | art count `+0x1C` |
|---|---|---|---|---|---|---|
| base image | `0x800C0000` | 0 | `0x3100` | `0x6F80` | 0 | 256 |
| base image | `0x800D0000` | 5 | `0xB000` | `0x1FF40` | 32 | 32 |
| song overlay | `0x80100BA8` | 29 | `0x2B000` | `0x3F700` | 64 | 64 |

This is exactly the three-loader sequence in the stub, in order. The articulation records are the
`0x40`-byte header followed by `count` 16-byte records; the loader uploads ADPCM to
`SPU dest + art+0x10`, then copies the records into the RAM articulation table at
**`0x80073E68`** with 16 bytes per art id (`0x800146F0` adds the SPU destination to art+0/+4).
See `docs/62` for the record fields; the code-level consumers are in section 3.5.

### 2.4 The sound library command dispatcher (game-facing API)

The sound library exposes a small API that queues a command number in `a0` and arguments through a
global slot at `0x80075058`. The dispatcher is `0x8001A1E8` `[READ-FROM-CODE]`:

```
0x8001A1E8(command):
    call PSY-Q thunk 0x80047254 (critical section enter)
    command &= 0xFF
    command 0x10 / 0x11 / 0x12 / 0x14 / 0x19 / 0x1A / 0x98 / 0x99 / 0xD8 / 0xD9 / 0xDA:
        validate *(u32*)0x80075058 via 0x80014740 (AKAO magic) then store it into a command context
        at 0x80074E68 (sequence pointer, sequence id at +4 of the sequence)
    ...
    call PSY-Q thunk 0x80047254 again (exit)
```

`0x80012EAC` is command `0x10` with the sequence pointer; `0x80012ED4` is `0x11` (the other sequence
control call used by the game). The command context `0x80074E68` is what the game-facing API and the
"alternate/SE player" bookkeeping use; it is separate from the BGM player struct (section 3.1).

### 2.5 The runtime is interrupt-driven `[MEASURED]`

With the main thread parked at `0x800B0194`, a PC trace shows the following **per frame** (60 Hz
markers from the trace):

```
frame entry PC = 0x80042A40     (game library VSync/interrupt handler chain)
   -> ... -> 0x80042C58        (BIOS call in the handler)
   -> 0x8001AD90               (the sound library's per-frame callback; entered with RA=0x80001000,
                                i.e. dispatched by the HLE BIOS as a registered callback)
   0x8001AD90:
      jal 0x80047460                              ; BIOS timestamp/counter call (a0 = 0xF2000002)
      v0 = 0x80042634()                           ; frame counter (game library)
      delta = v0 - *(u32*)0x80072F60; *(u32*)0x80072F60 = v0
      ticks = f(delta, *(u32*)0x80072F68)         ; see section 7
      do {
          0x80016A7C()                            ; BGM voice sync (state sampling)
          0x800164D8()                            ; alternate/SE player voice sync
          0x8001AA28(0x80070D60, 0)               ; BGM sequence tick
          if (*(u32*)0x80073CA8) {                ; alternate/SE player active
              *(u32*)0x80074F08 = *(u32*)0x80073C34;
              0x8001AA28(*(u32*)0x80073C34, 1);
              *(u32*)0x80074F08 = 0x80073D70;
          }
          0x80016A1C(...)                         ; track-mask -> voice-mask translation
      } while (--ticks);
      0x8001A674()                                ; end-of-note/voice bookkeeping
      jal 0x80047460                              ; BIOS timestamp again; driver measures its own
                                                  ; execution time into 0x800516A0 (4-word ring
                                                  ; 0x800516A8..0x800516B4)
```

Measured tick counts: `0x8001AA28` is called **733 times in 180 frames for `102 Balamb Garden`**
(~4.07 music ticks per frame). The same function is called with `a0 = 0x80070D60` (the BGM track
array) `[MEASURED: args trace]`.

So the timing chain is:

```
SPU/counter frame (60 Hz interrupt)
  -> 0x8001AD90 called once per frame
     -> deltas from a counter decide how many music ticks elapsed
        -> each tick runs the 32-track event executor once per active track
           -> each track decrements its two length counters and advances its LFO/automation state
              -> SPU register writes are flushed from a per-track register cache
```

The "driver idle loop" question from the FF7 document does not arise in FF8: the FF8 base image's
`0x800B0194` self-branch is the PSF patch's parking place, and the driver keeps running from the
interrupt callback. The FF8 driver's *own* idle semantics are therefore not observable here — the
game never runs, only the patched stub and the interrupt callback.

### 2.6 Which interrupt drives it `[MEASURED]` + `[READ-FROM-CODE]`

The PC trace's 60 Hz markers line up with the **game library's VSync handler chain**, whose entry is
`0x80042A40` (that address is the first executed PC of every traced frame after the idle spin is
interrupted). `0x80042A40` calls `0x80042AB0` (the frame-service body) and the BIOS returns into the
handler; the sound library's part is the registered callback **`0x8001AD60`**, entered with
`RA = 0x80001000` -- the HLE BIOS's "call this handler" convention, which is how PSX VBlank/root-
counter callbacks are dispatched (`psx_hw.cc`'s `psx_bios_exception` sets PC to the registered
function pointer). The driver then derives its own clock from the library counter
**`0x80042634(-1)`** (`0x8006C454/0x8006C458/0x8006C45C`), and converts the frame delta into
0..4 sub-ticks as in 7.1. The handler fires **once per video frame**; the 240 Hz sub-tick rate is
generated *inside* the driver (`delta << 2`), not by a timer interrupt. `[MEASURED: entry PC,
callback RA, once-per-frame rate]` The VBlank-vs-root-counter identity of the library's handler is
not visible from the driver side; only its once-per-frame period is measured.

---

## 3. Data structures

All structures below live in the base image's BSS. The base image BSS is cleared by the C runtime
(`0x8005F0F0..0x8008E958`) and then initialised by the driver's init function (`0x80014C30` ->
`0x80014B14`-area) at boot.

### 3.1 Player / sequence state — `0x80073D70`, pointer at `0x80074F08`

One per sequence player. `0x80074F08` holds the *current* player pointer; the alternate player is
`0x80073CA8`, and its track array pointer is stored at `0x80073C34` (`[READ-FROM-CODE]`: the tick
swaps `0x80074F08` to `*(u32*)0x80073C34` while ticking the alternate array). The player struct is
initialised at `0x8001497C`-`0x80014C28` and written by the command handlers.

| offset | type | meaning | evidence |
|---|---|---|---|
| `+0x00` | u32 | player status flags. Bits observed: `0x1` = "no voice available / note dropped", `0x2` = "steal attempt needed", `0x4` = SE-player marker | `0x80015FE0` allocator sets `\|2` before stealing and `\|1` on failure; `0x8001AA28` reads bit 2 of `0x80072F4` separately |
| `+0x04` | u32 | **active track bitmask** (the tick iterates the set bits) | `0x8001AA28` `lw s3,4(player)`; loop over `s3 & s1` |
| `+0x08` | u32 | secondary track mask (A0 End ANDs the ending track out) | `0x8001C2C8` |
| `+0x0C` | u32 | track mask ANDed with `+0x04` to produce "tracks that own a voice" for the ageing pass | `0x80016344`: `v1 = player->4 & player->0xC` |
| `+0x10` | u32 | **tracks that own a hardware voice** (allocator reads it; note path sets the bit) | `0x8001BE90` ORs the track bit; `0x80015FE0` reads it |
| `+0x14` | u32 | key-off/release-pending mask (a rest clears the track's bit) | `0x8001BD54` ANDs out |
| `+0x18` | u32 | "track needs release / ended" mask | `0x8001AB60`, `0x8001C2C8` |
| `+0x1C` | u32 | noise/pitch-mod delayed-toggle mask (bits XORed by the delay countdowns) | `0x80015310`, `0x800152F4` |
| `+0x20` | u32 | **tempo**, 16.16 fixed point: the *whole* tempo is in the high half (`+0x22` as u16) | `FE00` handler `0x8001C39C` writes `((b1<<8)\|b0)<<16`; tick reads `lhu +0x22` |
| `+0x24` | u32 | tempo-fade step per tick | `FE01` `0x8001C3E8`; tick adds it at `0x8001ABE4` |
| `+0x28` | u32 | **tick accumulator** (low 16 bits = fraction; add step every frame; a carry = one music tick) | `0x8001AA28` |
| `+0x38` | u32 | per-pitch-class transposition table pointer, set by `FE 1C` to `0x80051824 + operand` | `0x8001DEE0`; consumed at `0x8001BE48` |
| `+0x3C` | u32 | noise on/off toggle mask used by the noise-delay countdown | `0x800152FC`, `0x80015304` |
| `+0x40` | u32 | **reverb-on track mask** (`C2` ORs, `C3` ANDs out) | `0x8001D424` / `0x8001D484` |
| `+0x44` | u32 | **pitch-mod-on track mask** (`C6` ORs, `C7` ANDs out) | `0x8001D348` / `0x8001D3BC` |
| `+0x48` | u32 | volume-fade accumulator, `+0x4C` = step | `0x8001ABD8` |
| `+0x5A` | s16 | volume-fade remaining ticks | `0x8001ABC8` |
| `+0x5C` | s16 | tempo-fade remaining ticks | `0x8001AB9C`; `FE00` clears it |
| `+0x5E` | u16 | current sequence id (sequence header `+4`) | `0x8001A2D4` compares `player->0x5E` with `seq->+4` |
| `+0x60` | u16 | conditional-jump condition value compared by `FE 07` | `0x8001B348` (scanner) |
| `+0x62` | u16 | SPU noise clock (`AC` writes; `&0x3F`) | `0x8001D508` |
| `+0x68` | u16 | measure length in ticks (`FE 15`/`FE 16`), `+0x6A` = running measure counter | `0x8001AC04` |

Unknown/not proven: `+0x30`, `+0x34`, `+0x50`, `+0x54`, `+0x58`, `+0x64`, `+0x6C`. `+0x28` is the
only value the provider's AKAO monitor can observe from outside; its own tempo reading
(18569 = `0x4889`) is the monitor's scan result, not a validated driver field, so do not use it as
the tempo.

### 3.2 Track struct — `0x80070D60 + trackIndex * 0x110`, 32 slots

This array is the BGM sequence player's per-track state **and** its per-track SPU register cache.
`0x8001AA28(a0 = 0x80070D60)` iterates it for each set bit of `player->0x04`; the executor receives
`a0 = 0x80070D60 + i*0x110`, `a1 = 1<<i`. `[MEASURED: args trace]` The alternate player has its own
array at the pointer in `0x80073C34` (base `0x80072F70` per the init loop at `0x80014B54`, 12 voices
initialised there).

Layout, with every field this code map can prove:

| offset | type | field | evidence |
|---|---|---|---|
| `+0x00` | u32 | **event stream pointer** (read/advanced by the executor; saved/restored by loop commands) | `0x8001BAA8`, `0x8001D7EC` |
| `+0x04..+0x10` | u32[4] | **loop-start stream-pointer stack** (4 layers) | `C8` `0x8001D7EC`: `track->4 + layer*4 = stream` |
| `+0x14` | u32 | **instrument region pointer** (points at an 8-byte key-range record; see 3.5) | `0x8001B42C`: `lw s0,0x14(track)` |
| `+0x18` | u32 | vibrato LFO table pointer (advanced 2 bytes per LFO step) | `B4` sets it; `0x80015668` advances it |
| `+0x1C` | u32 | tremolo LFO table pointer | `B8` sets; `0x8001575C` |
| `+0x20` | u32 | pan-LFO table pointer | `BC` sets; `0x80015820`+ |
| `+0x28` | u32 | **current pitch** (used by the vibrato depth formula and `D8` tuning) | `0x8001CF24`, `0x8001CD5C` |
| `+0x2C` | u32 | pitch-slide accumulator (add `+0x4C` per tick; high-half change sets dirty `0x10`) | `0x80015618` |
| `+0x30` | u32 | **track flags** — see table below | many |
| `+0x44` | u32 | expression accumulator, high half (`+0x46`) read as the current expression | `A8`/`A9`, `0x80015520` |
| `+0x48` | u32 | expression-fade step | `A9` `0x8001C738` |
| `+0x4C` | u32 | pitch-slide step (signed, computed at note start) | `0x8001C170` |
| `+0x50` | u32 | tuning-adjusted pitch / pitch-calc output block | `0x8001BF64`: `a3 = track+0x50`; `D8` writes `+0x50` |
| `+0x58`, `+0x5C` | u32 | saved accumulator/step pair copied to `+0x44`/`+0x48` when an expression fade is (re)started | `0x8001BEC0..0x8001BED4` |
| `+0x60` | u16 | **voice owned/active flag**: 0 = no note sounding; nonzero = a note is sounding | `0x8001BCE4`, `0x8001BF90`, `0x8001BD30` |
| `+0x62` | u16 | **current event length in ticks** — decremented each tick; at 0 the executor is run | `0x8001AB14` |
| `+0x64` | u16 | **sounding length in ticks** — decremented each tick; at 0 the voice is keyed off | `0x8001AB24` |
| `+0x66` | u16 | **articulation id** of the current note (index into `0x80073E68`) | `0x8001B510` |
| `+0x6E` | u16 | event counter (increments for every executed event) | `0x8001BBC0` |
| `+0x70..+0x76` | u16[4] | loop iteration counters | `C8`/`C9`/`CA` |
| `+0x78..+0x7E` | u16[4] | saved event counters per loop layer | `C8` stores `track->0x6E`; `CA` restores it |
| `+0x80` | u16 | **volume** (`A3` stores `operand<<8`) | `0x8001C65C` |
| `+0x82` | u16 | volume-fade remaining ticks | `0x80015254` |
| `+0x86` | u16 | expression-fade remaining ticks | `0x800151C8` |
| `+0x88` | u16 | expression-fade length (copied to `+0x86` at note start) | `0x8001BEB0` |
| `+0x8C` | u16 | **pan** (stored `<<8`; `AA` writes `((operand+0x40)&0xFF)<<8`) | `0x8001C968` |
| `+0x8E` | u16 | pan-fade remaining ticks | `0x80015218` |
| `+0x90` | u16 | pitch-slide remaining ticks | `0x80015618` |
| `+0x92` | u16 | **octave** (0..15; `A5` absolute, `A6`/`A7` increment/decrement mod 16) | `0x8001CA28/44/5C` |
| `+0x94` | u16 | pitch-slide length (`A4` operand 1; 0 = 0x100); copied to `+0x90` at note start | `0x8001CCC8`, `0x8001C128` |
| `+0x96` | u16 | key at note start (portamento source) | `0x8001BEF0`-block |
| `+0x98` | u16 | **portamento rate** (`DA` operand; 0 = 0x100; `DB` clears) | `0x8001CD10`/`0x8001CD48` |
| `+0x9A` | u16 | **effect flags**: bit0 = slur (CC sets the whole field to 1); bit1 = "join pending" (set at end of a slurred note from bit0); bit2 = legato-cut suppression bit (tested with bit0 as `& 5`, never set by any reachable FF8 command) | `0x8001D4E4`, `0x8001C0BC`, `0x8001BC4C`, `0x8001B23C` |
| `+0x9E` | u16 | vibrato delay countdown (blocked while nonzero) | `0x8001CE30` |
| `+0xA0` | u16 | vibrato delay reload value | `0x8001CEF8` |
| `+0xA2` | u16 | vibrato **rate** = ticks per LFO sample (0 => 0x100) | `0x8001CE84` |
| `+0xA4` | u16 | vibrato step counter (reloads from `+0xA2`) | `0x800156A8` |
| `+0xA6` | u16 | vibrato **shape** index (0..15 into the LFO pointer table) | `0x8001CEA8` |
| `+0xA8` | u16 | vibrato **depth in pitch units** (computed from `+0xAA`) | `0x8001CEB4..0x8001CED4` |
| `+0xAA` | u16 | vibrato depth raw: bits `0x7F00` = depth, bit `0x8000` = depth mode | `B4`/`B5` |
| `+0xAC` | u16 | vibrato depth-fade remaining (`DD`) | `0x8001CFC4` |
| `+0xAE` | s16 | vibrato depth-fade step (`DD` computes `(target-depth)/length`) | `0x8001CFD4` |
| `+0xB2` | u16 | tremolo delay | `B8` |
| `+0xB4` | u16 | tremolo delay reload | `0x8001D0A0` |
| `+0xB6` | u16 | tremolo rate (0 => 0x100) | `0x8001D060` |
| `+0xB8` | u16 | tremolo step counter | `0x8001576C` |
| `+0xBA` | u16 | tremolo shape | `0x8001D078` |
| `+0xBC` | u16 | tremolo depth (`(operand & 0x7F) << 8`) | `B9` `0x8001D0AC` |
| `+0xBE` | u16 | tremolo depth-fade remaining (`DE`) | `0x8001D12C` |
| `+0xC0` | s16 | tremolo depth-fade step | `0x8001D13C` |
| `+0xC4` | u16 | pan-LFO rate (0 => 0x100) | `0x8001D18C` |
| `+0xC6` | u16 | pan-LFO on flag | `0x8001D1C4` |
| `+0xC8` | u16 | pan-LFO shape | `0x8001D1A4` |
| `+0xCA` | u16 | pan-LFO depth (`operand << 7`) | `BD` `0x8001D1E4` |
| `+0xCC` | u16 | pan-LFO depth-fade remaining (`DF`) | `0x8001D248` |
| `+0xCE` | s16 | pan-LFO depth-fade step | `0x8001D258` |
| `+0xD0` | u16 | noise-off delay countdown (`CE` sets operand+1, 0 => 0x101) | `0x8001DB7C`, `0x800152C8` |
| `+0xD2` | u16 | pitch-mod-off delay countdown (`D2`) | `0x8001DBF0`, `0x8001533C` |
| `+0xD4` | u16 | loop layer index (0..3) | `0x8001D7EC` |
| `+0xD6` | u16 | current event length saved at note start | `0x8001BD20` |
| `+0xD8` | s16 | **fixed duration**: `DC` sets `clamp(operand + track+0xD6, 1, 0xFF)`; at note start overrides `+0x62`/`+0x64` | `0x8001DA34`, `0x8001BC14` |
| `+0xDA` | s16 | volume-fade step (added to `+0x80` while `+0x82` counts down); also passed to `0x80014FFC` when a voice is first programmed | `0x80015270`, `0x800161CC` |
| `+0xDC`, `+0xDE` | u16 | cleared when the track bit is set in the global mask `0x8007507C` | `0x80016080..0x80016084` |
| `+0xE2` | s16 | pan-fade step (added to `+0x8C` while `+0x8E` counts down) | `0x80015224` |
| `+0xE4` | s16 | **transpose** in semitones (note path adds it to the key unless portamento is active) | `0x8001BF54`, `0x8001BDA4` |
| `+0xE6` | s16 | **tuning** (signed 8-bit operand stored sign-extended; passed to the pitch calculator) | `D8`/`D9`, `0x8001BF74` |
| `+0xE8` | s16 | current key / pitch base for the sounding note | `0x8001BF58`, `0x8001C110` |
| `+0xEA` | s16 | pitch-slide delta (`A4` operand 2, signed) | `0x8001CD00` |
| `+0xEC` | s16 | portamento target delta | `0x8001BF18` |
| `+0xEE` | s16 | **vibrato pitch offset** applied to the SPU pitch (dirty `0x10`) | `0x8001547C..0x80015498` |
| `+0xF0` | s16 | **tremolo volume offset** (dirty `0x03`) | `0x80015554..0x80015570` |
| `+0xF2` | s16 | **pan-LFO offset** (dirty `0x03`) | `0x800155F4..0x80015610` |
| `+0xF4` | u32 | **assigned hardware voice index** (0..23) or **24 = none** | see section 5 |
| `+0xF8` | u32 | **dirty flags for the SPU register cache** (see 3.4) | |
| `+0xFC` | u32 | sample start SPU address (art+0 + collection dest) | `0x8001B52C` |
| `+0x100` | u32 | sample loop SPU address (art+4 + dest) | `0x8001B538` |
| `+0x104` | u16 | SPU pitch value | `0x800150A8` +0x10 |
| `+0x106` | u16 | SPU ADSR1 | `0x8001B564..0x8001B584` |
| `+0x108` | u16 | SPU ADSR2 | `0x8001B5A8..0x8001B624` |
| `+0x10A` | u16 | region volume byte (instrument region byte 7) | `0x8001B674` |
| `+0x10C` | s16 | voice volume left | `0x800150A8` +0x18 |
| `+0x10E` | s16 | voice volume right | `0x800150A8` +0x1A |

**Track flags `+0x30`** `[READ-FROM-CODE]`:

| bit | set by | meaning |
|---|---|---|
| `0x0001` | `B4` vibrato | vibrato enabled |
| `0x0002` | `B8` tremolo | tremolo enabled |
| `0x0004` | `BC` pan LFO | pan LFO enabled |
| `0x0008` | (program/instrument setup) | **drum track**: note path calls `0x8001B820` instead of `0x8001B42C` |
| `0x0010` | `D4` / cleared `D5` | pitch side chain on |
| `0x0020` | `D6` / cleared `D7` | pitch-to-volume side chain on |
| `0x0040` | (not seen set by an opcode) | suppress the -2 note cut (tested at `0x8001BCFC`) |
| `0x0100` | (program change path) | keep current ADSR1 attack-rate byte instead of taking the region's |
| `0x0800` | (program change path) | keep current ADSR2 sustain bits |
| `0x1000` | (program change path) | keep current ADSR2 release-rate bits |
| `0x10000` | `E0` | "E0" latch (purpose unknown) |
| `0x200000` | (not seen set by an opcode) | `CA` fallback: when set, `CA` ends the track instead of repeating (`0x8001BB74`) |

### 3.3 Voice table — `0x80073CB0`, 24 entries x 8 bytes

`[READ-FROM-CODE]` + `[MEASURED: store trace]`

| offset | type | meaning |
|---|---|---|
| `+0` | u32 | free/occupied bookkeeping word (BSS-cleared; also touched by the library init `0x8003E4C4`-family) |
| `+4` | s16 | **priority / audibility state** (see 5.4) |
| `+6` | s16 | (unused by the BGM path measured) |

Companion arrays:
* `0x800772F8 + voice*4` — u32 **owner player pointer** per voice, written when a voice is programmed
  (`0x800161F8`).
* the per-voice register cache lives inside each *track* at `track+0xF4..+0x10F` (3.4), not in this
  table.

### 3.4 Per-track SPU register cache and its flush function

Each track embeds a register cache starting at `+0xF4`; the dirty bitmask is at `+0xF8`.

Flush function **`0x800150A8(voiceIndex, cachePtr = &track+0xF4)`** `[READ-FROM-CODE]`:

| dirty bit | condition | action |
|---|---|---|
| `0x0010` | PITCH changed | `0x80014E98(voice, cache+0x10)` -> SPU voice reg `0x1F801C04 + voice*0x10` |
| `0x0003` | volume changed | `0x80014E50(voice, s16 cache+0x18, s16 cache+0x1A, u16 cache+0x16)` |
| `0x0080` | start address changed | `0x80014EB0(voice, u32 cache+0x08)` -> `0x1F801C06 + voice*0x10` (>>3) |
| `0x10000` | (rare) | `0x80014ECC(voice, u32 cache+0x0C)` -> `0x1F801C0E + voice*0x10` |
| `0x6600` | ADSR1 bits changed | `0x80014F00(voice, u16 cache+0x14)` -> `0x1F801C08 + voice*0x10` |
| `0x9900` | ADSR2 bits changed | `0x80014EE8(voice, u16 cache+0x12)` -> `0x1F801C0A + voice*0x10` |

The low-level writers are the PSY-Q-style SPU layer at `0x80014E50..0x80015010`; the SE layer has a
twin at `0x8001E4xx-0x8001F5xx`. Every BGM SPU write goes through these six functions, which is why
the emulator trace shows clean per-voice `volL/volR/pitch/ssa/adsr1/adsr2` writes.

`0x800150A8` is called once per track per tick when the cache is dirty (`0x80016228`, from the
voice-sync pass). `[MEASURED: args]` e.g. `0x800150A8(a0=1, a1=0x800713A4)`, where
`0x800713A4 = 0x80070D60 + 5*0x110 + 0xF4` — track 5 flushing to hardware voice 1.

### 3.5 Articulation RAM table `0x80073E68` and the instrument region record

`0x80073E68 + artId*0x10` is a 16-byte articulation record consumed by the voice setup
`0x8001B42C` and the pitch calculator `0x8001B690`:

| art offset | read by | use |
|---|---|---|
| `+0` | `0x8001B52C` | SPU sample start address (already offset by the collection's SPU dest) -> `track+0xFC` |
| `+4` | `0x8001B538` | SPU loop address -> `track+0x100` |
| `+0xC` | `0x8001B568..0x8001B578` | bits `0x80FF` OR-ed into ADSR1 |
| `+0xE` | `0x8001B658..0x8001B668` | bit `0x20` OR-ed into ADSR2 |

The **instrument region record** is what `track+0x14` points at; the melodic voice setup
`0x8001B42C(track, key)` scans it and composes the voice `[READ-FROM-CODE]`:

```
0x8001B42C:
  s0 = track->0x14                       ; region record pointer
  [scan the region list by key range; selects the record whose range contains `key`]
  artId = 0x8001B400(player->0, record[0])   ; art-id resolver
  track->0x66 = artId
  a0 = 0x80073E68 + artId*16
  track->0xFC  = art->0             ; sample start
  track->0x100 = art->4             ; loop point
  if (!(trackFlags & 0x0100)) track->0x106  = record[3] << 8    ; attack rate from the region
  track->0x106 |= art->0xC & 0x80FF
  if (!(trackFlags & 0x0800)) { track->0x108 &= 0x201F; track->0x108 |= record[4] << 6; }
  else                        { track->0x108 &= 0x3FDF; }
  switch (record[5]) { 3: track->0x106 |= 0x4000; 5: track->0x108 |= 0x8000;
                       7: track->0x108 |= 0xC000; default: ; }
  if (!(trackFlags & 0x1000)) { track->0x108 &= 0xFFE0; track->0x108 |= record[6]; }
  track->0x108 |= art->0xE & 0x20
  track->0x10A = record[7]          ; region volume
```

The art-id resolver **`0x8001B400(playerFlags, artId)`** `[READ-FROM-CODE]`:

```
if (playerFlags & 0x400) and (0x40 <= artId < 0x80):  return artId + 0x20
else:                                                return artId
```

i.e. art ids `0x40..0x7F` are remapped into `0x60..0x9F` when the "second collection set" flag is
on. In the fixture the song collection starts at art id 64 = `0x40`, so the resolver is what makes
`artId 0x40` land on the overlay's own first articulation.

The **drum** path `0x8001B820(track, trackMask, note)` selects a drum-kit region by MIDI note instead
of by key range; the rest of the composition is the same. `[INFERRED from the call site
0x8001BDD0 and the 128-record drum-kit layout; see docs/62]`

### 3.6 Pitch calculator `0x8001B690(artRecord, key, tuning, out)`

Called once per note (and again when a pitch slide/portamento updates) `[READ-FROM-CODE]`:

* `a0` = `&art[artId]` (16-byte record), `a1` = key
  (`noteByte/11 + 12*octave + transpose`), `a2` = signed tuning from `track+0xE6`,
  `a3` = output block (`track+0x50`).
* It combines the key with the articulation's unity key / fine tune and the 12-entry pitch table at
  `0x800517F4`, applies `track+0xE6`, and writes the SPU pitch value (dirty `0x10`) and the pitch
  block at `track+0x50`.

The 12-entry table at `0x800517F4` is 12-TET in SPU pitch units scaled by 0x1000:

```
0x1000 0x10F3 0x11F5 0x1306 0x1428 0x155B 0x16A0 0x17F9 0x1966 0x1AE8 0x1C82 0x1E34
```

Ratios `x[n+1]/x[n] = 2^(1/12)` within rounding. `[READ-FROM-DATA]`

---

## 4. Sequence parsing and opcode dispatch

### 4.1 Executor `0x8001BAA8(track, trackMask)` `[READ-FROM-CODE]`

This is the **per-track event executor**: run once per tick from the sequencer tick
(`0x8001AB3C` inside `0x8001AA28`) when the track's `+0x62` (event length) reaches 0. It consumes
events until it has to stop (note reached / end). Note: the MIPS branch **delay slots** matter —
`0x8001BB00` (`sw a1,0(track)`) is the delay slot of the `0x8001BAF8` branch, so the stream pointer
is always committed even when the branch is taken.

```
0x8001BAA8(track, mask):
  t1 = 0x80052698   ; command handler table, indexed by opcode-0xA0
  t2 = 0x80052818   ; 0xFE sub-opcode handler table
  s3 = 0x80075028   ; the driver's "command/context" block (see note below)
next_event:
  a1 = track->0x00                 ; stream pointer
  s0 = *a1++                       ; opcode
  track->0x00 = a1                 ; (delay slot; always stored)
  if (s0 < 0xA0) goto event_done   ; 0x00..0x9F: note / tie / rest
  if (s0 == 0xFE) {                ; 0xFE: sub-opcode
      sub = *a1++; track->0x00 = a1
      handler = t2[sub]; goto dispatch
  }
  if (s0 in 0xF0..0xFD) {          ; 0xF0..0xFD: note with explicit duration
      s0 = 11 * (s0 - 0xF0)        ; note byte becomes the pitch
      track->0x62 = *a1++          ; one-byte length, stored as ticks (no table lookup)
      goto event_done
  }
  if (s0 == 0xFF) { s0 = 0xA0; goto dispatch }        ; 0xFF = End
  if (s0 == 0xCA and (track->0x30 & 0x200000)) {
      s3->0x0C |= mask             ; mark the track ended at the context level
      s0 = 0xA0; goto dispatch
  }
  handler = t1[s0 - 0xA0]
dispatch:
  handler(track, mask)
event_done:
  track->0x6E++                    ; event counter
  if (s0 >= 0xA1) goto next_event  ; commands chain: keep reading events in this tick
  if (s0 != 0xA0) goto note_path   ; a note/tie/rest -> 0x8001BC08
  ; 0xA0 End:
  if (track->0x60 != 0) return
  player->0x18 |= mask
  return
```

`0x80075028` is a 0x38-byte driver context block used by the C2/C3/C4..C7/CB command handlers to
accumulate reverb/noise/pitch-mod/voice mask state for the alternate/SE player; its fields seen:
`+0x00`, `+0x04`, `+0x08`, `+0x0C`, `+0x10`, `+0x1C`, `+0x20`, `+0x24`, `+0x28` (noise clock).
`[READ-FROM-CODE]`

### 4.2 Note encoding (VERSION_3_1) `[READ-FROM-CODE]` + `[READ-FROM-DATA]`

The executor's own tests give the FF8 note encoding:

| opcode range | meaning | evidence |
|---|---|---|
| `0x00..0x82` | note: `octave = op / 11`, `pitchClass = op % 11` (0..13 octaves) | note path `0x8001BC74`: `multu s0,0xBA2E8BA3` + shift = `/11`; `%11` via `op - 11*(op/11)` |
| `0x83` | note (B of the highest octave) — **not** a tie in FF8 | the cut rule tests `>= 0x84` (`0x8001BCB8`: `op-0x84 < 0xB`) and `0x8001BD98` treats `<0x84` as a note |
| `0x84..0x8E` | **tie**: 11 lengths; extends the previous note, no new key-on | same code |
| `0x8F..0x99` | **rest**: 11 lengths; the previous note is cut | `0x8001BC38` test `op < 0x8F`; scanner clears slur flags for `>=0x8F` |
| `0x9A..0x9F` | undefined; the scanner returns 0xA0 (end) for them | scanner `0x8001B254` |
| `0xF0..0xFD` | note with explicit duration: note = `11*(op-0xF0)`, next byte = length in ticks (stored raw) | executor path above |
| `0xFE` | sub-opcode escape (table 0x80052818) | executor |
| `0xFF` | End | executor maps to 0xA0 |

**Duration table** for the low 11 note/rest/tie lengths, `0x800517D8` `[READ-FROM-DATA]`:

```
[0]=192 [1]=96 [2]=48 [3]=24 [4]=12 [5]=6 [6]=3 [7]=32 [8]=16 [9]=8 [10]=4   (ticks, PPQN=48)
```

Note byte `%11` selects the entry. The **-2 cut**: when the note's sounding length would reach the
next event, the driver subtracts 2 ticks (`track+0x64 = track+0x62 - 2`) **unless**
(a) the next event is a tie (`0x84..0x8E`), or (b) `track+0x9A & 5` is nonzero (slur/legato cut
suppression). The rule is applied in two places: explicit-length notes at `0x8001BC38..0x8001BC70`,
table-length notes at `0x8001BCB8..0x8001BCE0`. A rest always takes the cut. `[READ-FROM-CODE]`

This is the same cut semantics documented for FF7 in `docs/10` §10.2, and it means the FF8 sequence
format's `0x83` is a note, not a tie — the *same off-by-one* the FF7 reference corrected. **If a
decoder uses `>= 0x83` for ties it deletes a chromatic step in every affected song.**

A tie has no sound of its own: the executor just extends the previous note's sounding length (the
tie path at `0x8001C0B8` only updates the pitch bookkeeping and jumps to the common tail).

### 4.3 Command handler table — `0x80052698`, 96 entries, opcodes `0xA0..0xFF` `[READ-FROM-DATA]`

Operand counts below are **total bytes including the opcode**, from the command length table at
`0x800516F8`; the "operands" column is therefore `len-1` for normal commands. Seven entries have
length `0` in that table — they are not malformed, they are the commands the *lookahead scanner*
handles itself instead of skipping by table (section 4.5); their real byte counts were read from
their handlers and are marked `*`.

| op | name | handler | operands | semantics / code evidence |
|---|---|---|---|---|
| A0 | End | `0x8001C2C8` | 0* | clears the track bit from the player's track masks; ends the track |
| A1 | ProgramChange | `0x8001CA74` | 1 | resolves the program to a region pointer (`track+0x14`); if no note is sounding, selects the art now, otherwise defers (`0x8001C280`); also re-composes ADSR |
| A2 | NextNoteLength | `0x8001DA0C` | 1 | `track+0x62 = track+0x64 = operand`, clears the fixed-duration override `+0xD8` |
| A3 | Volume | `0x8001C65C` | 1 | `track+0x80 = operand<<8`; sets cache dirty `0x03` |
| A4 | PitchSlide | `0x8001CCC8` | 2 | operands = length (0=>0x100), signed delta; `+0x94` = length, `+0xEA` = delta; applied at the next note start |
| A5 | Octave | `0x8001CA28` | 1 | `track+0x92 = operand` (used as `12*octave` in the key computation) |
| A6 | OctaveUp | `0x8001CA44` | 0 | `+0x92 = (+0x92 + 1) & 0xF` |
| A7 | OctaveDown | `0x8001CA5C` | 0 | `+0x92 = (+0x92 - 1) & 0xF` |
| A8 | Expression | `0x8001C708` | 1 | signed operand `<< 23` into the `+0x44` accumulator; zeroes the fade counters `+0x86`, `+0x88`; dirty `0x03` |
| A9 | ExpressionFade | `0x8001C738` | 2 | operands = length (0=>0x100), target; computes the per-tick step into `+0x48`, sets `+0x86` |
| AA | Pan | `0x8001C968` | 1 | `+0x8C = ((operand + 0x40) & 0xFF) << 8`; clears pan fade `+0x8E`; dirty `0x03` |
| AB | PanFade | `0x8001C99C` | 2 | operands = length (0=>0x100), target pan; step into `+0xE2`, counter `+0x8E` |
| AC | NoiseClock | `0x8001D508` | 1 | bits 7..6 = mode, bits 5..0 = value. Mode 0: absolute noise clock. Otherwise relative to the current value, modulo 0x40; writes `player+0x62` for the BGM player or `0x80075028+0x28` for the SE player, and a global flag |
| AD | AdsrAttackRate | `0x8001D5A4` | 1 | replaces the ADSR1 attack-rate byte (`+0x106` high bits); dirty `0x6600` |
| AE | AdsrDecayRate | `0x8001D5E8` | 1 | replaces the ADSR1 decay-rate bits; dirty `0x6600` |
| AF | AdsrSustainLevel | `0x8001D61C` | 1 | replaces the ADSR1 sustain-level bits; dirty `0x6600` |
| B0 | AdsrDecaySustain | `0x8001DB40` | 2 | calls AE and AF with the two operands (same as FF7's combined command) |
| B1 | AdsrSustainRate | `0x8001D64C` | 1 | replaces the ADSR2 sustain-rate bits; dirty `0x9900` |
| B2 | AdsrReleaseRate | `0x8001D690` | 1 | replaces the ADSR2 release-rate bits; dirty `0x9900` |
| B3 | ResetAdsr | `0x8001CC30` | 0 | clears ADSR edits back to the articulation/region values |
| B4 | Vibrato | `0x8001CE14` | 3 | delay, rate (0=>0x100), shape. Sets `+0x9E/+0xA0` delay, `+0xA2` rate, `+0xA6` shape, `+0xA4` running flag, table pointer `+0x18` = `0x80052258[shape]`; ORs flag bit 1. If a voice is already sounding the depth is taken from the first operand instead (see 6.4) |
| B5 | VibratoDepth | `0x8001CF0C` | 1 | `+0xAA = operand<<8`; recomputes `+0xA8` (pitch-unit depth) from the current pitch |
| B6 | VibratoOff | `0x8001CFD8` | 0 | clears flag bit 1 and the LFO state |
| B7 | AdsrAttackMode | `0x8001D6D0` | 1 | ADSR1 attack-mode bit |
| B8 | Tremolo | `0x8001CFFC` | 3 | delay, rate (0=>0x100), shape; `+0xB2`+`+0xB4` delay, `+0xB6` rate, `+0xBA` shape, `+0x1C` table pointer; ORs flag bit 2 |
| B9 | TremoloDepth | `0x8001D0AC` | 1 | `+0xBC = (operand & 0x7F) << 8` |
| BA | TremoloOff | `0x8001D140` | 0 | clears flag bit 2 and the tremolo state |
| BB | AdsrSustainMode | `0x8001D714` | 1 | ADSR2 sustain-mode bits |
| BC | PanLfo | `0x8001D164` | 2 | rate (0=>0x100), shape; `+0xC4` rate, `+0xC8` shape, `+0x20` table pointer; ORs flag bit 4 |
| BD | PanLfoDepth | `0x8001D1D0` | 1 | `+0xCA = operand << 7` |
| BE | PanLfoOff | `0x8001D25C` | 0 | clears flag bit 4 and the pan-LFO state |
| BF | AdsrReleaseMode | `0x8001D78C` | 1 | ADSR2 release-mode bits |
| C0 | Transpose | `0x8001CC78` | 1 | sets `track+0xE4` (absolute, signed) |
| C1 | TransposeRel | `0x8001CC9C` | 1 | adds to `track+0xE4` |
| C2 | ReverbOn | `0x8001D424` | 0 | ORs the track bit into the player's reverb-on mask (`player+0x40` for BGM, `0x80075028+0x20` for SE) and sets a global flag |
| C3 | ReverbOff | `0x8001D484` | 0 | clears the track bit from the reverb-on mask |
| C4 | NoiseOn | `0x8001D280` | 0 | ORs the track bit into the noise mask (`player+0x3C` / `0x80075028+0x1C`) |
| C5 | NoiseOff | `0x8001D2E0` | 0 | clears the noise mask bit |
| C6 | PitchModOn | `0x8001D348` | 0 | ORs the track bit into the pitch-mod mask (`player+0x44` / `0x80075028+0x24`) |
| C7 | PitchModOff | `0x8001D3BC` | 0 | clears the pitch-mod mask bit |
| C8 | LoopStart | `0x8001D7EC` | 0 | `layer = (+0xD4+1)&3`; saves the stream pointer at `+0x04+layer*4`; `+0x70+layer*2 = 0`; saves the event counter at `+0x78+layer*2` |
| C9 | LoopUntil | `0x8001D83C` | 1* | operand = repeat count (0 => 256). Increments the layer counter; if it is not yet the count, jumps back to the saved pointer; else pops the layer |
| CA | LoopAgain | `0x8001D9B8` | 0* | increments the layer counter, jumps back to the saved stream pointer and restores the saved event counter (plus the `0x200000` fallback above) |
| CB | ResetVoiceEffects | `0x8001DC64` | 0* | calls NoiseOff, PitchModOff, ReverbOff and clears slur/legato bits (`track+0x9A &= 0xFFFA`) and flag bits `0x38` |
| CC | SlurOn | `0x8001D4E4` | 0 | **`track+0x9A = 1`** (assignment, not OR) |
| CD | SlurOff | `0x8001D4F0` | 0* | **literal no-op** (`jr $ra; nop`) — see 6.2 |
| CE | NoiseOnDelay | `0x8001DB7C` | 1 | calls C4 then `+0xD0 = operand+1` (0 => 0x101); when `+0xD0` expires the noise mask is toggled back off |
| CF | NoiseDelayToggle | `0x8001DBC0` | 1 | toggle variant (operand+1, 0 => 0x101 not applied), toggles `+0xD0` |
| D0 | LegatoOn | `0x8001D4F8` | 0 | **literal no-op** (`jr $ra; nop`) — see 6.2 |
| D1 | LegatoOff | `0x8001D500` | 0* | **literal no-op** |
| D2 | PitchModOnDelay | `0x8001DBF0` | 1 | calls C6 then `+0xD2 = operand+1` (0 => 0x101); expiry toggles the pitch-mod mask |
| D3 | PitchModDelayToggle | `0x8001DC34` | 1 | toggle variant |
| D4 | PitchSideChainOn | `0x8001DCCC` | 0 | `track+0x30 |= 0x10` |
| D5 | PitchSideChainOff | `0x8001DCE0` | 0 | `track+0x30 &= ~0x10` |
| D6 | PitchToVolumeOn | `0x8001DCF4` | 0 | `track+0x30 |= 0x20` |
| D7 | PitchToVolumeOff | `0x8001DD08` | 0 | `track+0x30 &= ~0x20` |
| D8 | Tuning | `0x8001CD50` | 1 | signed byte -> `track+0xE6`; recomputes the pitch multiplier into `+0x50`; dirty `0x10` |
| D9 | TuningRel | `0x8001CDB0` | 1 | signed byte added to `track+0xE6`; same recompute |
| DA | PortamentoOn | `0x8001CD10` | 1 | operand = rate (0 => 0x100) into `+0x98`; clears `+0xEC`, `+0x96`; sets `+0x9A = 1` |
| DB | PortamentoOff | `0x8001CD48` | 0* | `track+0x98 = 0` |
| DC | FixedDuration | `0x8001DA34` | 1 | signed byte; `+0xD8 = clamp(operand + +0xD6, 1, 0xFF)`; at the next note start `+0x62/+0x64 = +0xD8` |
| DD | VibratoDepthFade | `0x8001CF6C` | 2 | length (0=>0x100), target; `+0xAC` counter, `+0xAE` step `(target<<8 - depth)/length` |
| DE | TremoloDepthFade | `0x8001D0D0` | 2 | same for tremolo: `+0xBE` counter, `+0xC0` step from `+0xBC` |
| DF | PanLfoFade | `0x8001D1F0` | 2 | same for pan LFO: `+0xCC` counter, `+0xCE` step from `+0xCA` (target `<<7`) |
| E0 | E0 | `0x8001DECC` | 0 | `track+0x30 |= 0x10000` (the only E0-class opcode with a handler) |
| E1..FF | — | `0x8001DF50` | 0 | generic: calls the End handler `0x8001C2C8` and returns (i.e. these opcodes end the track if reached) |

**FF8 versus FF7 in the A0..DF space:** same command *language*, same operand widths measured against
`docs/10` §10.3 for every shared opcode, with these differences:

* `0xA2` is "next note length" and FF8's version also clears the fixed-duration override.
* `0xC9` FF8 `LoopUntil` operand 0 means 256; `0xCA` is a separate "loop again" with no operand.
* `0xCC` FF8 SlurOn *assigns* 1 to the effect flag (it does not OR), and there is **no reachable
  SlurOff** (`0xCD` is a no-op). The slur flag is cleared elsewhere: on a rest by the lookahead
  scanner (`0x8001B23C`: `track+0x9A &= 0xFFFA`), and reset to the "join pending" bit at the end of
  every note (`0x8001C0BC`). So FF8 slur is a one-shot per-note join, not a span with an explicit off.
* `0xD0`/`0xD1` LegatoOn/Off are **no-ops** in FF8 (section 6.2).
* `0xDD`..`0xDF` exist with the same names and shapes but are *rate/depth fades* into the FF8 LFO
  state; `0xE0` is a new latch.
* `0xF0..0xFD` (note-with-length), `0xFE` (sub-opcode) and the `0xFF` End are FF8/V3 additions; in
  FF7 V1.0 those byte values are ordinary opcodes with different meanings. A FF7→FF8 converter must
  re-encode ties/rests/notes and move Tempo/ReverbDepth/DrumOn/Jump/Loop/etc. into the `0xFE`
  namespace (section 10.3).

### 4.4 `0xFE` sub-opcode table — `0x80052818`, 32 entries `[READ-FROM-DATA]`

Payload lengths are bytes *after* the `0xFE`+sub-opcode pair. The table at `0x80051758` stores
**1 + payload** for the normal entries (the scanner adds the value to a pointer that is already past
the `0xFE` but still on the sub-opcode byte), and **0** for the entries the lookahead scanner
special-cases (jumps, loops, and the few it does not know). The `payload` column below is the
handlers' own read count, checked against the table one entry at a time.
`[READ-FROM-DATA]` + `[READ-FROM-CODE]`

| FE | name | handler | payload | semantics / evidence |
|---|---|---|---|---|
| 00 | Tempo | `0x8001C39C` | 2 | writes `player+0x20 = ((b1<<8)|b0) << 16` (16.16 tempo; `player+0x22` is the u16 tempo) and clears the tempo fade `+0x5C` |
| 01 | TempoFade | `0x8001C3E8` | 3 | b0 = duration (0=>0x100), b1/b2 = target tempo bytes; step = (target - current) / duration into `+0x24`; sets `+0x5C` |
| 02 | ReverbDepth | `0x8001C490` | 2 | reverb depth = `(b1 << 20) | (b0 << 12)` (20-bit depth, 12 fractional bits) at `player+0x48`; if the reverb unit is present (`*(u32*)0x80074F18 != 0`) the change glides over a fixed **0x30 ticks** (`player+0x5A = 0x30`, step `player+0x4C = (target - current&0xFFFFF000)/0x30`), else applied directly. `[READ-FROM-CODE]` |
| 03 | ReverbDepthFade | `0x8001C530` | 2 | b0 = duration (0 => 0x100) -> `player+0x5A`; b1/b2 = target depth -> `player+0x4C = (target - (player+0x48 & 0xFFFFF000)) / duration`. `[READ-FROM-CODE]` |
| 04 | DrumOn (V2) | `0x8001DA7C` | 1 | drum-kit select / drum mode on |
| 05 | DrumOff | `0x8001DAB4` | 1 | drum mode off |
| 06 | Jump | `0x8001C5D8` | 0 | reads a u16 relative offset and jumps the track stream |
| 07 | CpuConditionalJump | `0x8001C604` | 0 | reads condition + u16 target; compares the player's condition value `+0x60` |
| 08 | LoopBranch | `0x8001D8D0` | 0 | branch-to-loop-start form (uses the loop layer stack) |
| 09 | LoopBreak | `0x8001D93C` | 0 | break-out form of the loop stack |
| 0A | ProgramChangeNoAttack | `0x8001CB1C` | 1 | resolves the program to a region like A1 but does not re-attack (art resolver + deferred region scan, `0x8001B400`/`0x8001C280`) |
| 0B | SE/extra-voice trigger | `0x8001DD1C` | 4 | reads **two u16 relative targets**; each non-zero becomes `stream + value + 2` (zero stays 0); then fills a context block at `0x80074EE8` with `{0, 0, pan = track+0x8C>>8, expression = track+0x44>>23}` and calls `0x80017AAC`, the **SE voice-start API** — the only sequencer command that reaches the SE layer. Shape: a sound-effect/extra-voice trigger with two sample pointers carrying the track's current pan and expression. Unused in the retail census (`docs/63` §63.4.5); name `[INFERRED]` from the call. `[READ-FROM-CODE]` |
| 0C | (reserved, skip) | `0x8001C87C` | 2 | handler is only `stream += 2; return` — reserved no-op with a 2-byte payload. Unused. `[READ-FROM-CODE]` |
| 0D | (reserved, no-op) | `0x8001C890` | 0 | handler is a bare `jr $ra` — reserved no-op, no payload. Unused. `[READ-FROM-CODE]` |
| 0E | Set volume-half `+0xDE` | `0x8001C898` | 1 | `track+0xDE = operand << 8`; clears `track+0x8A`; when flag bit 0x100 is clear, sets dirty `0x03`. `track+0xDE`'s high byte is the **secondary volume** used by the alternate volume path (6.10). Unused. `[READ-FROM-CODE]` |
| 0F | Volume-half fade | `0x8001C8DC` | 2 | b0 = length (0 => 0x100) -> `track+0x8A`; b1 = target -> step = `((target<<8) - (track+0xDE & 0xFF00)) / length`; same fade machinery as FE 12 but on `+0xDE`. Unused. `[READ-FROM-CODE]` |
| 10 | AllocReservedVoices | `0x8001D7D0` | 1 | sets the "reserved voices" mask in the player |
| 11 | FreeReservedVoices | `0x8001D7E4` | 1 | clears it |
| 12 | VolumeFade | `0x8001C684` | 2 | b0 = duration (0 => 0x100) -> `track+0x82`; b1 = target volume; step = `((target<<8) - (track+0x80 & 0x7F00)) / duration` stored in the low half of the cache word at `track+0xDA`, and `+0x80 = target<<8`; per tick `0x80015254` adds the step to `+0x80` while `+0x82` counts down. Scanner-special (length-table 0) although the handler reads exactly 2 bytes. `[READ-FROM-CODE]` |
| 13 | (reserved) | `0x8001DF50` | 0 | aliases the generic End handler. Unused. `[READ-FROM-CODE]` |
| 14 | ProgChangeKeySplit | `0x8001CBA4` | 2 | key-split program change; indexes the player-side program table (see open questions) |
| 15 | TimeSignature | `0x8001DACC` | 3 | time signature (numerator/denominator) |
| 16 | Measure | `0x8001DB04` | 3 | measure length used by the `+0x68/+0x6A` counters |
| 17 | Reverb/pan-parameter on | `0x8001DDD4` | 1 | `track+0x6A = operand << 8`, `track+0x6C = 0`, `track+0x30 |= 0x800`, then calls **C2 ReverbOn**. `track+0x6A` is added to the pan position in the alternate volume path (6.10), so this is a pan-offset/reverb parameter command. Unused; name `[INFERRED]`, code `[READ-FROM-CODE]` |
| 18 | Reverb/pan-parameter fade | `0x8001DE18` | 2 | b0 = length (0 => 0x100) -> `track+0x6C`; b1 = target -> step = `(target - (track+0x6A & 0xFF00)) / length`; fades `track+0x6A`. Unused; name `[INFERRED]`, code `[READ-FROM-CODE]` |
| 19 | ExpressionFadePerNote | `0x8001C7C4` | 3 | per-**note** expression fade: b0 (s8) = start expression -> `track+0x58 = b0<<23`; b1 = length (0 => 0x100) -> `track+0x88`; b2 (s8) = end expression; step = `(b2<<23 - track+0x58)/length` -> `track+0x5C`. At each note start the note path copies `+0x58 -> +0x44` (accumulator), `+0x5C -> +0x48` (step) and `+0x88 -> +0x86` (countdown), so **the fade restarts at every note and lasts b1 ticks** — per note, not per track. Same fixed-point unit as A8 (signed 8-bit << 23). `[READ-FROM-CODE]` |
| 1A | Cut-suppression on | `0x8001C854` | 0 | `track+0x30 |= 0x40`. Bit 0x40 is tested at `0x8001BCFC`, where it suppresses the -2 note cut — FF8's real legato-equivalent switch (`D0` is a no-op; see 6.2). Unused in the retail census. `[READ-FROM-CODE]` |
| 1B | Cut-suppression off | `0x8001C868` | 0 | `track+0x30 &= ~0x40`. Unused. `[READ-FROM-CODE]` |
| 1C | Set key-adjust table | `0x8001DEE0` | 1 | one byte; `player+0x38 = 0x80051824 + operand`. At note start the driver does `key += (s8)*(player+0x38 + key % 12)` (`0x8001BE48..0x8001BE64`), a per-pitch-class semitone correction. The operand is a **raw byte offset** into the table region (four overlapping 12-byte windows fit before the pan-law table at `0x80051854`); retail operands are 2, 9 and 11 (117 Tell Me x2, 313 Love Grows x1), so the windows are deliberately unaligned. Scale-aware transposition/correction. `[READ-FROM-CODE]` + `[READ-FROM-DATA]` |
| 1D | UseReservedVoices | `0x8001DF10` | 1 | reserved-voice usage |
| 1E | UseNoReservedVoices | `0x8001DF30` | 1 | clears it |
| 1F | (unimplemented) | `0x8001DF50` | 0 | generic End |

`0xFE 0x06/0x07/0x08/0x09` are also special-cased by the lookahead scanner (it follows jumps/loops
when classifying the "next event", section 4.5).

### 4.5 The lookahead / branch scanner `0x8001B1F4(track)` `[READ-FROM-CODE]`

The executor calls this to classify the **next real event** (to decide the -2 cut and tie handling).
It walks the stream from the current pointer, skipping command bytes, and returns a synthetic
"next event class":

```
0x8001B1F4(track):
  a1 = track->0x00
  a2 = track->0xD4 (loop layer)
  a3 = player
  loop:
    v1 = *a1
    if (v1 < 0x9A):                       ; note / tie / rest
        if (v1 >= 0x8F) track->0x9A &= 0xFFFA   ; a rest clears slur/legato
        return v1
    if (v1 < 0xA0) return 0xA0            ; 0x9A..0x9F -> End
    len = length_table_0x800516F8[v1 - 0xA0]
    if (len != 0) { a1 += len; continue } ; skip a normal command
    ; len == 0 -> one of the 54 special opcodes 0xC9..0xFE handled by
    ; the jump table at 0x80010040, indexed by (v1 - 0xC9)
    if (v1 - 0xC9 >= 0x36) return 0xA0    ; v1 = 0xA0..0xC8 -> End (A0)
    goto table_0x80010040[v1 - 0xC9]
```

The 54-entry jump table at **`0x80010040`** is the previously misidentified "256-entry table"; it is
indexed from `0xC9` to `0xFE` and its targets are all in `0x8001B29C..0x8001B3FC`:

| target | meaning |
|---|---|
| `0x8001B29C` | return `0x83` (synthetic "next is a **note**") |
| `0x8001B2A4` | return `0x84` (synthetic "next is a **tie**") |
| `0x8001B2AC` | return `0x8F` (synthetic "next is a **rest**") |
| `0x8001B2B4` | `0xFE` sub-opcode walk: skip payload via `0x80051758`; special handling for FE 06/07/08/09 (jumps/loops are followed, not skipped) |
| `0x8001B384` | `0xC9` LoopUntil walk: uses the loop layer counter, jumps back into the loop if the count is not reached |
| `0x8001B3B4` | clears slur bits and continues |
| `0x8001B3C8` | `0xCA` LoopAgain walk (with the `0x200000` fallback) |
| `0x8001B3EC` | default: return `0xA0` (end) |

This is why the executor's cut code can test `next >= 0x8F` for rest, `0x84..0x8E` for tie and
`< 0x84` for note: those are not real stream bytes but the scanner's synthetic classes. It also
explains the apparently odd command-length table zeros: `A0`, `C9`, `CA`, `CB`, `CD`, `D1`, `DB` are
exactly the opcodes the scanner must handle itself (`A0`/end and the loop/branch/flag commands whose
successor depends on state). **A third-party decoder should not use `0` from that table as a byte
length** — the real lengths are the `*` entries in 4.3 and were validated by the team's census.

---

## 5. The voice allocator

This was the hardest part of the map and is now settled by both static reading and store/argument
traces. The allocator is in the **low-level sound layer**, not the sequencer:

* called from the voice-sync pass `0x800164D8` -> `0x800167DC` -> `0x80015FE0`
* `0x80015FE0(trackArray, allowedMask, requestMask, &outVoiceMask)`
  `[MEASURED: args]` `a0 = 0x80070D60`, `a1 = 0x0070 / 0x7070 / 0x4000 ...` (the mask of tracks in
  the "needs a voice" state), `a3 = 0x80075028` (outVoiceMask).
* per tick (not per frame): measured 478 calls in 120 frames for a 2 s trace.

### 5.1 The tables involved

| object | address | meaning |
|---|---|---|
| voice priority table | `0x80073CB0`, 24 x 8 bytes | `+4` s16 priority: `0` = free, `0x7FFF` = active, other = current envelope level of a released voice (5.4) |
| voice owner array | `0x800772F8 + voice*4` | u32 owner player pointer |
| BGM track array | `0x80070D60`, 32 x 0x110 | section 3.2 |
| alternate/SE track array | pointer in `0x80073C34` (base `0x80072F70`) | the second player's 12-voice array |
| player voice masks | `player+0x04, +0x0C, +0x10, +0x14, +0x18` | active tracks / voice owners / key-off / ended |

### 5.2 Algorithm `[READ-FROM-CODE]` (0x80015FE0)

For each track bit set in `allowedMask` (`s1` = the bit, `s0` = `track+0x30`, `s3` = `track+0xF4`,
`s6` = the track pointer):

```
1. 0x80015668(track, bit)          ; first update the track's per-tick LFO/fade state (section 6)
2. if (track->0xF8 == 0) skip      ; nothing to flush, no voice work needed
3. if ((player->0x10 & bit) != 0) {
       ; voice already assigned to this track
       if (track->0xF4 < 24) {
           a0 = track->0xF4; a1 = &track->0xF4; a2 = track->0x30 flags
           0x800150A8(a0, a1)                    ; flush the register cache to the SPU
           0x800772F8[a0] = player               ; record ownership
           *(u32*)0x80077290 |= 0x100            ; "voices dirty" flag for the ageing pass
       }
   }
   else if ((requestMask & bit) != 0) {
       ; reserved-voice path: the track keeps a voice index equal to its track index
       outVoiceMask |= (1 << trackIndex)         ; trackIndex = s5, 0..31
       track->0xF4 = trackIndex
       voiceTable[trackIndex].+4 = 0x7FFF
   }
   else {
       ; normal allocation: first free voice from the top of the table
       for (v = 0; v < 24; v++)
           if (voiceTable[v].+4 == 0) break
       if (v < 24) {
           outVoiceMask |= 1 << v;
           track->0xF4 = v;
           voiceTable[v].+4 = 0x7FFF;
       } else {
           player->0 |= 2                    ; "steal needed"
           victim = 0x80015F4C()             ; steal scan, 5.3
           if (victim == 24) {
               player->0 |= 1                ; "no voice" -> note is dropped
               track->0xF4 = 24;
           } else {
               outVoiceMask |= 1 << victim;
               track->0xF4 = victim;
               voiceTable[victim].+4 = 0x7FFF;
           }
       }
   }
4. if (track->0xF4 < 24) {
       0x80014FFC(track->0xF4, &track->0xF4, track->0xDA)   ; program the SPU voice
       0x800772F8[track->0xF4] = player
       ... clear/set the per-player mask bits ...
   }
5. loop to the next track bit (s1 <<= 1, s0/s3/s6 += 0x110, s5++), until no bits remain
```

The "reserved voices" bit set is what `0xFE 0x10/0x11/0x1D/0x1E` manipulate; a reserved voice makes a
track's voice index equal to its track index instead of taking the first free slot. `[INFERRED from
0x800160A8..0x800160C4 plus the FE handlers; the reserved-voice opcodes' own mask field was not
dynamic-traced]`

### 5.3 The steal rule `0x80015F4C` `[READ-FROM-CODE]`

```
0x80015F4C():
  best = 0x7FFF; bestVoice = 24
  for (v = 0; v < 24; v++) {
      p = (s16) voiceTable[v].+4
      if (p < (s16) best) { best = p; bestVoice = v; }     ; strictly less: first minimum wins
  }
  if ((s16)best == 0x7FFF) return 24                       ; nothing stealable
  if (bestVoice >= 24) return 24
  0x80016280(bestVoice)                                     ; detach every track that used it
  return bestVoice
```

`0x80016280(victim)` `[READ-FROM-CODE]`:

```
for (i = 0; i < 0x20; i++)                  ; BGM array 0x80070D60
    if (trackArray[i].+0xF4 == victim) trackArray[i].+0xF4 = 24
if (*(u32*)0x80073CA8 != 0)                 ; alternate player active
    for (i = 0; i < 0x20; i++)              ; its array = *(u32*)0x80073C34
        if (alt[i].+0xF4 == victim) alt[i].+0xF4 = 24
```

It does **not** touch the SPU or the voice struct; the caller re-programmes the stolen voice from the
new track's register cache immediately afterwards. The victim is "detached" from its tracks, so the
old note simply stops being updated (and its next note will allocate again).

### 5.3.1 What the steal path re-programs `[READ-FROM-CODE]`

When `0x80015FE0` allocates a voice (fresh, reserved or stolen) it calls
**`0x80014FFC(voice, &track+0xF4, track+0x10A)`**, which writes, in order:

| SPU register (voice base `0x1F801C00 + voice*16`) | value |
|---|---|
| `0x1F801C00` VOL_L | `(s16)cache+0x18` scaled by the region volume (below) & 0x7FFF |
| `0x1F801C02` VOL_R | `(s16)cache+0x1A` scaled the same way & 0x7FFF |
| `0x1F801C04` PITCH | `cache+0x10` |
| `0x1F801C06` SSA | `cache+0x08 >> 3` |
| `0x1F801C08` ADSR1 | `cache+0x12` |
| `0x1F801C0A` ADSR2 | `cache+0x14` |
| `0x1F801C0E` LSAX (repeat address) | `cache+0x0C >> 3` |

and then clears the dirty word `cache+4`. The volume scaling is `regionVol = track+0x10A`:
if it is **0 the cached volumes are written unchanged** (0 means "no scaling / 1.0"), otherwise
each side becomes `((s16)cachedVol * regionVol) >> 7`, masked 0x7FFF (`0x80014E50` does the same
scaling for the per-tick flush). So a *steal* resets the stolen voice completely from the **new**
track's cache (both volumes, pitch, sample start, ADSR1/2, repeat address) and clears the new
track's dirty flags; the values the new note needs are then written by the normal note path and the
next per-tick flush. Nothing of the victim's state survives except that its tracks now have no voice.

### 5.4 What "priority" actually is `[MEASURED]` + `[READ-FROM-CODE]`

The priority word is **not a musical importance score**. It is an audibility/liveness state:

* **free** = `0`.
* **active** = `0x7FFF`, stamped by the allocator and by the ageing pass for voices owned by an
  active track.
* **released** = the voice's **current envelope amplitude**, sampled from the SPU register mirror:
  function `0x8003E4C4(voice, &priority)` `[READ-FROM-CODE]` does
  `*(u16*)out = *(u16*)(0x669C-pointer + voice*16 + 0xC)`, i.e. it reads **ENVX / current ADSR
  volume** for that voice from the emulated SPU register table; it computes nothing and decays
  nothing itself. The decay is the SPU envelope decaying.
* **dead** = `0` sampled -> the ageing pass calls `0x80016280(voice)` to reclaim it.

The ageing pass is **`0x80016344(dirtyMask)`** `[READ-FROM-CODE]`, called from the tick
(`0x8001956C`-area call at `0x8001656C`) when the "voices dirty" bit is set:

```
owned = (player->0x04 & player->0x0C) | (alternate player's equivalent) | dirtyMask
for (v = 0; v < 24; v++) {
    if (!(owned & (1<<v))) {
        0x8003E4C4(v, &voiceTable[v].+4)          ; priority := live ENVX
        if (voiceTable[v].+4 == 0) 0x80016280(v)  ; envelope silent -> reclaim
        else if (some track in either array still has track->0xF4 == v)
             voiceTable[v].+4 = 0x7FFF            ; still referenced -> keep alive
    } else {
        voiceTable[v].+4 = 0x7FFF                 ; owned by an active track
    }
}
```

Measured consequences for `102 Balamb Garden` (3 s store trace, 733 ticks): the only writers of
`voiceTable[].+4` are the allocator (`0x800161B4`, value `0x7FFF`, 15 times) and this ageing pass via
`0x8003E4C4`; the steal routine `0x80015F4C` was **never called** (the song never exhausts 24
voices). For `119 The Man With the Machine Gun` (6 s) the steal routine was also never called, and
`0x80016280` was called 1820 times — that is the per-tick reclaiming of already-silent voices, not
stealing.

So the user-facing behaviour is: **the lowest-priority (quietest / most released) voice is the one
taken when all 24 are busy**, and "priority" is really "how loud is what is currently on that voice".
There is no volume/expression weighting and no band/importance field; the only thing that makes a
voice non-stealable is being owned by an active track (`0x7FFF`).

### 5.5 Voice movement and per-track voice persistence `[MEASURED]` + `[READ-FROM-CODE]`

Full store trace over the BGM track array (`0x80070D60:110:0:110`, 3 s of Balamb Garden, 913 stores)
finds **every** writer of `track+0xF4` in the whole image:

| writer | value | when |
|---|---|---|
| `0x80014B2C` | `24` | driver init: every track starts with no voice |
| `0x80017354` | `24` | stop-all/panic routine (mirrors the same loop over 32 tracks) |
| `0x800160F4` | `0` | allocator: first free voice was voice 0 |
| `0x800161B0` | `v` | allocator: first free voice was v |
| `0x800162A4` | `24` | steal-detach (`0x80016280`) |

The note path (`0x8001BDA4..0x8001C184`) never writes `+0xF4`; a rest only clears the track's bit in
`player+0x14` (key-off). Therefore:

* **A track keeps its hardware voice across its notes** until it is stolen or reclaimed.
* Notes therefore *do* move between hardware channels over time, but only as a consequence of the
  allocator/ageing, never per note. `[MEASURED]` concrete mapping from the argument trace of `119`:
  track 3 -> voice 0 (177 flushes), track 4 -> voice 1 (177), track 5 -> voice 2 (177), while
  track 12 moved 7 -> 9 and track 13 moved 9 -> 8 -> 13 across the 6 s trace — i.e. tracks that lost
  their voice to release/reclaim get a new (lowest free) one on their next note.

This also answers the "any output channel 1..24 may be used" observation: the allocator always scans
from voice 0 upward, so under light load voices are used in ascending order and a given track may keep
a low-numbered voice for a long time; under pressure the quietest voice is stolen, so the set of
voices in use rotates.

### 5.6 The second player (alternate / SE) `[READ-FROM-CODE]`

There are **two players** sharing the 24-voice table:

* **BGM player**: track array `0x80070D60`, 32 slots x 0x110; state pointer at `0x80074F08`
  (struct `0x80073D70`). This is the player every PSF song uses.
* **second / alternate player**: track array **`0x80072F70`**, **12 slots** x 0x110; pointer stored
  at **`0x80073C34`**; state block `0x80075028`. The tick swaps `0x80074F08` to
  `*(u32*)0x80073C34` and calls `0x8001AA28(..., 1)` for it, then restores `0x80074F08 = 0x80073D70`
  (`0x8001AF10..0x8001AF48`). Its voice-sync pass is `0x800164D8`, which at `0x80016600` calls the
  **same** allocator `0x80015FE0(a0 = *(0x80073C34), ...)`.

Init (`0x80014B48..0x80014B98`) seeds the 12 slots with `+0xF4 = 12..23` (loop counter `0xC..0x17`
stored by `0x80014B6C` into `+0xF4`), i.e. the alternate player's slots start out owning the
**upper half of the global voice table**. Because the allocator and the ageing/steal routines index
the absolute table at `0x80073CB0`, **`track+0xF4` is always a global hardware voice index 0..23**
(or 24 = none) for both players — there is no private 0..11 numbering. The initial 12..23 values are
a static reservation that lets the alternate player start with its own half of the SPU.

This closes docs/65 U-20 / docs/61 §61.5.1's last sub-item. The alternate player is **inactive in
every PSF trace measured** (`0x80073CA8` stays 0 and no `0x80015FE0` call with `a0 = 0x80072F70`
occurs), so this verdict is static-only; the code path is shared and unambiguous.

### 5.7 Allocator tie-break exactness `[READ-FROM-CODE]`

* Free test: `lh v0, 4(a1); bnez v0` — a voice is free **exactly when its priority word is 0**
  (any non-zero, including a negative ENVX sample, is occupied).
* The free scan is `for (v = 0; v < 24; v++)`, so the **lowest free index wins**.
* The steal scan (`0x80015F4C`) keeps a running best initialised to `0x7FFF` and replaces it only on
  **`slt` (strictly less)**, so on equal priorities the **lowest index wins**; it treats `0x7FFF`
  as not stealable, i.e. a fully active voice is never chosen.
* Because the ageing pass frees a voice as soon as its sampled ENVX is 0, a priority-0 voice is
  almost always already free, so the steal path practically takes the quietest *releasing* voice.

---

## 6. Effects

All effect state lives in the track struct (3.2) and is advanced by two functions per tick:

* `0x800151C4(track, bit, a2)` — **fades, delay countdowns and depth fades** (called for each active
  track from the sequencer tick `0x8001AA28`);
* `0x80015668(track, bit)` — **LFO phase advance and vibrato/tremolo/pan-LFO application** (called
  from the voice-sync pass `0x80016054`), plus a second placement-only pass for when no voice is
  active.

The computed offsets are stored in the track (`+0xEE` vibrato pitch, `+0xF0` tremolo volume offset,
`+0xF2` pan-LFO offset) and are picked up by the pitch/volume/pan code paths; the SPU write only
happens through the register cache flush (3.4) when the corresponding dirty bit is set.

### 6.1 Pitch slide `0xA4` `[READ-FROM-CODE]`

* operands: `length` (0 => 0x100 ticks), signed `delta`.
* handler: `track+0x94 = length`, `track+0xEA = delta`.
* effect: at the next note start the driver computes `track+0x90 = length` (ticks remaining) and the
  per-tick pitch step `track+0x4C = (targetPitch - currentPitch) / length` (`0x8001C128..0x8001C170`);
  each tick `0x80015618` adds `+0x4C` to the pitch accumulator `+0x2C`, sets dirty `0x10` when the
  high half changes.
* polarity: `delta` is signed and **relative to the current key** (`track+0xE8 += delta` at
  `0x8001C0B8`-block), not an absolute target.

The same mechanism is used by **portamento** (below) and by the vibrato/tremolo/pitch offsets, which
are added on top rather than replacing the pitch.

### 6.2 Portamento `DA`/`DB`, slur `CC`/`CD`, legato `D0`/`D1` `[READ-FROM-CODE]` + `[MEASURED]`

**Verdicts, with the exact instructions:**

* `CC` SlurOn `0x8001D4E4`: `addiu v0,zero,1; jr ra; sh v0,0x9A(a0)` — **assigns** `track+0x9A = 1`.
  It is a per-note join latch, not a span start.
* `CD` SlurOff `0x8001D4F0`: `jr $ra; nop` — **literal no-op**. There is no code path that reads it.
  The slur bit is cleared by the lookahead scanner on a rest (`0x8001B23C`: `&0xFFFA`) and the "join
  pending" bit is recomputed at each note end (`0x8001C0BC..0x8001C0D0`: `bit1 = bit0`). So FF8
  slur is one-shot per note; a *span* of slurred notes is expressed by writing `CC` before each
  joined note (the census found CC counts without CD matches for FF8, unlike FF7).
* `D0` LegatoOn `0x8001D4F8` and `D1` LegatoOff `0x8001D500`: both `jr $ra; nop` — **literal
  no-ops**. FF8's sequence language kept the FF7 legato opcode numbers but the player does nothing
  with them; the cut-suppression bit they would set (`track+0x9A` bit 2, tested as part of `& 5` at
  `0x8001BC4C`) is never set by any reachable command. A FF7->FF8 converter must therefore implement
  "legato" by *not* relying on `D0`: with the sounding length already reaching the next event, the
  observable legato behaviour (no cut, no re-attack) is what slur + the -2 rule produce; a plain FF8
  note without `CC` is always cut by 2 ticks.
* `DA` PortamentoOn `0x8001CD10`: reads one operand (rate; 0 => 0x100) into `track+0x98`, clears
  `track+0xEC` and `track+0x96`, and sets `track+0x9A = 1`. So DA is **portamento with a rate**
  operating on `track+0x98`, not a no-op.
* `DB` PortamentoOff `0x8001CD48`: `track+0x98 = 0` — real, clears the portamento rate.
* At a note start, with `track+0x98 != 0` and `track+0x96 != 0` (`0x8001BEF0`-block), the driver
  computes the slide from the *previous* key (`track+0x96`, stored `+0xEC`) to the new key over
  `track+0x98` ticks, using the same `+0x90/+0x4C` pitch-ramp machinery as A4, with the `+0xE8`
  target adjusted. `[INFERRED: the exact portamento rate unit is "ticks for the whole slide"; the
  block divides by the rate and stores the per-tick step, consistent with A4's length operand]`

**FF8's real legato switch is `FE 1A`/`FE 1B`** `[READ-FROM-CODE]`:

* `FE 1A` (`0x8001C854`): `track+0x30 |= 0x40` -- "suppress the -2 cut".
* `FE 1B` (`0x8001C868`): `track+0x30 &= ~0x40`.
* The note path tests this flag at `0x8001BCFC` and sets `track+0x64 = track+0x62` (no cut) when
  `track+0x60 == 0` and the flag is set. The `track+0x9A` bit-2 "legato" bit that the FF7 driver
  used is dead code in FF8; the `D0`/`D1` opcodes that would have set it are no-ops. So for a
  FF7->FF8 conversion, "legato" maps to `FE 1A` (plus, if a span of notes must be joined, the normal
  `CC` slur latch which suppresses the cut when the next event is a note). `FE 1A`/`FE 1B` are not
  used by the retail FF8 census (`docs/63`), so this is code-only evidence.

### 6.3 Transpose, tuning and the transposition table `[READ-FROM-CODE]`

* `C0` Transpose `0x8001CC78`: `track+0xE4 = signed byte`.
* `C1` TransposeRel `0x8001CC9C`: `track+0xE4 += signed byte`.
* The key used for the note is `key = noteByte/11 + 12*track+0x92 + track+0xE4` (the octave term is
  the `+0x92` field; note path `0x8001BDA4..0x8001BDCC` adds `0xE4` unless portamento is active).
* `D8` Tuning `0x8001CD50`: `track+0xE6 = sign-extended operand`; also recomputes
  `track+0x50 = (track+0x28 * tuning) >> 7` (>>8 when the tuning is negative) and sets dirty `0x10`.
* `D9` TuningRel `0x8001CDB0`: adds the sign-extended operand to `track+0xE6` and recomputes the same
  way.
* The tuning value `track+0xE6` is passed as the third argument to the pitch calculator
  (`0x8001BF74`: `a2 = (s16)track+0xE6`), where it fine-tunes the pitch. `[INFERRED]` the unit is
  1/256 of an octave-ish pitch unit; FF7's `D8`/`D9` tuning had the same shape (signed byte, added to
  the note's pitch), so a converter can carry the raw value across.
* `FE 1C` selects a **12-entry signed transposition table**: `player+0x38 = 0x80051824 + operand`,
  and at note start `key += (s8)table[key % 12]` (`0x8001BE48..0x8001BE64`). This is the FF8
  per-pitch-class "music transpose" (e.g. to transpose a song by whole-tone rotations while staying
  in the same key signature). The tables live at `0x80051824` and are 12 signed bytes each; the
  operand selects the table. `[READ-FROM-DATA]`

### 6.4 Vibrato `B4`/`B5`/`B6`/`DD` `[READ-FROM-CODE]`

Fields: `+0x9E` delay countdown, `+0xA0` delay reload, `+0xA2` rate (ticks per LFO sample; 0 => 0x100),
`+0xA4` step counter, `+0xA6` shape, `+0xA8` depth in pitch units, `+0xAA` raw depth (bits 0x7F00 =
depth, bit 0x8000 = depth mode), `+0xAC/+0xAE` depth-fade counter/step, `+0x18` LFO table pointer,
`+0xEE` computed pitch offset.

* `B4` sets delay = operand1 (in the "voice not yet started" path; in the "voice already sounding"
  path operand1 nonzero sets `+0xAA = operand1<<8`), rate = operand2 (0 => 0x100), shape = operand3,
  `+0xA4 = 1` (running), `+0x18 = *(u32*)(0x80052258 + 4*shape)`, flag bit 1.
* `B5` is the depth: `+0xAA = operand << 8`, then depth recomputation:
  `factor = pitch * 15/256` (or `pitch`, when `+0xAA & 0x8000`), `depth(+0xA8) = ((depthByte) * factor) >> 7`
  where `depthByte = (+0xAA & 0x7F00) >> 8`.
* Per tick the **step counter** `+0xA4` is decremented; when it hits 0 it reloads from `+0xA2` and
  advances the table pointer `+0x18` by 2 bytes. The table entry is a signed 16-bit amplitude; the
  driver computes `pitchOffset(+0xEE) = (depth(+0xA8) * amplitude) >> 16` (`0x80015700..0x80015748`),
  sets dirty `0x10`, and stores `2*offset` when the offset is non-negative (the code at
  `0x80015744..0x80015748` doubles non-negative offsets; the reason is UNVERIFIED — it may be
  compensating for an unsigned SPU pitch field or intended asymmetry).
* While `+0xA0` (delay) is nonzero, the LFO is blocked (`0x80015694`).
* `B6` VibratoOff clears flag bit 1, `+0x9A`-adjacent LFO state and the dirty bits.
* `DD` VibratoDepthFade: `+0xAC = length` (0 => 0x100), `+0xAE = ((target<<8) - (+0xAA)) / length`;
  each tick adds `+0xAE` to `+0xAA` and recomputes `+0xA8` exactly like B4/B5. Measured on the
  handler: operands are (length, target) and the division is signed.

### 6.5 Tremolo `B8`/`B9`/`BA`/`DE` `[READ-FROM-CODE]`

Fields: `+0xB2/+0xB4` delay, `+0xB6` rate, `+0xB8` step counter, `+0xBA` shape, `+0xBC` depth
(`(operand & 0x7F) << 8`), `+0xBE/+0xC0` depth-fade, `+0x1C` table pointer, `+0xF0` computed volume
offset.

Per tick, when the delay `+0xB4` is 0 and the step counter `+0xB8` expires, the driver advances the
LFO pointer `+0x1C` and computes a volume offset `+0xF0`:
`tremoloVolume = (baseVolume(+0x80)>>8) * (s16)expression(+0x46)`, then multiplied by depth
`( +0xBC >> 8 )`, then by the table amplitude with a final `>>15` (`0x80015520..0x80015570`), and
sets dirty `0x03`. So tremolo scales the current volume/expression product and is added as a
signed offset — i.e. it modulates the SPU voice volume, not a separate "effect".

`B9` TremoloDepth sets `+0xBC = (operand & 0x7F) << 8`. `BA` TremoloOff clears the flag/state.
`DE` TremoloDepthFade is the same (length, target) pattern on `+0xBC`, writing `+0xBE/+0xC0`.

### 6.6 Pan LFO `BC`/`BD`/`BE`/`DF` `[READ-FROM-CODE]`

Fields: `+0xC4` rate, `+0xC6` running flag, `+0xC8` shape, `+0xCA` depth (`operand << 7`), `+0xCC/`
`+0xCE` depth-fade, `+0x20` table pointer, `+0xF2` computed pan offset.

* `BC`: rate = operand1 (0 => 0x100) into `+0xC4`, shape = operand2 into `+0xC8`,
  `+0x20 = *(u32*)(0x80052258 + 4*shape)`, `+0xC6 = 1`, flag bit 4.
* `BD`: `+0xCA = operand << 7`.
* Per tick: if `+0xCC` (depth-fade counter) is nonzero, `+0xCA += (s16)+0xCE`; if the step counter
  is not 1 (i.e. not blocked), advance the table pointer `+0x20` and compute the pan offset
  `+0xF2 = ((+0xCA>>8) * amplitude) >> 15`, dirty `0x03`.
* `BE` clears the state; `DF` is the depth fade with (length, target).

**`DD`/`DE`/`DF` are DEPTH fades, not rate fades** `[READ-FROM-CODE]` -- this corrects the earlier
"rate fade" note in docs/63 §63.11 item 4. The three handlers all:
1. read a length byte (0 => 0x100) and store it as a countdown (`DD`: `track+0xAC`, `DE`: `+0xBE`,
   `DF`: `+0xCC`);
2. read a target byte and compute a signed per-tick step into the adjacent field (`DD`: step
   `track+0xAE = ((target<<8) - track+0xAA) / length`; `DE`: step `+0xC0 = (((target & 0x7F)<<8) -
   track+0xBC) / length`; `DF`: step `+0xCE = ((target<<7) - track+0xCA) / length`);
3. the per-tick consumers then add the step to the **depth** field itself while the countdown runs:
   `0x800153B0` adds `+0xAE` to `+0xAA` (vibrato raw depth, then recomputes `+0xA8`),
   `0x800154A8` adds `+0xC0` to `+0xBC` (tremolo depth),
   `0x80015578` adds `+0xCE` to `+0xCA` (pan-LFO depth).
   The **rate** fields (`+0xA2`, `+0xB6`, `+0xC4`) are not touched by any of the three.
They are unused by the retail FF8 set, which is why the census could not settle them.

### 6.7 Volume / expression / pan / fades `[READ-FROM-CODE]`

* `A3` Volume: `track+0x80 = operand << 8`; zeroes the volume-fade counter `+0x82`; dirty `0x03`.
* `A8` Expression: signed operand `<< 23` written into the `+0x44` accumulator (whose high u16 is
  the current expression); clears fade counters `+0x86/+0x88`; dirty `0x03`.
* `A9` ExpressionFade: `+0x86 = length` (0 => 0x100);
  `+0x48 = ((target << 23) - (+0x44 & 0xFFFF)) / length` (signed division); the tick adds `+0x48` to
  `+0x44` and sets dirty `0x03` when the high byte changes.
* `AA` Pan: `+0x8C = ((operand + 0x40) & 0xFF) << 8` — a bipolar pan byte (0x40 = centre) stored in
  the high byte; clears the pan-fade counter `+0x8E`; dirty `0x03`.
* `AB` PanFade: `+0x8E = length`, `+0xE2 = (targetPan<<8 - (+0x8C & 0xFF00)) / length`; tick adds
  `+0xE2` to `+0x8C`, dirty `0x03`.
* `FE 12` VolumeFade: reads duration and target volume, sets `+0x82` and `+0xDA` (see 3.2).
* `FE 19` ExpressionFadePerNote: variant of A9 that re-applies the expression fade at each note
  start.

### 6.8 ADSR edits `AD..B3`, `B7`, `BB`, `BF` `[READ-FROM-CODE]`

The track's ADSR1/ADSR2 (`+0x106`/`+0x108`) are normally composed from the instrument region and the
articulation record at note start (3.5). The ADSR commands patch those u16 fields directly and set the
matching dirty bits so the voice is re-programmed:

| op | field | notes |
|---|---|---|
| AD | ADSR1 attack-rate byte (bits 8..14) | dirty `0x6600` |
| AE | ADSR1 decay-rate (bits 4..7) | dirty `0x6600` |
| AF | ADSR1 sustain-level (bits 0..3) | dirty `0x6600` |
| B7 | ADSR1 attack mode (bit 15) | |
| B1 | ADSR2 sustain rate | dirty `0x9900` |
| B2 | ADSR2 release rate | dirty `0x9900` |
| BB | ADSR2 sustain mode | |
| BF | ADSR2 release mode | |
| B0 | convenience: AE then AF with the two operands | `0x8001DB40` calls `0x8001D5E8` and `0x8001D61C` |
| B3 | ResetAdsr: clears the edits (reverts to the region/art values) | |

### 6.9 Reverb `C2`/`C3`/`FE 02`/`FE 03` `[READ-FROM-CODE]`

* `C2` ReverbOn: ORs the track bit into `player+0x40` (BGM) or `0x80075028+0x20` (SE player) and sets
  a global "reverb state dirty" bit (`*(u32*)0x80077288+8 |= 0x100`). `C3` clears the bit.
* `FE 02` ReverbDepth: `player+0x48 = (b1 << 20) | (b0 << 12)` (20-bit depth, 12 fractional bits).
  If the reverb unit is active (`*(u32*)0x80074F18 != 0`) the handler sets a fixed 0x30-tick glide:
  `player+0x5A = 0x30`, `player+0x4C = (target - (current & 0xFFFFF000)) / 0x30`; otherwise the new
  depth is applied directly and the glide counter is cleared.
* `FE 03` ReverbDepthFade: b0 = duration (0 => 0x100) -> `player+0x5A`; b1/b2 = 20-bit target ->
  `player+0x4C = (target - (player+0x48 & 0xFFFFF000)) / duration`.
  The reverb itself is the 24-voice EON mask (`C2`/`C3`); the reverb *preset* is not chosen by
  sequence opcodes in FF8 (the sequences only change depth). The reverb coefficients
  themselves are a table of PSX presets in the image (FF7's driver has the same seven-preset table;
  FF8's is at the address range reported in the FF7 doc — see open questions for the FF8 address).
* `CB` ResetVoiceEffects calls NoiseOff + PitchModOff + ReverbOff (0x8001DC64), so it is the "clear
  all voice-effect masks" command.

### 6.10 Noise, pitch modulation, side chains, E0 `[READ-FROM-CODE]`

* Noise: `C4`/`C5` OR/clear the track bit in the player's noise mask (`player+0x3C` BGM /
  `0x80075028+0x1C` SE) and set the "noise dirty" flag (`0x110` in `0x80077288+8`). `AC` sets the
  noise clock (bits 7..6 mode, bits 5..0 value; absolute or relative, modulo 0x40). `CE` NoiseOnDelay
  (`0x8001DB7C`) calls **C4 NoiseOn immediately**, then stores `operand+1` (0 => 0x101) in
  `track+0xD0`; the per-tick block at `0x800152C8` decrements `+0xD0`, and when it reaches 0 it
  **XORs** the track bit in the player's noise mask (`player+0x1C` for the alternate player's
  state block) and raises the global "noise dirty" flag `0x110` -- i.e. it turns noise back off
  after the delay. `CF` NoiseDelayToggle (`0x8001DBC0`) sets the same `+0xD0` countdown **without**
  enabling noise first: if the noise bit was on, the expiry turns it off; if it was off, the XOR
  turns it on. So CE = "noise on, off after n", CF = "toggle noise after n".
* Pitch modulation: `C6`/`C7` OR/clear the pitch-mod mask (`player+0x44` / `0x80075028+0x24`) and
  set a flag (`0x100`); `D2` PitchModOnDelay
  (`0x8001DBF0`) calls **C6 PitchModOn immediately**, then stores `operand+1` (0 => 0x101) in
  `track+0xD2`; the per-tick block at `0x8001533C` decrements `+0xD2`, and at 0 **XORs** the track
  bit in the player's pitch-mod mask (`player+0x44`) and raises the global flag `0x100` -- the
  delayed auto-off. `D3` PitchModDelayToggle (`0x8001DC34`) sets the same `+0xD2` countdown without
  enabling pitch-mod first (delayed toggle). Pitch-mod is the SPU's per-voice PMON bit (voice N
  modulates voice N+1). Both unused by the retail set.
* Side chains: `D4`/`D5` set/clear flag bit `0x10` ("pitch side chain on"), `D6`/`D7` set/clear bit
  `0x20` ("pitch-to-volume side chain on"). Their actual audio effect would be in the layer that
  consumes those bits; the note path and the LFO path read them in the voice-resolution code
  (`0x80015668`-adjacent). `[INFERRED: names follow FF7's command list; exact modulation routing
  unverified]`
* **Alternate volume/pan parameter path** (FE 0E/0F, FE 17/18) `[READ-FROM-CODE]`: the per-side
  volume computation has a second copy at `0x80015D40..0x80015E38` which is used when
  `track+0x24 & 0x200` is set. That copy takes its volume from the high byte of `track+0xDE`
  (written by `FE 0E`/`FE 0F`) instead of `+0x80`, and adds `track+0x6A` (written by `FE 17`/`FE 18`)
  to the pan position. `FE 17` also calls ReverbOn. All four are unused by the retail census, so
  their musical purpose is [INFERRED] as the FF8 equivalent of a secondary/alternate voice layer's
  volume and pan balance. Nothing in the PSF set uses `track+0x24 & 0x200`.
* `E0` sets flag bit `0x10000` on the track. No consumer of that bit was found in the functions
  mapped here. `[UNVERIFIED]`

### 6.11 Overlay/alternate voice — **not present as an opcode in FF8's V3.1 BGM player**

FF7 used `0xF4..0xF9` for overlay voice / alternate voice features (docs/10 §10.15,
`docs/21-akao-overlay-voice-research.md`). In FF8's VERSION_3_1 opcode space those byte values are
inside the note-with-explicit-duration range `0xF0..0xFD`, and `0xF4..0xF9` therefore cannot be
overlay commands. The FF8 driver's "second voice layer" is instead a **second sequence player**
struct (`0x80073CA8`, track-array pointer `0x80073C34`, per-player state `0x80075028`) that the tick
runs alongside the BGM player (`0x8001AA28(...,1)`) and that has its own voice-sync pass
(`0x800164D8`). `FE 0B` is the only BGM command that calls into the SE/alternate voice API: the handler
`0x8001DD1C` reads two u16 relative targets, fills a context block at `0x80074EE8` with
`{0, 0, pan = track+0x8C>>8, expression = track+0x44>>23}` and calls `0x80017AAC` (the SE
voice-start routine). Its shape -- two pointers plus the track's current pan and expression -- is a
**sound-effect/extra-voice trigger**; it is unused by the retail FF8 set, so the exact meaning of the
two targets is not observable and the name is `[INFERRED]`.

**Consequence for the project:** the FF8 driver does not need FF7's overlay-voice machinery; the
"overlay" concept from FF7 PSFs does not map. If a FF8 song sounds layered, the layer comes from
either (a) the song's own tracks doubling notes, (b) the drum path, or (c) the alternate player.

---

## 7. Timing

### 7.1 Tick source and tick rate `[READ-FROM-CODE]` + `[MEASURED]`

Per frame (`0x8001AD90`):

```
counter = 0x80042634()                       ; frame/vsync counter from the game library
delta   = counter - *(u32*)0x80072F60        ; frames since the previous call (0..8 normally)
*(u32*)0x80072F60 = counter
acc     = *(u32*)0x80072F68                  ; fractional tick accumulator
if (delta != 0 && delta < 9) {
    step = delta << 2                         ; 4 "sub-ticks" per frame
    if (acc < step) { ticks = (step - acc) + 1; ... }   ; else acc = acc % step; ticks = 1
} else ticks = 1
loop ticks times:
    *(u32*)0x80072F68 = acc + 1
    ... voice sync + sequencer tick + alternate player ...
```

The observed tick rate for `102 Balamb Garden` is ~4.07 ticks/frame, which is the `delta << 2`
sub-tick rate: **the driver's nominal music tick rate is 4 ticks per video frame = 240 ticks/second
at 60 Hz**, with a fractional accumulator to smooth it (the song's tempo still decides the *musical*
tick length — the 4-per-frame loop is the driver's update rate, and the sequencer advances tracks only
when their `track+0x62` counters expire). `[INFERRED: 4/frame is the nominal driver rate; the
"--" parts of the accumulator arithmetic in the else branch are not fully decoded]`

### 7.2 Tempo `FE 00` and tempo fades `FE 01` `[READ-FROM-CODE]`

* `player+0x20` is a fixed-point tempo: `FE 00` writes
  `player+0x20 = ((b1 << 8) | b0) << 16`, so the u16 at `player+0x22` is the tempo value.
* `player+0x5C` is the tempo-fade duration in ticks; `FE 00` clears it. The per-tick code
  (`0x8001AB9C..0x8001ABE8`) decrements it and adds the step `player+0x24` to `+0x20` while it is
  nonzero, so tempo changes glide over the fade length.
* `FE 01 TempoFade`: operand 0 = duration (0 => 0x100), operands 1..2 = the target tempo bytes; the
  handler computes `step = (target - current) / duration` (signed) into `player+0x24`.
* The value read by the FF8 tick is `lhu player+0x22` (`0x8001AA68`), and the tick accumulator adds it
  every frame: `player+0x28 += tempo; tick when the 16-bit accumulator carries`.
  So the musical tick rate is `tempo * 60 / 65536` ticks per second for a raw tempo `t`; the observed
  ~4.07 ticks/frame implies the raw tempo for `102` is in the `0x1100`-range, which is the range the
  FF8 sequence files use (`docs/63` has the per-song tempo census).
* `0x8007286` is a byte that scales the tempo step before it is added (0 = no scaling; <0x80 increases
  by `step*value/128`; >=0x80 takes `step*value/256`). It behaves like an external "music speed"
  setting; no sequence opcode writes it. `[INFERRED; consumer: 0x8001AA34..0x8001AA94]`

### 7.3 Time signature / measure `FE 15`, `FE 16` `[READ-FROM-CODE]`

`player+0x68` is the measure length in ticks and `player+0x6A` the running measure counter
(`0x8001AC04`: if `+0x68 != 0`, increment `+0x6A`; when it reaches `+0x68`, do the measure bookkeeping
and reset). `FE 15`/`FE 16` set these. The provider's AKAO monitor reads a similar `beat/tick/
measure` triple from RAM at `counter_base`/`+2`/`+4`/`+6` (see
`PSF-SPU-Player\source\src\providers\psf2_provider_audacious.cc`); that is the *only* externally
observable timing structure and it matches this layout (`+0x68` length, `+0x6A` counter, `+0x64`
beat count read as u16 at `counter_base+4`).

### 7.5 Where the last 4.17% lives: the driver is exact-240, the emulator clock is 25/24 fast
`[MEASURED]` + `[READ-FROM-CODE]`

This closes the "240 vs 250 Hz" item of docs/63 §63.8.2 and docs/65 U-23.

**Question.** The external evidence is that the driver programs RCnt2 itself: `SetRCnt(2, 0x44E8,
0x1000)` at `0x80014CA0` -> reload 17,640 counts at PSCL/8 = 4,233,600 Hz = 240.000 Hz, exactly.
With tempo 18,569 that predicts 240 x 18,569 / 65,536 = 68.000 musical ticks/s, but PSF-SPU-Player
measures ~70.85/s (+4.17%). Which side is wrong?

**Method.** The argument tracer (`scratch/ff8/driver/ff8_pc_trace`, args mode) was extended so every
voice-0 time marker carries the rendered `sample_pos`, and the PSF-SPU-Player core was instrumented
(trace-only counters, no code paths changed) to count: RCnt2 IRQ events, `psx_hw_slice()` calls,
`psx_hw_runcounters()` calls, `psx_hw_frame()` calls, and the provider's render iterations / emitted
samples. Watched PCs: `0x8001AD60` (timer callback entry), `0x8001AA6C` (raw tempo operand in `a0`),
`0x8001AA9C` (post-scale step in `a0`), `0x8001AAD8` (musical-tick carry path). Runs: 5 s and 3 s of
102 Balamb Garden, 44,100 Hz.

**Driver-side arithmetic — exact 240:**

* `a0` at `0x8001AA6C` (raw tempo) = **18,569** (`0x4889`) in 1,226 of 1,231 sampled sub-tick calls; the
  other 5 are the boot value `0xFFFF`, sampled before `FE 00` runs.
* `a0` at `0x8001AA9C` (step after the optional scaling at `0x8001AA74..0x8001AA94`) = **18,569 in all
  1,231 calls**: the `*(u8*)0x8007286` scale factor is 0 during PSF playback, so the
  `tempo + tempo*scale>>7` path is never taken. No hidden scaling factor exists.
* Carry events / callbacks = (352 - 5) / (1,227 - 5) = 347/1,222 = **0.28396** vs 18,569/65,536 =
  **0.283345** — the 0.2 % difference is the +/-1 edge of the integer carry, i.e. one raw tempo add
  per callback and a carry threshold of exactly `0x10000`.
* Sub-tick calls / callbacks = 1,231/1,227 = **1.003**: the delta/catch-up path (`s6 = f(delta, acc)`)
  normally runs exactly one sub-tick, so one `0x8001AA28` call per RCnt2 overflow.
* Therefore the driver's own conversion is **240.000 x 18,569/65,536 = 68.0004 musical ticks/s**, i.e.
  **62,258 timer counts per musical tick** — exactly the 240-model (matches the model figure 62,259.3).

**Emulator-side measurement — the artifact:**

* Timer callbacks and raw RCnt2 IRQ events agree exactly (729/729 in the 3 s run), so the HLE BIOS is not
  double-dispatching the handler.
* The emulator's own counter code (`psx_hw_runcounters`, `root_cnts[i].count += 768/8` per slice vs target
  17,640) makes the IRQ rate **exactly 240 Hz in slice time**. The observed callback counts per 1/60 s mark
  window are 4 in 283 windows, 8 in 11 and 7 in 1 (plus 5 startup windows with 0): the high windows contain
  *two* video-frame boundaries, because one 735-slice video frame is only 706.1 rendered samples on the fast
  slice clock. That is the expected pattern for an exact-240 timer sampled on a 25/24-fast slice clock — it
  is not evidence of a wrong timer.
* Emulator accounting over the 3 s run: **137,831 `psx_hw_slice()` calls for 132,300 output samples =
  1.041805 CPU slices per sample** (25/24 = 1.041667, +0.013 %). `psx_hw_runcounters()` per slice = 1.0;
  `psx_hw_frame()` = 62.35/s, i.e. 735 slices per frame.
* Consequence: the emulated PlayStation advances 25/24 CPU time per rendered audio second. Measured over
  steady-state windows (after the ~0.5 s startup, e.g. marks 30..299 and 120..299 of the 300-marker 5 s
  run): **249.5 timer callbacks/s and 70.85 musical ticks/s**, against 240.0 and 68.0 nominal (+3.96 % and
  +4.19 %), with 1.0401 CPU slices per output sample. Timer counts per musical tick = 4,233,600/70.85 =
  **59,754** — numerically identical to the reference player's 70.85/s and 59,754.5 counts/tick. The whole
  anomaly is the 25/24 slice rate; the driver contributes nothing.
* The mechanism is visible in a per-block render log: the 4,096-frame render blocks alternate between
  **4,096 slices -> 3,675 emitted samples** and **3,989 slices -> 4,096 emitted samples** (steady average
  8,085 slices / 7,771 samples = 25/24). It is a block/frame boundary accounting effect in the audacious
  provider loop (`audacious_run_cpu_for_output_sample` + `SPUasync(384)`): the slice clock runs at
  735 slices per video frame while sample production is chunked at 384 cycles and accumulated
  (`SPUasync`: `ttemp += cycles; dosampies = ttemp/384`), and 4,096 = 5 x 735 + 421, so the two
  accumulators re-phase every block and the loop runs extra CPU slices per emitted sample.

**Verdict.** The AKAO driver is exact-240: raw tempo 18,569 added once per RCnt2 overflow, carry at
`0x10000`, no tempo scaling, one callback per 1/240 s. The last 4.17 % is **not** an FF8 timing fact — it
is a **25/24 clock artifact of the emulator/player shell** (1.040-1.042 CPU slices per output sample,
measured directly), and the same experiment reproduces the reference player's 70.85 ticks/s and 59,754
counts/tick exactly once the startup transient is excluded.

**Consequences for the project.** (a) Do not rescale FF8 tempo by 24/25 anywhere; the tempo operand and
the 240 Hz timer are the truth. (b) For any measurement in PSF-SPU-Player, divide observed tick rates by
25/24, or drive the emulator from emitted samples (fix the provider loop so one loop iteration emits one
sample) before comparing against wall time. (c) Oracle calibration cannot "fix" this from FF8 data; it is
a shell bug.

**Still ambiguous.** Why the provider loop nets exactly 25/24 rather than phase noise around 1.0 (the
24-vs-25 spill in the `SPUasync` 384-cycle accumulator is the likely arithmetic, but only the net ratio
was measured, not that mechanism). The release GUI player uses the same provider code, so it is expected
to play FF8 at the same +4.17 %.


---

## 8. Tables

### 8.1 Note duration table — `0x800517D8` (u16[11])

`192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4` — identical to the FF7 table (`docs/10` §10.2) and to
Capstone-decoded literals in the executor (the `/11` magic `0xBA2E8BA3` is also used at
`0x8001BC74` and `0x8001BDA4`). `[READ-FROM-DATA]`

### 8.2 Pitch table — `0x800517F4` (u32[12])

`0x1000, 0x10F3, 0x11F5, 0x1306, 0x1428, 0x155B, 0x16A0, 0x17F9, 0x1966, 0x1AE8, 0x1C82, 0x1E34`
— 12-TET in SPU pitch units with ratio 2^(1/12), used by the pitch calculator `0x8001B690`.
`[READ-FROM-DATA]` Cleared after the table: bytes `A0 A0 A0 A0` (padding), then the FF8
transposition tables at `0x80051824`.

### 8.3 Command length tables

* `0x800516F8`, 96 bytes, index `opcode-0xA0`, **total bytes including opcode**; `0` = handled by the
  lookahead scanner (A0, C9, CA, CB, CD, D1, DB). Section 4.3/4.5. `[READ-FROM-DATA]`
* `0x80051758`, 32 bytes, index = `0xFE` sub-opcode, **payload bytes after the 0xFE+sub byte**.
  `[READ-FROM-DATA]`
* Immediately before `0x800516F8` is a run of `0x77` bytes (`0x800516EA..0x80051717` is not a clean
  start; the length table starts at 0x800516F8). The `0x77` pattern is a separate per-opcode byte
  table not used by the executor or scanner paths mapped here. `[UNVERIFIED]`

### 8.4 LFO shape tables — pointer table `0x80052258` (16 u32), data `0x80051A54..`

The **shape operand of B4/B8/BC indexes a 16-entry table of i16 waveform streams**. Table format:
a sequence of signed 16-bit amplitudes, one per LFO step; the stream ends with a control record
`[0]=0, [1]=0, [2]=N`, where N is a **relative word offset** to the next sample (negative for a
loop back). The LFO advance code (`0x800156CC..0x800156FC`, `0x80015790..`, `0x80015830..`) detects
that record and adds `2*N` to the pointer.

Shape pointers `[READ-FROM-DATA]`:

```
0: 80051A54   1: 80051A6C   2: 80051A78   3: 80051A8C
4: 80051A98   5: 80051AAC   6: 80051AB8   7: 80051BF8
8: 80051D24   9: 80051DAC  10: 80051C4C  11: 80051CF4
12: 80051DD4  13: 80051FDC 14: 800521E4  15: 8005223C
```

**Comparison with this project's published FF7 `LFO_FORMS[]`:** `lfo_compare.py` parses
`core/include/akseq/play/lfo_forms.h` and compares value-by-value. Result:

* **shapes 0..12 are the same forms** as the published FF7 `LFO_FORMS[0x00..0x0C]` (exact value
  matches for shapes 1,2,3,4,5,6,7,8,9,10,11,12; shape 0 differs only by one leading `0x1FFF`
  sample, i.e. an off-by-one start between the published transcription and this build);
* shape 6 = `FORM_06` (the sine-with-ramp, 160 samples) — the form 976/1077 FF7 vibrato events use;
* shape 12 = the 256-entry pseudo-random form (`FORM_0C`, 259 samples);
* **shapes 13, 14, 15 are FF8-only** and are not in the published FF7 table (13 is another
  260-sample stream, 14 a 44-sample symmetric form, 15 a 400-sample stream). They are candidates for
  FF8's extra waveform forms; `[UNVERIFIED]` which index maps to which musical shape.

So 8Cetra's existing `lfo_forms.h` implementation is **directly reusable for FF8 shapes 0..12**; only
13..15 need new data.

### 8.4.1 Pan-law and gain tables `[READ-FROM-DATA]` + `[READ-FROM-CODE]`

The two tables that turn a track's volume/expression/pan state into the two SPU voice volumes sit
immediately *before* the LFO forms, so the data region is contiguous:

| address | size | content |
|---|---|---|
| `0x80051824` | 48 bytes | 4 overlapping 12-byte signed key-adjust windows (see 8.5); `FE 1C` selects a byte offset into this |
| `0x80051854` | 512 bytes | **pan law**, 256 signed 16-bit entries: left gain `panLaw[p]`, right gain `panLaw[p ^ 0xFF]`, p = pan position 0..255. Entry 128 (`0x80051954`) is centre and is also the mono-path gain |
| `0x80051A54` | .. | the 16 LFO shape streams from 8.4 |

The volume composition chain (`0x80015668` head and the `0x800158D0` / `0x80015D40` copies):

```
gain   = ((track+0x80 volume) >> 8) * (s16) track+0x44-high-word(expression)  >> 7
gain  +=  (s16) track+0xF0   (tremolo offset)
pan   =  ((track+0x8C pan) >> 8) + (track+0xF2 pan-LFO offset) + 0x80     ; 0x80015Dxx also adds track+0x6A
VOL_L =  (gain * panLaw[pan & 0xFF]) >> 15                                 ; -> track+0x10C
VOL_R =  (gain * panLaw[(pan & 0xFF) ^ 0xFF]) >> 15                        ; -> track+0x10E
if (*(u32*)0x800728C & 2)   ; stereo/mono global flag
    VOL_L = VOL_R = (gain * panLaw[128]) >> 15
```

The per-side values are stored in the track's register cache (`track+0x10C`/`+0x10E`) and written to
SPU `0x1F801C00`/`0x1F801C02` by the flush `0x80014E50(voice, volL, volR, track+0x10A)`, which
applies the **region volume** as a final scale: `SPU VOL = ((s16)VOL * regionVol) >> 7` when
`regionVol != 0`, and an unchanged `VOL & 0x7FFF` when `regionVol == 0` (0 means 1.0). So:

```
final SPU volume = panLaw[pan] * (volume * expression >> 7 + tremolo) >> 15
                   * regionVolume (0 => x1) >> 7
```

with every value masked to 0x7FFF at the SPU write. This closes docs/64 §11 item 7.

### 8.5 Transposition tables — `0x80051824` (12 signed bytes each)

Reached only via `FE 1C` (selector operand) and read at note start as
`key += (s8)(table[key % 12])`. The first table (`0x80051824`) starts
`FF 00 00 00 00 FF 00 FF 00 ...` = mostly 0 with -1 entries, i.e. a small rotation. Dump with
`handler_summary.out`/`dump_tables.py`; the full set of tables is contiguous and selector-bounded by
the song data. The region is exactly `0x80051824..0x80051853` (48 bytes, immediately before the
pan-law table); the four 12-byte windows are:

```
+0x00:  0  0  0 -1  0  0  0  0 -1  0 -1  0
+0x0C:  0  0  0 -1  0  0  0  0 -1  0 -1  0
+0x18:  0 +1  0  0  0  0 +1  0 +1  0  0  0
+0x24:  0 +1  0  0  0  0 +1  0 +1  0  0  0
```

and the retail operands are 2, 9 and 11, i.e. **unaligned windows** of this byte array -- the
selector is a raw byte offset, not a table index. `[READ-FROM-DATA]` `[UNVERIFIED: how many tables exist — the selector operand's
range in the census has not been cross-checked here]`

### 8.6 Voice priority table — `0x80073CB0` (24 x 8 bytes)

See 3.3/5.4. Not an image table: initialised by BSS clear and by the library.

### 8.7 String constants / provenance

`[READ-FROM-DATA]` from the appended patch region and the base image:

* `"dummy"`, `"FF8PATCH.EXE"`, `"Final Fantasy 8 psf driver v1.0"` at `0x800B0000`;
* `"PSF_DRIVER_INFO:"` descriptor at `0x800B0143`, containing the stub base/entry/version/checksum
  and the overlay base `0x80100000`;
* the checksum computed by the stub is `0x10579AF0` over `0x800B0000..0x800B8000`;
* the base image is the US release executable (`SLUS_008.92`, menu overlay names, `CdInit`, etc.);
* `"AKAO"` magic at the three sample-collection headers and at every sequence.

### 8.8 Sound-library data area

The initialised data used by the low-level layer sits in `0x80050F00..0x80052A00`
(duration/pitch/length/LFO/handler tables) and `0x8005xxxx` for the PSY-Q SPU mirror
(`0x8005669C` points at the 16-byte-per-voice SPU register shadow used by `0x8003E4C4`). The
sequencer's tables are all in the `0x80051xxx-0x80052xxx` window; the handler code is
`0x8001C280..0x8001DF50`; the voice layer `0x80015000..0x80019200`; the sound API and bank loader
`0x80012C00..0x80015000`; the boot patch `0x800B0000..0x800B0800`.

---

## 9. Verification summary — what the map rests on

| Claim group | How it was checked |
|---|---|
| Boot path and bank load order (`0x800B0088` -> sound init -> two shared collections -> song collection -> sequence) | static reading of the boot hook plus the game's sound API, cross-checked against the PSF-SPU-Player run (music plays from the pre-baked overlay) |
| Event executor `0x8001BAA8` and the lookahead `0x8001B1F4` | disassembly + the independent census's zero-unknown byte-exact walk over all 83 sequence payloads (docs/63) |
| Opcode table `0x80052698`, FE table `0x80052818`, length tables `0x800516F8`/`0x80051758`, delta table `0x800517D8` | read out of the image; the census's decoder uses them and consumes every track byte exactly, which a wrong width or entry count could not survive |
| Allocator `0x80015FE0`, steal `0x80015F4C`, reset `0x80016280`, priority sampler `0x8003E4C4` | disassembly of each, plus the dynamic traces (all 24 voices used, unpressured tracks keep a voice, key-ons land on still-releasing voices under pressure — docs/63 §63.6) |
| Track/voice/player struct offsets | read from the code paths that use them, plus a full store-watch for `track+0xF4` (only init/stop/allocator/steal write it) |
| Voice-to-track resolution, dirty-flag flush, per-track SPU cache | read from `0x800150A8` and the voice layer, consistent with the trace's register writes |
| Instrument/collection layouts | see docs/62 (driver transcription + trace SSA/LSA validation) |
| FF7-vs-FF8 table comparison | `ff7_compare.py`, `ff7_fingerprint.py`, `lfo_compare.py` in `scratch/ff8/driver/`; the opcode block A0..CF and the delta table match FF7 exactly, the version-specific tables differ |
| LFO shapes | shapes 0..12 match the project's published FF7 `LFO_FORMS`, so `lfo_forms.h` is reusable; shapes 13..15 are FF8-only (docs/61 §61.6) |

## 10. Cross-references

* `docs/10-akao-driver.md` — the FF7 driver this one is an extension of; read §10.2-10.5 for the semantics FF8 keeps.
* `docs/61-ff8-akao-driver-reference.md` — the synthesis: container, banks, sequence language, allocator, FF7 comparison.
* `docs/62-ff8-bank-and-sample-format.md` — the data side of the same driver (instrument sets, articulations, sample collections).
* `docs/63-ff8-sequence-opcodes-and-effects.md` — the behavioural census that this code map's tables decode.
* `docs/archive/65-ff8-implementation-plan.md` — the plan that uses this map.
* `docs/66-ff8-external-references.md` — external sources and the FF7 `Code_Map` comparison.

## 11. Open items

### 11.1 Closed this pass

| item | verdict | evidence |
|---|---|---|
| Second-player voice indexing (docs/65 U-20) | **CLOSED**: `track+0xF4` is always a **global** voice index 0..23 for both players; the alternate player's array (`0x80072F70`, 12 slots, pointer `0x80073C34`) is merely pre-seeded with 12..23 and uses the same allocator/table | 0x80014B48-0x80014B98 init; 0x80016600 allocator call with `a0 = *(0x80073C34)` |
| `D2`/`D3` | **CLOSED**: D2 = pitch-mod on with delayed auto-off (`+0xD2 = n+1`, 0=>0x101); D3 = delayed toggle of the pitch-mod mask, does not enable it | 0x8001DBF0 / 0x8001DC34; per-tick 0x8001533C |
| `DD`/`DE`/`DF` | **CLOSED**: they are **depth** fades (vibrato depth `+0xAA`, tremolo depth `+0xBC`, pan-LFO depth `+0xCA`), not rate fades | 0x8001CF6C / 0x8001D0D0 / 0x8001D1F0; per-tick 0x800153B0 / 0x800154A8 / 0x80015578 |
| `FE 1C` table meaning | **CLOSED**: a per-pitch-class semitone correction table selected by a raw byte offset; `key += (s8)*(0x80051824 + operand + key%12)`. Retail operands 2, 9, 11. Not used by `FE 07` | 0x8001DEE0; 0x8001BE48; table at 0x80051824 |
| `FE 07` condition source | **CLOSED (premise corrected)**: `FE 07` compares the **u16 at `player+0x60`** against its operand, not `player+0x38`; no writer of `player+0x60` exists in the driver, so in a PSF (BSS zero) it is 0 and the branch is taken unless the operand is 0 | 0x8001C604; scanner 0x8001B340 |
| Unused `FE` sub-ops | **CLOSED**: `0B` = SE/extra-voice trigger (two pointer targets + pan/expression -> 0x80017AAC); `0C`/`0D` = reserved skip/no-op; `0E`/`0F` = secondary volume `+0xDE` set/fade; `13`/`1F` = End alias; `17`/`18` = pan-offset `+0x6A` set/fade + ReverbOn; `1A`/`1B` = **real cut-suppression (legato) on/off** | see 4.4 rows with handler addresses |
| `FE 19` unit | **CLOSED**: per-note. Operands = (start expression s8 <<23, length ticks 0=>256, end expression s8); stashes `+0x58/+0x88/+0x5C`, note start copies them into `+0x44/+0x86/+0x48`, so the fade restarts every note | 0x8001C7C4; 0x8001BEB0-0x8001BED4 |
| Region-volume rule | **CLOSED**: per-side volume = panLaw(pan) * (volume*expression>>7 + tremolo) >> 15 (table 0x80051854, mono flag 0x800728C bit 2 -> centre entry); region volume `track+0x10A` is applied at the SPU write by 0x80014E50 as `(vol*regionVol)>>7`, with 0 = no scaling | 0x800158D0/0x80015D40 blocks; 0x80014E50; 0x80014FFC |
| Steal-path register list | **CLOSED**: `0x80014FFC` re-programmes VOL_L, VOL_R, PITCH, SSA, ADSR1, ADSR2, LSAX (repeat address) and clears the dirty word; nothing of the victim survives | 0x80014FFC |
| Allocator tie-break exactness | **CLOSED**: free = priority exactly 0; free scan lowest index; steal = strictly smallest signed priority, lowest index on ties; 0x7FFF never stolen | 0x80015FE0; 0x80015F4C (`slt`) |
| D0/D1/CD no-ops | **CLOSED** (previous pass): literal `jr $ra; nop`; the legato function is `FE 1A`/`FE 1B` | 0x8001D4F0/0x8001D4F8/0x8001D500; 0x8001C854/0x8001C868 |

### 11.2 Still open (code map)

1. **`track+0x24` bit `0x200`** -- selects the alternate volume/pan path (secondary volume `+0xDE`,
   pan offset `+0x6A`) but no writer of that bit was found in the sequence handlers or the note path
   (it is probably set by the SE voice layer / alternate player init). `[UNVERIFIED]`
2. **`E0` (flag `0x10000`)** -- no consumer found; the census never uses it. `[UNVERIFIED]`
3. **`D4..D7` side chains (`0x30` bits `0x10`/`0x20`)** -- set/clear verified; the audible routing
   (what the "side chain" actually modulates) is not located. `[INFERRED names only]`
4. **Vibrato offset asymmetry** -- the vibrato application doubles a non-negative pitch offset
   (`0x80015744..0x80015748`) and not a negative one; the reason (unsigned pitch field vs intended
   asymmetry) is not established. `[UNVERIFIED]`
5. **Vibrato persistence** -- no VibratoOff is used by the retail set and the intended reset point is
   not established (docs/63 §63.11 item 3). `[UNVERIFIED]`
6. **`track+0x24`, `+0x68`, `+0x6C`, `+0x2C`..`+0x3C` player-area residue** -- a few player/track
   words are read but their writers were not found; none is needed for playback modelling.
   `[UNVERIFIED]`
7. **Timing calibration 240 vs 250 Hz** -- the driver's sub-tick rate is `delta << 2` per VSync frame
   and the musical tick is gated by the tempo accumulator; whether the emulator's 60 Hz VSync is
   60.0000 or 59.94 (and how the PSF length tags were authored) is an oracle-calibration item, not a
   code fact (docs/63 §63.8.2). `[UNVERIFIED at the emulator level]`
8. **Reverb preset selection** -- sequences only set depth; which code selects the PSX reverb preset
   (and the preset table address in the FF8 image) was not located. `[UNVERIFIED]`

---
