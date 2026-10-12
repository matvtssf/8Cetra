# FF5 AKAO V3 research instruments

These are the tools the FF5 round built to reverse-engineer Final Fantasy V's sound driver, kept
**committed** rather than in `scratch/`. Read this before changing anything here.

## Why this directory exists

`scratch/` is gitignored (`.gitignore:54`). The whole FF5 research effort lived there, which meant
**the entire instrument suite was in no commit at all** — a clean checkout or a `git clean` would have
destroyed it, and with it the ability to reproduce any number in `docs/44`.

That was found the hard way: an agent fixed a real defect in the interpreter, verified it, and then
noticed its own fix was untracked and one `git clean` from vanishing. A research instrument that
cannot be re-run makes every measurement it produced unfalsifiable. So the durable half moved here.

**This mirrors `tools/dis6502.py`**, which is committed for the NES research for the same reason.

## What is here

### `trace/spc700run.py` — a validated SPC700 interpreter with a DSP write trace

**109 checks, 0 failures.** Four deliberate-break modes prove the suite can fail
(`--break adc_nocarry`, `table_f8`, `shift_no_carry`, `timer_rate`); the suite exits 2 if a break is
injected and nothing fails, so it cannot pass vacuously. Deterministic, and runs 5.3–5.5 emulated
seconds per wall second.

```
python tools\ff5\trace\tests_spc700.py          # 109 checks, 0 failures
python tools\ff5\trace\spc700run.py --spc "FF5SNES\103 Four Valiant Hearts.spc" --seconds 2 --stats
```

CLI: `--spc`, `--seconds/--cycles/--steps`, `--note-ons`, `--boot {snapshot,ipl}`, `--entry`,
`--entry-x`, `--dsp-trace FILE` (CSV: cycles,clocks,pc,reg,voice,value), `--dsp-regs`,
`--aram-watch LO-HI`, `--aram-trace FILE`, `--no-irq`, `--stats`, `--json`, `--dump-zero-page`,
`--disasm LO-HI`, `--port-trace`.

> **THE FILE IS GENERATED. DO NOT EDIT `spc700run.py` DIRECTLY.**
> `_assemble.py` rebuilds it from the `_*.py` parts and **replaces the named methods from
> `_METHODS.py`** — and `step` and `run` are both in that list. An edit to `spc700run.py` alone is
> reverted by the next assembly. Edit the part, then re-assemble, then confirm idempotence by running
> `_assemble.py` again and checking the file is byte-identical (expected sha256
> `da8305d77b793feb`, 76,295 bytes).

Only the build inputs actually needed to reproduce `spc700run.py` are committed here. The round's
one-off probe scripts (`_iso*.py`, `_why*.py`, …) were diagnostic scaffolding and are deliberately not
carried over; recover them from the session if a specific measurement needs re-deriving.

### `driver/` — the disassembler, the annotated listing, and an independent decoder

* `spc700dis.py` — the SPC700 disassembler. **It had four wrong opcode lengths**
  (`$5E`=3, `$F8`=2, `$F9`=2, `$FC`=1) which `gen_table.py` inherited; both are fixed, and the byte
  length histogram over all 256 opcodes now matches the published ISA (`{1:75, 2:99, 3:82}`).
* `ff5_driver.asm` — 2,695 instructions, 5,659 code bytes. Decode SHA-256
  `78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5`.
* `ff5_driver_reference.md` — the annotated driver reference.
* `walk.py` — the stream walker, with `--verify`.
* `ff5_image.py`, `tables.py`, `handlers.py`, `xref.py`, `zeropage.py`, `dsp.py`, `dspregs.py`,
  `find_dispatch.py`, `census_probe.py` — the driver's own tables, located **by pattern inside the
  snapshot** rather than hard-coded, which is why they survive across all 68 fixtures.
* The `audit/` files are the **independent** second decoder and ground-truth harness — the thing that
  let two implementations disagree and settle which was right. Keep them independent of `walk.py`.

## Traps recorded in these tools, so nobody re-learns them

* **`8F` encodes `<dp> <imm>`** while assembling as `MOV dp,#imm` — the instruction stream is in the
  opposite order to the assembler source. A disassembler that prints the operand pair as a bare
  `$F1F0` is ambiguous and produced a wrong claim once; the listing now spells both roles out.
* **The `SPC` PC field is at offset `0x25`, not `0x26`.** Byte `0x24` is the version-minor.
* **`--dsp-trace`'s writer PC was off by one** — `step()` recorded it *after* the fetch, so every row
  named the first operand byte instead of the instruction. Fixed, with a regression check that names
  the real `$02FC LSR $BF` site. **A pre-existing check had tolerated the bug** by accepting a range
  of addresses (`in (0x0007, 0x0008, 0x0009)`); it is now exact. That is the lesson: a check loose
  enough to pass for the wrong value is not a check.
* **`TSET1`/`TCLR1` N/Z flags** come from an equality test rather than the operation result. Measured
  as **unreachable in this ROM** — of 59 sites, zero are followed by an instruction that reads N or Z
  — so it is left known-and-open rather than half-fixed in the most-used file here.

## The finding these tools produced, and why it is not a tool bug

The FF5 snapshots **cannot be made to play music**, and that is a property of the fixtures rather
than a defect here. The driver's voice-allocation loop at `$02F1` is a **fixed point**: `dp $02`
starts at `~dp $BA` = `$FF` in all 68 fixtures (`dp $BA = $00` everywhere), saturates to `$00` after
eight shifts, and from then on `ASL $02` keeps the carry clear so `BCC` skips the body forever — while
the exit test reads `dp $BF` bit 3, which only that skipped body could change.

`dp $BA`/`$BB` are the driver's voice-request state, which the game sets when it starts a track. **A
dumper that loads the driver and the song data but never triggers playback leaves them at zero.** So
these are *pre-playback* snapshots: the sequence data is real and intact, and **parsing songs from
them is sound** — but re-running the driver cannot play from them. `docs/44` §5.1.2 records this with
the measurements; the decoder does not depend on execution either way.

## Fixtures

`FF5SNES/*.spc` (68 files) and `FF5SNES/Final Fantasy V (Japan).sfc`. **Both are gitignored and must
never be committed** — see the D9 list in `.gitignore`. `.spc` layout: ARAM at file offset `0x100`,
DSP registers at `0x10100` (128 B), title at `0x2E`, PC at `0x25`. The ROM has **no copier header**
(SHA-1 `e937b54fff99838e2e853697e4f559359aa91fd6`), is HiROM, and the driver copy base is
`ROM offset = 0x4044F + ARAM address` for ARAM `$0000`–`$18FF`.

## Where the findings live

`docs/44-ff5-snes-akao-reference.md` — the reference, with evidence tags (`[V]` verified, `[C]` code
read, `[D]` driver read, `[M]` measured, `[U]` unverified, `[?]` open). Read §5A before trusting any
check in this tree: it lists eight checks that looked like proof and were not.
