# spc700run.py — the SPC700 + DSP trace instrument

A deterministic SPC700 (S-SMP) CPU and S-DSP register-file interpreter that runs the
REAL AKAO driver out of a REAL `.spc` snapshot and records every DSP register write with
the PC that made it. No emulator window, no input, no audio, no wall-clock dependence.

**Status: VALIDATED for instruction semantics, DSP port writes and timer rates.
NOT YET ABLE to measure FF5's modulation, because the 68 shipped snapshots do not carry
the driver to its playback loop. See "The blocker" below — it is a fixture problem, not
an interpreter problem, and it is the single thing that stands between this tool and
task-4's measurements.**

---

## 1. Run it

```powershell
# 1 emulated second of the real driver, with timing and DSP state
python scratch\ff5\trace\spc700run.py --spc "FF5SNES\103 Four Valiant Hearts.spc" --seconds 1 --stats

# dump every DSP write to CSV (cycles,clocks,pc,reg,voice,value,name)
python scratch\ff5\trace\spc700run.py --spc "FF5SNES\103 Four Valiant Hearts.spc" `
    --seconds 1 --dsp-trace scratch\ff5\trace\out.csv

# follow the sequence->RAM->DSP chain: watch writes to a RAM range
python scratch\ff5\trace\spc700run.py --spc "FF5SNES\103 Four Valiant Hearts.spc" `
    --steps 200000 --aram-watch 0x1B00-0x1BFF --aram-trace scratch\ff5\trace\aram.csv

# enter at the driver's init instead of the snapshot PC (see section 5)
python scratch\ff5\trace\spc700run.py --spc "FF5SNES\103 Four Valiant Hearts.spc" `
    --seconds 0.05 --entry 0x0200 --entry-x 0xFF `
    --dsp-trace scratch\ff5\trace\loader_trace.csv

# the validation suite (100 checks)
python scratch\ff5\trace\tests_spc700.py
python scratch\ff5\trace\tests_spc700.py --break adc_nocarry   # must FAIL
```

`--spc` is required; one of `--seconds`, `--cycles`, `--steps` or `--note-ons` selects the
run mode. `--boot ipl` starts from power-on and runs the IPL ROM from the reset vector
instead of restoring the snapshot. `--entry 0x0200` starts at the FF5 driver's
initialisation instead of the snapshot PC, and `--entry-x` sets X first (the init expects
X = `$FF`); see section 5 for why this matters.

---

## 2. Measured validation

Run: `python scratch\ff5\trace\tests_spc700.py` → **100 checks, 0 failures, ALL PASS.**

| what | result |
|---|---|
| Opcode byte-length histogram over all 256 opcodes | `{1: 75, 2: 99, 3: 82}` — matches the published ISA |
| The four opcodes an earlier revision got wrong | `$5E`=3, `$F8`=2, `$F9`=2, `$FC`=1 — all correct |
| Instruction semantics (ADC/SBC/CMP/MUL/DIV/DAA/DAS/XCN/shifts/16-bit) | hand-computed cases pass |
| Hand-assembled ARAM program (addressing, stack, CALL/RET) | passes end to end |
| DSP port writes through `$F2`/`$F3` | KON written, event recorded with writing PC |
| Timer rates vs the published 8 kHz / 64 kHz | one divider tick = 128 clocks (T0/T1), 16 clocks (T2) |
| Real snapshot boot: DIR `$5D`, ESA `$6D`, MVOL `$0C`/`$1C` | still equal the snapshot's boot constants after the run |
| Unknown opcodes encountered | none, in any file tested |

### Falsifiability (the tests must be able to fail)

| injected defect | caught by | result |
|---|---|---|
| `ADC` ignores carry-in | 8 checks fail | caught |
| `$F8` declared 1 byte (the historical defect) | histogram assertion + `$F8` length check | caught |
| `ASL` does not set carry | shift carry check | caught |
| `TIMER_PRESCALE[0] = 32` | 5 timer checks fail | caught |

Reproduce with `python tests_spc700.py --break <mode>`; the suite exits 0 when a break is
injected AND failures are observed, and exits 2 if a break is injected but nothing fails.

### Performance (measured, not estimated)

| file | instructions | emulated seconds | wall seconds | emulated sec / wall sec |
|---|---|---|---|---|
| `103 Four Valiant Hearts.spc` | 60,000 | 0.508 | 0.092 | 5.5 |
| `121 Royal Palace.spc` | 753,152 | 5.002 | 0.953 | 5.3 |
| `107 The Battle.spc` | 59,984 | 0.508 | 0.093 | 5.5 |

**60 emulated seconds of CPU work costs about 6–12 seconds of wall clock**, which clears
the "60 emulated seconds in a few minutes" bar with a large margin. Note the honest
caveat in section 5: for most snapshots the *useful* trace is only ~0.3 emulated seconds
long, because the driver stalls there.

---

## 3. What it models

* **The complete SPC700 instruction set** — all 256 opcodes, all addressing modes, PSW
  flags N Z C H V B P I. Reference semantics were read from Mesen2's SPC700 core
  (`Core/SNES/Spc.Instructions.cpp`, GPL) and re-implemented; the table's byte lengths
  were checked against the published ISA at
  <https://snes.nesdev.org/wiki/SPC-700_instruction_set> and
  <https://wiki.superfamicom.org/spc700-reference>, which agree.
* **Memory-mapped I/O** at `$F0`–`$FF`: timer targets `$FA`/`$FB`/`$FC`, timer outputs
  `$FD`/`$FE`/`$FF` (reading one returns the 4-bit count and clears it), the control
  register `$F1`, the DSP address/data ports `$F2`/`$F3`, the IPL ports `$F4`–`$F7`, and
  `$F8`/`$F9`. The IPL ROM is mapped at `$FFC0`–`$FFFF` while `$F1` bit 7 is set.
* **The three S-DSP timers**, with the rates derived from the SPC700 clock: one CPU cycle
  is 2 input clocks, timer 0/1 count 128 clocks per divider tick (8 kHz), timer 2 counts
  16 (64 kHz), each 8-bit divider advances the 4-bit output every 256 ticks, and the output
  wrapping is the overflow that raises an interrupt. Clocking requires BOTH gates: `$F0`
  bit 3 (TimersEnabled, with bit 0 as a global disable) and the timer's own `$F1` bit.
  Reading a timer output (`$FD`/`$FE`/`$FF`) returns the 4-bit count and clears it, which
  is what makes the driver's sixteen-tick wait at `$0269` terminate.
* **The S-DSP register file** as a pure register model: 128 write-visible registers plus
  read-visible ENDX at `$7C`. KON and KOFF read back as 0, as the hardware does.
* **Trace output**: DSP writes as `(cpu_cycle, spc_clock, writing_pc, register, voice,
  value)`, plus ARAM write watches for following the sequence -> RAM -> DSP chain.
* **Two run modes**: free-run for N cycles/seconds, or run until N note-ons. Both are
  deterministic — the same command produces byte-identical output.

## 4. What it does NOT model, and therefore cannot prove

* **No audio.** There is no BRR decoding, no envelope arithmetic, no interpolation, no
  echo buffer contents, no ENDX set/clear timing. It cannot tell you what the song
  sounds like, and it cannot measure anything that depends on the DSP's internal state —
  only on the register writes the driver performs.
* **Cycle counts are per instruction, not per micro-step.** Every memory access is one
  CPU cycle and `extra` is the documented internal overhead. The phase of a timer tick
  relative to an instruction boundary is therefore not exact. This is enough to make the
  tick rate correct to within one instruction, and it is why the timer section of the
  suite checks *rates*, not absolute phase.
* **ADDW's carry flag is unresolved.** The reference core computes a low-byte carry and
  then never uses it, so `$00FF + $0001` leaves C clear there; the published ISA lists C
  as affected by ADDW but does not define the case. This implementation matches the
  reference core, and the disagreement is recorded as a comment at the test rather than
  hidden. Nothing in the FF5 driver so far depends on it.
* **Interrupt timing is qualified.** Timer interrupts are modelled (vector `$FFFE`, PSW
  and PC pushed as RETI expects) and the counter is confirmed to be approximately right,
  but no FF5 snapshot observed so far installs an interrupt handler: in `103` the driver
  takes exactly one timer interrupt 0.3 emulated seconds in, and the vector at `$FFFE` is
  still `$FFFF`, so the CPU lands in the IPL ROM. Whether real FF5 hardware takes timer
  interrupts at all is **not settled by this tool**.

---

## 5. THE BLOCKER: the snapshots do not carry the driver to its playback loop

This is the most important thing in this document, because it is what stops task-4.
**There are two independent blockers, both measured. Neither is a bug in this tool.**

### 5.1 With interrupts modelled, the CPU HALTS

| | IRQs modelled | `--no-irq` |
|---|---|---|
| instructions executed | **60,000** | 3,544,832 (30 emulated s) |
| emulated seconds reached | **0.508** | 30.002 |
| stop reason | **`stop`** | `stop_condition` |
| final PC | **`$0000`** | `$02FE` |
| interrupts taken | 1 | 0 |

The IRQ vector at ARAM `$FFFE` is **`$FFFF`**, and IPL ROM byte `$FFFF` is `$FF` = `STOP`.
The driver enables interrupts during init, timer 0 overflows, the interrupt is taken, the
CPU reads the vector, gets `$FFFF`, executes `STOP`, and **halts permanently.** That is the
whole explanation of "60,000 instructions then nothing" — it is a halted CPU, not a spin.
Three candidate causes are open and unresolved: the real loader may install a handler the
snapshot does not carry; the handler may be installed after the first overflow, i.e. the
emulated timing may be too fast relative to init; or the snapshots may simply not be
interrupt-ready.

### 5.2 With interrupts off, it spins forever in a delay loop

30 emulated seconds on `103`, `--no-irq`:

* **0** writes to the DSP data port `$F3`, **0** note-ons, final PC `$02FE`.
* **0** entries to the music loop `$028C`, **0** to the command receiver `$0D68`, **0** to
  the `$FE` wait loop `$0269` — and **0 reads of `$FE`**. So the sixteen-tick wait is never
  reached, and the `$FE`/Timer-1 mechanism cannot be exercised from this entry at all.
* Timer 0 still overflows (`[58, 0, 0]`) — timers keep clocking; only delivery is
  suppressed.
* 590,778 hits each on `$02F1`–`$02FD`: a five-instruction loop with no exit.
* Live `dp $CF` (the tie bitmap) is `$00`, and `dp $BF` is `$00`.

### 5.3 What does work

Entering at `$0200` (the driver's init) executes the real initialisation and the DSP
loader, and produces a genuine timestamped trace:

```
cyc=2189  pc=$0658  reg=$0C MVOL_L = $00
cyc=2205  pc=$0658  reg=$1C MVOL_R = $00
cyc=2221  pc=$0658  reg=$2C EVOL_L = $00
cyc=2237  pc=$0658  reg=$3C EVOL_R = $00
cyc=2253  pc=$0658  reg=$2D PMON   = $00
cyc=2269  pc=$0658  reg=$3D NON    = $00
cyc=2285  pc=$0658  reg=$4D EON    = $00
cyc=2303  pc=$0658  reg=$5D DIR    = $1B
cyc=2316  pc=$0242  reg=$07 V0_GAIN = $A0
... one GAIN write per voice, $0242 ...
```

That is the instrument doing its job: real writes, real timestamps, real writing PCs. It
is not yet music.

### What would unblock it

1. **A snapshot taken mid-playback** rather than at idle, so the driver is already past its
   init halt and inside the music loop. This is now the most promising route, because both
   measured blockers are on the *init* path.
2. **A documented statement of what installs the IRQ handler** (or a capture of the vector
   as the real game runs it), which would let the halt be modelled correctly instead of
   being a dead end.
3. A live capture of the SNES-side APU ports `$2140`–`$2143`. The replay path
   (`--port-trace`) is implemented and tested and would drive the command receiver
   directly — but note that execution never reaches the receiver in these snapshots, so
   this only helps once blocker 5.1 is resolved.

Until one of those exists, this tool can verify the CPU, the DSP port model and the timer
rates on real driver code, but it cannot produce the per-frame pitch/volume/ADSR series
that task-4 needs.

---

## 6. Files

| file | role |
|---|---|
| `spc700run.py` | the instrument: `SpcFile`, `Spc700`, `OPS`/`DESC`/`OPCODE_TABLE`, `disasm`, CLI |
| `tests_spc700.py` | 100-check validation suite with `--break` falsifiability modes |
| `gen_table.py` | regenerates the opcode table from the ISA's opcode-field structure |
| `_assemble.py` | assembles `spc700run.py` from its parts (idempotent) |
| `_METHODS.py` | authoritative source for the interpreter-class methods that needed correcting |
| `_table_block.py` | generated opcode table + descriptors |
| `_semantics.py` | instruction implementations |
| `_cli.py` | command line |
| `_*.py` | reconnaissance scripts used to derive the findings above |

`gen_table.py`, `_assemble.py`, `_METHODS.py` and the `_*.py` probes are development
scaffolding; the deliverables are `spc700run.py`, `tests_spc700.py` and this file.

## 7. Findings that came out of building this

These are worth recording because they were each found by a check failing, not by
inspection:

1. **The opcode table inherited four wrong instruction lengths** (`$5E`=2, `$F8`=1,
   `$F9`=3, `$FC`=3) from a previous round's mnemonic sheet. A wrong length resynchronises
   the decoder mid-stream and nothing crashes, because the SPC700 has no illegal opcodes.
   The table is now regenerated from the ISA structure and guarded by a histogram
   assertion. (Reported by verifier; confirmed against two published ISA listings.)
2. **`$02A1` is not an entry point** — it is the `DBNZ` that closes the loader loop.
3. **The init halt is an unset IRQ vector.** `$FFFE` is `$FFFF` and IPL `$FFFF` is `STOP`,
   so the first timer interrupt halts the CPU at 0.51 emulated seconds.
4. **FF5 uses timer 0.** `$FD` (T0 output) is read at five sites (`$053C`, `$062E`,
   `$0DB8`, `$0DBA`, `$0EB5`) and the T0 target `$FA` is written both at `$024D`
   (`MOV dp $FA,#$24`) and at `$13AA`. The snapshot carries T0 target `$24` (36), i.e. `$F1`
   bit 0 set in all 68 files. Timer 1 is enabled in the snapshot too (target `$80`, written
   at `$0250`), and timer 2's target is `$FF`.
5. **Instruction encoding puts the destination first.** `8F` is `MOV dp,#imm` with operand
   bytes `<dp address>` then `<immediate>`, per the published ISA and per the driver's own
   use at `$027E`/`$0281`. The disassembler spells both operands out for this reason — a
   bare `$F1F0` misled a careful reader (me) into the wrong claim once.
6. **`$F0` carries the timer gates** (bit 3 TimersEnabled, bit 0 TimersDisabled). The
   driver never writes the hardware `$F0` on the paths examined, so the gate stays open by
   default; modelling it is still required for fidelity.
7. **The driver's DSP loader loop is at `$0293`–`$02A1`** and copies dp shadow bytes into
   DSP registers using the tables at `$19DF` (register ids) and `$19E7` (dp addresses),
   for Y = 8 down to 1: `KON<-dp $BC`, `KOFF<-dp $BD`, `PMON<-dp $C7`, `NON<-dp $C6`,
   `EON<-dp $C5`, `EVOL L/R<-dp $B4`, `FLG<-dp $C8`. The snapshot's own DSP block agrees
   with this exactly; the run does not reach it from the snapshot PC, so the check is
   structural on the fixture rather than a live assertion.
8. **`write8` had to route ports.** A DSP write is `MOV dp,#imm` (opcode `$8F`) to `$F2`
   then `$F3`; a raw RAM store made every DSP write invisible. Fixed and covered by a test.
9. **Six C-wraparound defects.** The reference core states several conditions in ways that
   only work because C unsigned arithmetic wraps (SBC's borrow, SUBW's borrow). Python
   integers do not wrap, so each had to be rewritten as a direct comparison. Also, `sub8`
   subtracts the *complement* of the carry — the opposite of the 6502 convention.
10. **`_run_16` fetched its own operand address**, so the PC advanced differently depending
    on the entry point and a caller that had already fetched the address read the wrong
    word. It now resolves the operand through the shared addressing-mode helper.
