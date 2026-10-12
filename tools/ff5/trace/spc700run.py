#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
spc700run.py - a deterministic SPC700 (S-SMP) CPU + S-DSP register-file interpreter
              with a write trace, built to measure the FF5 AKAO V3 sound driver.

WHY THIS EXISTS
---------------
The FF4 round could not get a live trace out of an emulator for a long time, which
blocked every effects claim. This tool runs the REAL driver code out of a REAL .spc
snapshot and records every DSP register write with the PC that made it, deterministically.
No emulator window, no input, no audio, no wall-clock dependence.

WHAT IT MODELS
--------------
* The complete SPC700 instruction set (all 256 opcodes), PSW flags N Z C H V, B, P,
  I, and half-carry/overflow exactly as the reference core does.
* Memory-mapped I/O at $F0-$FF: timer targets $FA/$FB/$FC, timer outputs $FD/$FE/$FF,
  the control register $F1, the DSP address/data ports $F2/$F3, IPL ports $F4-$F7,
  and the IPL ROM at $FFC0-$FFFF while it is enabled.
* The three S-DSP timers, including overflow interrupts and the CPU interrupt sequence.
* The S-DSP register file as a pure register model: 128 write-visible registers plus
  the read-visible ENDX at $7C. Envelope/BRR/echo AUDIO state is deliberately NOT
  modelled (see "WHAT IT CANNOT PROVE" in README.md). Register writes are exact and
  timestamped, which is what every downstream measurement needs.

NOT MODELLED, ON PURPOSE
------------------------
Audio output, BRR decoding, envelope arithmetic, echo buffer contents, ENDX bit set/
clear timing, and the exact sub-instruction micro-timing within an opcode. Cycle
counts are exact per instruction; the phase inside an instruction is not.

USAGE
-----
  python spc700run.py --spc <file.spc> --seconds 5 --dsp-trace trace.csv
  python spc700run.py --spc <file.spc> --note-ons 20 --aram-watch 0x1B00-0x1BFF
  python spc700run.py --spc <file.spc> --seconds 1 --stats --no-irq      # falsify IRQ use

REFERENCE
---------
Instruction semantics were read from Mesen2's SPC700 core
(Core/SNES/Spc.Instructions.cpp, Core/SNES/Spc.cpp, Core/SNES/SpcTimer.h, GPL) and
re-implemented here. The 64-byte IPL ROM image below is the canonical Nintendo
boot ROM (the same bytes Mesen2 carries); it is data, not code copied from that tree.
"""

import argparse
import json
import os
import sys
import time

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

SPC_CLOCK_HZ = 1024000          # SPC700 input clock
DSP_RATE_HZ = 32000             # S-DSP sample rate
CLOCKS_PER_SAMPLE = 32          # 1024000 / 32000
CLOCKS_PER_CPU_CYCLE = 2        # SPC700 "cycle" counters are 2 input clocks

# cpuWait[] indexed by the speed-select bits; IncCycleCount adds this per memory access
CPU_WAIT = (2, 4, 10, 20)
# Timer prescaler, in INPUT CLOCKS per divider tick (one CPU cycle = 2 clocks):
#   timer0 = 8 kHz  -> 1.024e6 / 8000  = 128 clocks
#   timer1 = 8 kHz  -> 1.024e6 / 8000  = 128 clocks
#   timer2 = 64 kHz -> 1.024e6 / 64000 = 16 clocks
# Each timer's 8-bit divider advances its 4-bit output every 256 divider ticks; the
# output wrapping is the overflow that raises the interrupt.
TIMER_PRESCALE = (128, 128, 16)
TIMER_NAMES = ("T0", "T1", "T2")

# PSW bits
C_FLAG = 0x01
Z_FLAG = 0x02
I_FLAG = 0x04
H_FLAG = 0x08
B_FLAG = 0x10
P_FLAG = 0x20
V_FLAG = 0x40
N_FLAG = 0x80

# $F1 control bits
F1_T0 = 0x01
F1_T1 = 0x02
F1_T2 = 0x04
F1_CLEAR_A = 0x10
F1_CLEAR_B = 0x20
F1_IPL_ENABLE = 0x80

# SPC700 interrupt vectors (RAM addresses, little-endian word at each)
VEC_IRQ = 0xFFFE
VEC_NMI = 0xFFFC
VEC_RESET = 0xFFFE

# Canonical 64-byte IPL ROM, $FFC0-$FFFF. Source: Mesen2 Core/SNES/Spc.h (_spcBios).
IPL_ROM = bytes([
    0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0xC6, 0x1D, 0xD0,
    0xFC, 0x8F, 0xAA, 0xF4, 0x8F, 0xBB, 0xF5, 0x78,
    0xCC, 0xF4, 0xD0, 0xFB, 0x2F, 0x19, 0xEB, 0xF4,
    0xD0, 0xFC, 0x7E, 0xF4, 0xD0, 0x0B, 0xE4, 0xF5,
    0xCB, 0xF4, 0xD7, 0x00, 0xFC, 0xD0, 0xF3, 0xAB,
    0x01, 0x10, 0xEF, 0x7E, 0xF4, 0x10, 0xEB, 0xBA,
    0xF6, 0xDA, 0x00, 0xBA, 0xF4, 0xC4, 0xF4, 0xDD,
    0x5D, 0xD0, 0xDB, 0x1F, 0x00, 0x00, 0xC0, 0xFF,
])

# DSP registers worth tracing by default (global regs that define the engine's sound)
DSP_GLOBAL_TRACE = frozenset([
    0x0C, 0x1C,   # MVOL L/R
    0x2C, 0x3C,   # EVOL L/R
    0x3D,         # EFB
    0x4C, 0x5C,   # KON / KOFF
    0x6C,         # FLG
    0x0D, 0x2D, 0x3D, 0x4D, 0x5D, 0x6D,  # EDL / per-voice pitch-mod / DIR / ESA
])
# Registers that are per-voice: address $XY where the low nibble selects the field
VOICE_FIELD_MIN = 0x00
VOICE_FIELD_MAX = 0x09

DSP_REG_NAMES = {
    0x0C: "MVOL_L", 0x1C: "MVOL_R", 0x2C: "EVOL_L", 0x3C: "EVOL_R",
    0x3D: "EFB", 0x4C: "KON", 0x5C: "KOFF", 0x6C: "FLG", 0x7C: "ENDX",
    0x0D: "EFB?", 0x2D: "PMON", 0x3D: "NON", 0x4D: "EON", 0x5D: "DIR",
    0x6D: "ESA", 0x7D: "EDL",
}
VOICE_FIELD_NAMES = {
    0x0: "VOLL", 0x1: "VOLR", 0x2: "PITCHL", 0x3: "PITCHH", 0x4: "SRCN",
    0x5: "ADSR1", 0x6: "ADSR2", 0x7: "GAIN", 0x8: "ENVX", 0x9: "OUTX",
}


def dsp_reg_name(reg):
    """Human name for a DSP register address."""
    if reg < 0x80:
        field = reg & 0x0F
        voice = reg >> 4
        if field <= 0x09:
            if reg in DSP_REG_NAMES:
                return DSP_REG_NAMES[reg]
            return "V%d_%s" % (voice, VOICE_FIELD_NAMES[field])
    return DSP_REG_NAMES.get(reg, "$%02X" % reg)


# ---------------------------------------------------------------------------
# .spc container
# ---------------------------------------------------------------------------

class SpcFile(object):
    """One .spc v0.30 snapshot.

    Layout: 0x000 header; ARAM at 0x100 (0x10000 bytes); DSP register block at
    0x10100 (0x80 bytes); optional xid6 metadata at the END of the file. The tail
    after 0x10180 is NOT memory and must never be loaded as such.
    """

    def __init__(self, path):
        self.path = path
        with open(path, "rb") as fh:
            data = fh.read()
        if len(data) < 0x10180:
            raise ValueError("%s is only %d bytes; too short to be an SPC" % (path, len(data)))
        self.raw = data
        self.header = data[0:0x100]
        self.aram = bytearray(data[0x100:0x10100])
        self.dsp = bytes(data[0x10100:0x10180])
        self.pc = data[0x25] | (data[0x26] << 8)
        self.a = data[0x27]
        self.x = data[0x28]
        self.y = data[0x29]
        self.psw = data[0x2A]
        self.sp = data[0x2B]
        # Memory-mapped state captured in ARAM
        self.f1 = self.aram[0xF1]
        self.dsp_addr = self.aram[0xF2]
        self.timer_target = (self.aram[0xFA], self.aram[0xFB], self.aram[0xFC])
        self.timer_output = (self.aram[0xFD], self.aram[0xFE], self.aram[0xFF])
        self.ports = tuple(self.aram[0xF4:0xF8])
        # xid6 metadata tail, if any (informational only)
        self.has_xid6 = b"xid6" in data[0x10180:]

    def song_selector(self):
        """For FF5 the loader leaves the song number in A before entering the driver."""
        return self.a

    def __repr__(self):
        return "<SpcFile %s pc=$%04X a=$%02X psw=$%02X f1=$%02X>" % (
            os.path.basename(self.path), self.pc, self.a, self.psw, self.f1)


# ---------------------------------------------------------------------------
# The machine
# ---------------------------------------------------------------------------

class Spc700(object):
    """SPC700 CPU + RAM + ports + timers + S-DSP register file.

    Deterministic: no wall-clock input, no audio output, no floating point in the
    datapath. Two runs of the same command produce byte-identical traces.
    """

    MAX_STEPS_DEFAULT = 0x7FFFFFFF

    def __init__(self, spc=None, ipl_rom=IPL_ROM, model_irq=True):
        self.model_irq = model_irq
        self.ipl_rom = ipl_rom
        self.ram = bytearray(0x10000)

        # CPU registers
        self.pc = 0
        self.a = 0
        self.x = 0
        self.y = 0
        self.sp = 0xFF
        self.ps = 0
        self.dp = 0          # direct page base, 0x0000 or 0x0100, derived from PS bit 5

        # cycle accounting (SPC700 "cycles"; each is CLOCKS_PER_CPU_CYCLE clocks)
        self.cycles = 0
        self.dsp_accum = 0
        self.dsp_samples = 0

        # ports
        self.f1 = 0
        self.dsp_addr = 0
        self.dsp_regs = bytearray(0x80)
        self.port_in = [0, 0, 0, 0]      # $F4-$F7 read by the SPC (from the main CPU)
        self.port_out = [0, 0, 0, 0]     # $F4-$F7 written by the SPC
        self.ram_reg = [0, 0]            # $F8/$F9
        self.ipl_enabled = True

        # timers: [remaining_prescaler, divider, counter, enabled]
        self.timers = [[0, 0, 0, False] for _ in range(3)]
        self.timer_pending = 0           # bitmask of timers whose counter just overflowed
        self.timer_irq_count = [0, 0, 0]

        # DSP
        self.dsp_writes = 0
        self.dsp_write_log = []
        self.kon_events = []
        self.koff_events = []

        # tracing plumbing
        self.trace_dsp = False
        self.trace_aram_lo = 0
        self.trace_aram_hi = -1
        self.aram_watch_log = []
        self.dsp_filter = None
        self.stop_on_keyon = None
        self.stop_reason = None
        self.last_writer_pc = 0
        self.instr_count = 0
        self.pc_events = []              # (cycles, pc) for --trace-pc
        self.watch_next_pc = None
        self.trace_pc = False
        self.port_events = []            # scheduled main-CPU port writes
        self.port_event_index = 0
        self.f0 = 0                      # $F0: speed selects + timer gates
        self.internal_speed = 0
        self.external_speed = 0
        self.timers_enabled = True       # $F0 bit 3
        self.timers_disabled = False     # $F0 bit 0
        self.write_enabled = True        # $F0 bit 1

        # diagnostics
        self.call_depth = 0
        self.call_depth_max = 0
        self.unknown_opcodes = {}
        self.speed_change_pc = []
        self.timer_setup_events = []     # (cycles, pc, what, value)
        self.irq_entered = 0
        self.irq_log = []
        self.stopped = False             # STOP instruction executed
        self.slept = False               # SLEEP executed
        self.watchdog = False

        if spc is not None:
            self.load_snapshot(spc)

    # -- loading ------------------------------------------------------------

    def load_snapshot(self, spc):
        """Model exactly what a real console does with an .spc, minus the IPL boot.

        This is the semantics of Mesen2's Spc::LoadSpcFile: RAM, DSP registers, the CPU
        registers from the header, then a write to $F1 to apply timer enables, the DSP
        address port, RAM $F8/$F9, timer targets and timer output latches.
        """
        self.ram[:] = spc.aram
        self.dsp_regs[:] = spc.dsp
        for reg in range(0x80):
            if reg == 0x4C:
                self.dsp_regs[reg] = 0     # KON reads back as 0
        self.pc = spc.pc
        self.a = spc.a
        self.x = spc.x
        self.y = spc.y
        self.sp = spc.sp
        self.ps = spc.psw
        self.dp = 0x100 if (self.ps & P_FLAG) else 0
        self.write_f1(spc.f1, trace=False)
        self.dsp_addr = spc.dsp_addr
        self.ram_reg[0] = spc.aram[0xF8]
        self.ram_reg[1] = spc.aram[0xF9]
        for i in range(3):
            # target is 8-bit so the true divider is target (0 -> 256)
            self.timers[i][1] = spc.timer_target[i]
            self.timers[i][2] = spc.timer_output[i] & 0x0F
        return self

    def load_ipl(self):
        """Power-on state: RAM zeroed, only the IPL ROM runs. Used for --boot ipl."""
        self.ram[:] = bytearray(0x10000)
        self.ps = 0
        self.dp = 0
        self.sp = 0xFF
        self.a = self.x = self.y = 0
        self.ipl_enabled = True
        self.f1 = 0
        self.dsp_regs[:] = b"\x00" * 0x80
        self.dsp_regs[0x6C] = 0xE0     # FLG powers on as 0xE0
        self.pc = self.ipl_rom[0x3E] | (self.ipl_rom[0x3F] << 8)
        for t in self.timers:
            t[0] = t[1] = t[2] = 0
            t[3] = False
        return self

    # -- cycle / DSP clocking ----------------------------------------------

    def _dsp_advance(self):
        """Advance the S-DSP sample clock to match the CPU cycle counter."""
        target = (self.cycles * CLOCKS_PER_CPU_CYCLE) // CLOCKS_PER_SAMPLE
        if target > self.dsp_samples:
            self.dsp_samples = target

    def tick_cycles(self, n):
        """Advance the cycle counter and the timers by n CPU cycles.

        One CPU cycle is CLOCKS_PER_CPU_CYCLE input clocks, and the timer prescaler
        counts input clocks: TIMER_PRESCALE holds each timer's period in clocks (128 for
        the 8 kHz timers 0/1, 16 for the 64 kHz timer 2).

        A timer clocks only when BOTH gates are open: the control register $F0 bit 3
        (TimersEnabled, with bit 0 as a global disable) AND the timer's own enable bit in
        $F1. Modelling only the $F1 bit left every timer dead in the FF5 driver, which
        sets $F0 bit 3 at $024A and then waits for a timer tick - that dead timer is what
        parked execution at $02F1.
        """
        self.cycles += n
        if not (getattr(self, "timers_enabled", True) and
                not getattr(self, "timers_disabled", False)):
            return
        step = CLOCKS_PER_CPU_CYCLE * n
        for i in range(3):
            t = self.timers[i]
            if not t[3] or not (self.f1 & (1 << i)):
                continue
            t[0] += step
            prescale = TIMER_PRESCALE[i]
            while t[0] >= prescale:
                t[0] -= prescale
                t[1] += 1
                if t[1] >= 256:
                    t[1] = 0
                    t[2] = (t[2] + 1) & 0x0F
                    if t[2] == 0:
                        # the 4-bit output wrapped: this is a timer overflow
                        self.timer_irq_count[i] += 1
                        self.timer_pending |= (1 << i)
    def _poll_irq(self):
        """Deliver a timer interrupt if one is pending and interrupts are enabled."""
        if self.timer_pending and self.model_irq and not (self.ps & I_FLAG):
            self._interrupt()

    def _interrupt(self):
        self.timer_pending = 0
        ret = (self.pc + 0) & 0xFFFF      # fetched opcode already advanced pc past the opcode
        # Push PC (high then low) and PSW, as RTI expects to pop PSW first.
        self.ps &= ~B_FLAG
        self._push((ret >> 8) & 0xFF)
        self._push(ret & 0xFF)
        self._push(self.ps)
        self.ps |= I_FLAG
        self.ps &= ~B_FLAG
        vec = self.read(VEC_IRQ, cycles=False) | (self.read(VEC_IRQ + 1, cycles=False) << 8)
        self.pc = vec
        self.irq_entered += 1
        if len(self.irq_log) < 64:
            self.irq_log.append((self.cycles, vec))

    def _push(self, value):
        self.write8(0x100 | self.sp, value)
        self.sp = (self.sp - 1) & 0xFF

    def _pop(self):
        self.sp = (self.sp + 1) & 0xFF
        return self.read(0x100 | self.sp)

    # -- memory -------------------------------------------------------------

    def speed_for(self, addr):
        """Internal speed for RAM/registers/IPL ROM, external speed for everything else."""
        if addr < 0x00F0 or addr >= 0xFFC0:
            return (self.f1 >> 6) & 0x03
        return (self.f1 >> 4) & 0x03

    def read(self, addr, cycles=True):
        """Memory read with the SPC700's memory-mapped ports and IPL ROM."""
        addr &= 0xFFFF
        if cycles:
            self.tick_cycles(1)
        if addr >= 0xFFC0 and self.ipl_enabled:
            return self.ipl_rom[addr & 0x3F]
        if 0x00F0 <= addr < 0x0100:
            if addr == 0xF2:
                return self.dsp_addr
            if addr == 0xF3:
                return self.dsp_read(self.dsp_addr & 0x7F)
            if addr == 0xF4:
                return self.port_in[0]
            if addr == 0xF5:
                return self.port_in[1]
            if addr == 0xF6:
                return self.port_in[2]
            if addr == 0xF7:
                return self.port_in[3]
            if addr == 0xF8:
                return self.ram_reg[0]
            if addr == 0xF9:
                return self.ram_reg[1]
            if addr >= 0xFD:
                i = addr - 0xFD
                val = self.timers[i][2] & 0x0F
                self.timers[i][2] = 0
                return val
            return 0
        return self.ram[addr]
    def write8(self, addr, value, cycles=True):
        """Byte store into RAM with full port side effects.

        This is the only data-write path. Ports $F0-$FF are memory-mapped: a write to
        $F2 selects a DSP register and a write to $F3 writes it, and direct-page
        addressing makes those the same instruction as any other dp store (MOV dp,#imm
        reaches them with opcode $8F). Routing data writes through here rather than a
        raw RAM poke is what makes DSP writes visible at all.
        """
        addr &= 0xFFFF
        value &= 0xFF
        if cycles:
            self.tick_cycles(1)
        self.ram[addr] = value
        if self.trace_aram_lo <= addr <= self.trace_aram_hi:
            self.aram_watch_log.append((self.cycles, self.last_writer_pc, addr, value))
        if addr >= 0x00F0 and addr < 0x0100:
            self._io_write(addr, value)
    def write(self, addr, value, cycles=True):
        self.write8(addr, value, cycles)
    def _io_write(self, addr, value):
        """Side effects of a write to the memory-mapped port range $F0-$FF.

        $F0 carries the timer gates (bit 3 TimersEnabled, bit 0 TimersDisabled), which is
        what the FF5 driver sets at $024A before waiting on a timer; $FE is timer 1's
        output, not a CPU port.
        """
        if addr == 0xF0:
            self.set_f0(value)
        elif addr == 0xF1:
            self.write_f1(value)
        elif addr == 0xF2:
            self.dsp_addr = value
        elif addr == 0xF3:
            if self.dsp_addr < 0x80:
                self.dsp_write(self.dsp_addr, value)
        elif addr == 0xF4:
            self.port_out[0] = value
        elif addr == 0xF5:
            self.port_out[1] = value
        elif addr == 0xF6:
            self.port_out[2] = value
        elif addr == 0xF7:
            self.port_out[3] = value
        elif addr == 0xF8:
            self.ram_reg[0] = value
        elif addr == 0xF9:
            self.ram_reg[1] = value
        elif 0xFA <= addr <= 0xFC:
            i = addr - 0xFA
            self.timers[i][1] = value     # 8-bit; 0 means 256
            self.timer_setup_events.append(
                (self.cycles, self.last_writer_pc, "T%d_TARGET" % i, value))
    def write_f1(self, value, trace=True):
        self.f1 = value
        self.ipl_enabled = bool(value & F1_IPL_ENABLE)
        for i in range(3):
            enabled = bool(value & (1 << i))
            t = self.timers[i]
            if enabled and not t[3]:
                t[0] = 0
                t[1] = 0
                t[2] = 0
            t[3] = enabled
        if value & F1_CLEAR_A:
            self.port_in[0] = self.port_in[1] = 0
        if value & F1_CLEAR_B:
            self.port_in[2] = self.port_in[3] = 0
        if trace and len(self.timer_setup_events) < 200:
            self.timer_setup_events.append(
                (self.cycles, self.last_writer_pc, "F1", value))

    def dsp_read(self, reg):
        if reg == 0x7C:
            return self.dsp_regs[0x7C]
        if reg == 0x4C or reg == 0x5C:
            return 0
        return self.dsp_regs[reg]

    def dsp_write(self, reg, value):
        reg &= 0x7F
        value &= 0xFF
        self.dsp_regs[reg] = value
        self.dsp_writes += 1
        if self.trace_dsp:
            if self.dsp_filter is None or reg in self.dsp_filter:
                self.dsp_write_log.append(
                    (self.cycles, self.last_writer_pc, reg, value))
        if reg == 0x4C and value:
            self.kon_events.append((self.cycles, self.last_writer_pc, value))
            if self.stop_on_keyon is not None and len(self.kon_events) >= self.stop_on_keyon:
                self.stop_reason = "note_ons"
        elif reg == 0x5C and value:
            self.koff_events.append((self.cycles, self.last_writer_pc, value))

    # -- helpers -----------------------------------------------------------

    def _fetch(self):
        """Fetch the byte at PC and advance PC. Operand fetch, exactly 1 access."""
        addr = self.pc
        self.pc = (self.pc + 1) & 0xFFFF
        return self.read(addr)

    def _fetch16(self):
        lo = self._fetch()
        hi = self._fetch()
        return lo | (hi << 8)

    def set_zn(self, value):
        value &= 0xFF
        self.ps = (self.ps & ~(Z_FLAG | N_FLAG)) | (Z_FLAG if value == 0 else 0) | \
                  (N_FLAG if value & 0x80 else 0)

    def set_zn16(self, value):
        value &= 0xFFFF
        self.ps = (self.ps & ~(Z_FLAG | N_FLAG)) | (Z_FLAG if value == 0 else 0) | \
                  (N_FLAG if value & 0x8000 else 0)

    def add8(self, a, b):
        """ADC core, half-carry and overflow exactly as the reference core computes them."""
        carry = 1 if (self.ps & C_FLAG) else 0
        result = a + b + carry
        sub_result = (a & 0x0F) + carry
        flags = self.ps & ~(C_FLAG | N_FLAG | Z_FLAG | V_FLAG | H_FLAG)
        if (~(a ^ b) & (a ^ result) & 0x80):
            flags |= V_FLAG
        if result > 0xFF:
            flags |= C_FLAG
        if ((result & 0x0F) - sub_result) & 0x10:
            flags |= H_FLAG
        r = result & 0xFF
        if r == 0:
            flags |= Z_FLAG
        elif r & 0x80:
            flags |= N_FLAG
        self.ps = flags
        return r

    def sub8(self, a, b):
        """SBC core.

        SBC subtracts the COMPLEMENT of the carry (A - B - !C) -- the opposite of the
        6502 convention -- and C is left set exactly when no borrow occurred:
        C = 1 iff a >= b + (carry ^ 1).

        The reference core states this as `(a - b - (carry^1)) <= 0xFF` on a uint32_t,
        which works only because C wraps around. Python integers do not wrap, so the
        borrow is tested directly here. Deriving it from the raw subtraction silently
        turned every borrow into "no borrow" -- the same C-wraparound class of bug as
        SUBW below it.
        """
        carry = 1 if (self.ps & C_FLAG) else 0
        result = self.add8(a, (~b) & 0xFF)
        if a >= b + (carry ^ 1):
            self.ps |= C_FLAG
        else:
            self.ps &= ~C_FLAG
        return result
    def cmp8(self, a, b):
        """CMP core: sets N Z C, leaves V alone."""
        r = (a - b) & 0xFF
        flags = self.ps & ~(C_FLAG | Z_FLAG | N_FLAG)
        if a >= b:
            flags |= C_FLAG
        if r == 0:
            flags |= Z_FLAG
        if r & 0x80:
            flags |= N_FLAG
        self.ps = flags

    def cmp16(self, a, b):
        r = (a - b) & 0xFFFF
        flags = self.ps & ~(C_FLAG | Z_FLAG | N_FLAG)
        if a >= b:
            flags |= C_FLAG
        if r == 0:
            flags |= Z_FLAG
        if r & 0x8000:
            flags |= N_FLAG
        self.ps = flags

    # -- addressing mode helpers -------------------------------------------

    def dp_addr(self, offset):
        return self.dp + offset

    def ea_indx(self, offset):
        return self.dp + ((offset + self.x) & 0xFF)

    def ea_indx_ind(self, offset):
        a = self.dp + ((offset + self.x) & 0xFF)
        return self.read(a) | (self.read(a + 1) << 8)

    def ea_indy_ind(self, offset):
        a = self.dp + offset
        base = self.read(a) | (self.read(a + 1) << 8)
        return (base + self.y) & 0xFFFF

    def ea_absx_ind(self, base):
        return self.read((base + self.x) & 0xFFFF) | \
               (self.read((base + self.x + 1) & 0xFFFF) << 8)

    def set_port_trace(self, events):
        """Schedule main-CPU port writes to be applied during the run.

        `events` is [(cpu_cycle, spc_port, value)] sorted by cycle, as produced by
        load_port_trace().
        """
        self.port_events = list(events)
        self.port_event_index = 0
    def _pump_ports(self):
        """Apply every scheduled port write whose time has come."""
        ev = self.port_events
        i = self.port_event_index
        n = len(ev)
        cyc = self.cycles
        while i < n and ev[i][0] <= cyc:
            self.port_in[ev[i][1] - 0xF4] = ev[i][2]
            i += 1
        self.port_event_index = i
    def step(self):
        """Execute exactly one instruction. Returns a stop reason, or None.

        Separate from run() on purpose: run() reports "max_steps" when it exhausts its
        budget, which is right for a bounded run but wrong for a single step, and a
        caller that single-stepped through run() would find every later call refusing to
        execute.

        `pc` is captured BEFORE the fetch so that `last_writer_pc` is the address of the
        instruction being executed. Assigning it after the fetch recorded the address of
        the FIRST OPERAND byte instead, which misattributed every DSP write in the trace:
        an `LSR $BF` at $02FC was reported as writing "from $02FD". Every row of
        --dsp-trace is only as useful as this address, so it is worth the one local.
        """
        pc = self.pc
        op = self._fetch()
        self.last_writer_pc = pc
        h = OPS[op]
        if h is None:
            self.pc = (self.pc - 1) & 0xFFFF
            return "unknown_opcode"
        h(self)
        self.instr_count += 1
        if self.timer_pending:
            self._poll_irq()
        return self.stop_reason
    def run(self, max_steps=MAX_STEPS_DEFAULT, stop=None, stop_check_every=256):
        """Execute until `stop(cpu)` is true, a stop instruction, or max_steps.

        Deliberately flat: one list index and one call per instruction, no
        per-instruction decorators, no per-instruction tracing hooks. Every observable
        effect (DSP write, watched ARAM write, note-on) is recorded inside the memory
        and port routines, so the loop itself has nothing to check. `stop` is polled
        only every `stop_check_every` instructions, which keeps the hot loop free of
        per-instruction work.

        `pc` is captured before the fetch for the same reason as in step(): the recorded
        writer address must be the instruction's own address, not its first operand byte.
        """
        self.stop_reason = None
        steps = 0
        fetch = self._fetch
        pumping = bool(self.port_events)
        while steps < max_steps:
            pc = self.pc
            op = fetch()
            self.last_writer_pc = pc
            h = OPS[op]
            if h is None:
                self.pc = (self.pc - 1) & 0xFFFF
                self.stop_reason = "unknown_opcode"
                break
            h(self)
            steps += 1
            if self.stop_reason is not None:
                break
            if self.timer_pending:
                self._poll_irq()
            if pumping and (steps & 63) == 0:
                self._pump_ports()
            if stop is not None and (steps & (stop_check_every - 1)) == 0:
                if stop(self):
                    self.stop_reason = self.stop_reason or "stop_condition"
                    break
        if pumping:
            self._pump_ports()
        self.instr_count += steps
        if self.stop_reason is None:
            self.stop_reason = "max_steps"
        return self.stop_reason
    def set_f0(self, value):
        """Apply a write to $F0: speed selects, write-enable and the timer gates.

        Layout per the reference core: bits 6-7 internal speed, bits 4-5 external speed,
        bit 3 TimersEnabled, bit 2 unknown, bit 1 WriteEnabled, bit 0 TimersDisabled.
        """
        value &= 0xFF
        self.f0 = value
        self.internal_speed = (value >> 6) & 0x03
        self.external_speed = (value >> 4) & 0x03
        self.timers_enabled = bool(value & 0x08)
        self.timers_disabled = bool(value & 0x01)
        self.write_enabled = bool(value & 0x02)
        self.timer_setup_events.append(
            (self.cycles, self.last_writer_pc, "F0", value))
    def run_seconds(self, seconds, stop=None, max_cycles=None):
        """Run for `seconds` of emulated time (SPC700 clock = 1.024 MHz)."""
        limit = int(seconds * SPC_CLOCK_HZ / CLOCKS_PER_CPU_CYCLE)
        if max_cycles is not None:
            limit = min(limit, max_cycles)
        return self.run(max_steps=0x7FFFFFFF,
                        stop=(lambda c: c.cycles >= limit) if stop is None
                        else (lambda c: c.cycles >= limit or stop(c)))
    def run_note_ons(self, count, max_cycles=None):
        """Run until `count` note-ons (KON writes with a non-zero voice mask)."""
        cap = max_cycles if max_cycles is not None else (1 << 40)
        return self.run(max_steps=0x7FFFFFFF,
                        stop=lambda c: len(c.kon_events) >= count or c.cycles >= cap)
    def pc_trace_enabled(self, on):
        """Enable per-instruction PC logging (slow; for driver reconnaissance only)."""
        self.trace_pc = on

# ===========================================================================
# Instruction dispatch
# ===========================================================================
#
# This table is written out explicitly, one row per 16 opcodes, with the byte length of
# every instruction checked against the published ISA
# (https://snes.nesdev.org/wiki/SPC-700_instruction_set and
#  https://wiki.superfamicom.org/spc700-reference, which agree). It was cross-checked
# against Mesen2's SPC700 dispatch table (Core/SNES/Spc.Instructions.cpp).
#
# HISTORY, because it matters: an earlier revision derived its lengths mechanically from
# a previous round's mnemonic sheet, which was wrong at four opcodes ($5E, $F8, $F9,
# $FC). A wrong length resynchronises the decoder mid-stream and silently corrupts every
# measurement downstream, so the table is now regenerated from the ISA's opcode-field
# structure by tests/gen_table.py, and the length histogram is asserted below.
#
# CYCLE MODEL. Every memory access costs 1 CPU cycle (2 input clocks) at the speed
# selected by $F0 bits 4-7; `extra` is the documented internal overhead beyond the
# accesses. A conditional branch pays its idle cycles only when taken, and BBS/BBC do
# not fetch the relative byte at all when they fall through.

(M_DP, M_ABS, M_INDX, M_IDXX, M_IMM, M_DPX, M_ABSY, M_ABSX, M_IDXY, M_DPY,
 M_MOVDPIMP, M_RMWDPS, M_IDXXA, M_INT, M_NONE, M_REL) = range(16)

(F_BASE, F_LD, F_ST, F_SHIFT, F_LDACC, F_INCDEC, F_16, F_BIT, F_OR1, F_MOV1,
 F_NOT1, F_TSET, F_TCLR, F_BRANCH, F_BITBRANCH, F_CBNE, F_DBNZ, F_JMP, F_CALL,
 F_PCALL, F_TCALL, F_RET, F_RET1, F_BRK, F_NOP, F_SLEEP, F_STOP, F_FLAG,
 F_TRANSFER, F_MUL, F_DIV, F_DAA, F_DAS, F_XCN, F_PUSH, F_POP, F_MOVXSP,
 F_MOVSPX, F_CMPI) = range(39)

# (mnemonic, operand_bytes), 16 opcodes per line.
OPCODE_TABLE = (
    ("NOP", 0), ("TCALL0", 0), ("SET1", 1), ("BBS", 2), ("OR", 1), ("OR", 2), ("OR", 0), ("OR", 1), ("OR", 1), ("OR", 2), ("OR1", 2), ("ASL", 1), ("ASL", 2), ("PUSH", 0), ("TSET1", 2), ("BRK", 0),
    ("BPL", 1), ("TCALL1", 0), ("CLR1", 1), ("BBC", 2), ("OR", 1), ("OR", 2), ("OR", 2), ("OR", 1), ("OR", 2), ("OR", 0), ("DECW", 1), ("ASL", 1), ("ASL", 0), ("DECX", 0), ("CMPXI_ABS", 2), ("JMPI", 2),
    ("CLRP", 0), ("TCALL2", 0), ("SET1", 1), ("BBS", 2), ("AND", 1), ("AND", 2), ("AND", 0), ("AND", 1), ("AND", 1), ("AND", 2), ("OR1", 2), ("ROL", 1), ("ROL", 2), ("PUSH", 0), ("CBNE", 2), ("BRA", 1),
    ("BMI", 1), ("TCALL3", 0), ("CLR1", 1), ("BBC", 2), ("AND", 1), ("AND", 2), ("AND", 2), ("AND", 1), ("AND", 2), ("AND", 0), ("INCW", 1), ("ROL", 1), ("ROL", 0), ("INCX", 0), ("MOVXDP", 1), ("CALL", 2),
    ("SETP", 0), ("TCALL4", 0), ("SET1", 1), ("BBS", 2), ("EOR", 1), ("EOR", 2), ("EOR", 0), ("EOR", 1), ("EOR", 1), ("EOR", 2), ("AND1", 2), ("LSR", 1), ("LSR", 2), ("PUSH", 0), ("TCLR1", 2), ("PCALL", 1),
    ("BVC", 1), ("TCALL5", 0), ("CLR1", 1), ("BBC", 2), ("EOR", 1), ("EOR", 2), ("EOR", 2), ("EOR", 1), ("EOR", 2), ("EOR", 0), ("CMPW", 1), ("LSR", 1), ("LSR", 0), ("MOVAX", 0), ("CMPYI_ABS", 2), ("JMP", 2),
    ("CLRC", 0), ("TCALL6", 0), ("SET1", 1), ("BBS", 2), ("CMP", 1), ("CMP", 2), ("CMP", 0), ("CMP", 1), ("CMP", 1), ("CMP", 2), ("AND1", 2), ("ROR", 1), ("ROR", 2), ("PUSH", 0), ("DBNZ", 2), ("RET", 0),
    ("BVS", 1), ("TCALL7", 0), ("CLR1", 1), ("BBC", 2), ("CMP", 1), ("CMP", 2), ("CMP", 2), ("CMP", 1), ("CMP", 2), ("CMP", 0), ("ADDW", 1), ("ROR", 1), ("ROR", 0), ("MOVXA", 0), ("CMPYI_DP", 1), ("RET1", 0),
    ("SETC", 0), ("TCALL8", 0), ("SET1", 1), ("BBS", 2), ("ADC", 1), ("ADC", 2), ("ADC", 0), ("ADC", 1), ("ADC", 1), ("ADC", 2), ("EOR1", 2), ("DEC", 1), ("DEC", 2), ("MOVYI", 1), ("POP", 0), ("MOVDPIMP", 2),
    ("BCC", 1), ("TCALL9", 0), ("CLR1", 1), ("BBC", 2), ("ADC", 1), ("ADC", 2), ("ADC", 2), ("ADC", 1), ("ADC", 2), ("ADC", 0), ("SUBW", 1), ("DEC", 1), ("DECA", 0), ("MOVXS", 0), ("DIV", 0), ("XCN", 0),
    ("EI", 0), ("TCALL10", 0), ("SET1", 1), ("BBS", 2), ("SBC", 1), ("SBC", 2), ("SBC", 0), ("SBC", 1), ("SBC", 1), ("SBC", 2), ("MOV1", 2), ("INC", 1), ("INC", 2), ("CMPYI", 1), ("POP", 0), ("MOVIAX", 0),
    ("BCS", 1), ("TCALL11", 0), ("CLR1", 1), ("BBC", 2), ("SBC", 1), ("SBC", 2), ("SBC", 2), ("SBC", 1), ("SBC", 2), ("SBC", 0), ("MOVWYA", 1), ("INC", 1), ("INCA", 0), ("MOVSX", 0), ("DAS", 0), ("MOVIAX", 0),
    ("DI", 0), ("TCALL12", 0), ("SET1", 1), ("BBS", 2), ("MOVDPA", 1), ("MOVABSA", 2), ("MOVINDXA", 0), ("MOVIDXXA", 1), ("CMPXI", 1), ("MOVABSXA", 2), ("MOV1", 2), ("MOVDPY", 1), ("MOVABSY", 2), ("MOVXI", 1), ("POP", 0), ("MUL", 0),
    ("BNE", 1), ("TCALL13", 0), ("CLR1", 1), ("BBC", 2), ("MOVDPXA", 1), ("MOVABSXA2", 2), ("MOVABSYA", 2), ("MOVIDXYA", 1), ("MOVDPX", 1), ("MOVDPYX", 1), ("MOVWDP", 1), ("MOVDPXY", 1), ("DECY", 0), ("MOVAY", 0), ("CBNEX", 2), ("DAA", 0),
    ("CLRV", 0), ("TCALL14", 0), ("SET1", 1), ("BBS", 2), ("MOVADP", 1), ("MOVAABS", 2), ("MOVAINDX", 0), ("MOVIDXX", 1), ("MOVAI", 1), ("MOVXABS", 2), ("NOT1", 2), ("MOVYDP", 1), ("MOVYABS", 2), ("NOTC", 0), ("POP", 0), ("SLEEP", 0),
    ("BEQ", 1), ("TCALL15", 0), ("CLR1", 1), ("BBC", 2), ("MOVADPX", 1), ("MOVAABSX", 2), ("MOVAABSY", 2), ("MOVIDXY", 1), ("MOVXDP", 1), ("MOVXDPY", 1), ("MOVDPDD", 2), ("MOVYDPX", 1), ("INCY", 0), ("MOVYA", 0), ("DBNZY", 1), ("STOP", 0),
)
assert len(OPCODE_TABLE) == 256

# TRIPWIRE. The published ISA gives exactly this distribution of instruction lengths over
# all 256 opcodes. A single wrong length anywhere breaks the count, which is the class of
# defect that silently desynchronises the decoder. Do not "fix" this by editing the
# numbers: regenerate from the ISA structure or find the real bug.
_LEN_HIST = {}
for _mn, _n in OPCODE_TABLE:
    _LEN_HIST[_n + 1] = _LEN_HIST.get(_n + 1, 0) + 1
assert _LEN_HIST == {1: 75, 2: 99, 3: 82}, \
    "opcode byte-length histogram %r != ISA {1:75,2:99,3:82}" % (_LEN_HIST,)

# (family, mode, extra_cycles, ctx) per opcode, 16 per line, aligned with the table.
DESC = (
    (24, 14, 0, 0), (20, 14, 0, 0), (7, 14, 0, 0), (14, 15, 0, 0), (0, 0, 0, 'OR'), (0, 1, 0, 'OR'), (0, 2, 0, 'OR'), (0, 3, 0, 'OR'), (0, 4, 0, 'OR'), (0, 11, 0, 'OR'), (8, 14, 0, 0), (3, 0, 1, 0), (3, 1, 1, 0), (34, 14, 0, 0), (11, 14, 0, 0), (23, 14, 0, 0),
    (13, 15, 0, 'nn'), (20, 14, 0, 1), (7, 14, 0, 16), (14, 15, 0, 16), (0, 5, 0, 'OR'), (0, 7, 0, 'OR'), (0, 6, 0, 'OR'), (0, 8, 0, 'OR'), (0, 10, 0, 'OR'), (0, 13, 0, 'OR'), (6, 0, 0, 7), (3, 5, 1, 0), (3, 14, 2, 0), (5, 14, 2, 1), (38, 1, 0, 1), (17, 14, 0, 1),
    (27, 14, 0, 'clrp'), (20, 14, 0, 2), (7, 14, 0, 1), (14, 15, 0, 1), (0, 0, 0, 'AND'), (0, 1, 0, 'AND'), (0, 2, 0, 'AND'), (0, 3, 0, 'AND'), (0, 4, 0, 'AND'), (0, 11, 0, 'AND'), (8, 14, 0, 0), (3, 0, 1, 1), (3, 1, 1, 1), (34, 14, 0, 1), (15, 15, 0, 0), (13, 15, 0, None),
    (13, 15, 0, 'n'), (20, 14, 0, 3), (7, 14, 0, 17), (14, 15, 0, 17), (0, 5, 0, 'AND'), (0, 7, 0, 'AND'), (0, 6, 0, 'AND'), (0, 8, 0, 'AND'), (0, 10, 0, 'AND'), (0, 13, 0, 'AND'), (6, 0, 0, 6), (3, 5, 1, 1), (3, 14, 2, 1), (5, 14, 2, 0), (1, 0, 0, 1), (18, 14, 0, 0),
    (27, 14, 0, 'setp'), (20, 14, 0, 4), (7, 14, 0, 2), (14, 15, 0, 2), (0, 0, 0, 'EOR'), (0, 1, 0, 'EOR'), (0, 2, 0, 'EOR'), (0, 3, 0, 'EOR'), (0, 4, 0, 'EOR'), (0, 11, 0, 'EOR'), (8, 14, 0, 1), (3, 0, 1, 2), (3, 1, 1, 2), (34, 14, 0, 2), (12, 14, 0, 0), (19, 14, 0, 0),
    (13, 15, 0, 'nv'), (20, 14, 0, 5), (7, 14, 0, 18), (14, 15, 0, 18), (0, 5, 0, 'EOR'), (0, 7, 0, 'EOR'), (0, 6, 0, 'EOR'), (0, 8, 0, 'EOR'), (0, 10, 0, 'EOR'), (0, 13, 0, 'EOR'), (6, 0, 0, 5), (3, 5, 1, 2), (3, 14, 2, 2), (28, 14, 0, 2), (38, 1, 0, 2), (17, 14, 0, 0),
    (27, 14, 0, 'clrc'), (20, 14, 0, 6), (7, 14, 0, 3), (14, 15, 0, 3), (0, 0, 0, 'CMP'), (0, 1, 0, 'CMP'), (0, 2, 0, 'CMP'), (0, 3, 0, 'CMP'), (0, 4, 0, 'CMP'), (0, 11, 0, 'CMP'), (8, 14, 0, 1), (3, 0, 1, 3), (3, 1, 1, 3), (34, 14, 0, 3), (16, 15, 0, 0), (21, 14, 0, 0),
    (13, 15, 0, 'v'), (20, 14, 0, 7), (7, 14, 0, 19), (14, 15, 0, 19), (0, 5, 0, 'CMP'), (0, 7, 0, 'CMP'), (0, 6, 0, 'CMP'), (0, 8, 0, 'CMP'), (0, 10, 0, 'CMP'), (0, 13, 0, 'CMP'), (6, 0, 0, 3), (3, 5, 1, 3), (3, 14, 2, 3), (28, 14, 0, 0), (38, 0, 0, 2), (22, 14, 0, 0),
    (27, 14, 0, 'setc'), (20, 14, 0, 8), (7, 14, 0, 4), (14, 15, 0, 4), (0, 0, 0, 'ADC'), (0, 1, 0, 'ADC'), (0, 2, 0, 'ADC'), (0, 3, 0, 'ADC'), (0, 4, 0, 'ADC'), (0, 11, 0, 'ADC'), (8, 14, 0, 2), (3, 0, 2, 4), (3, 1, 2, 4), (1, 4, 0, 2), (35, 14, 0, 3), (2, 10, 0, 0),
    (13, 15, 0, 'nc'), (20, 14, 0, 9), (7, 14, 0, 20), (14, 15, 0, 20), (0, 5, 0, 'ADC'), (0, 7, 0, 'ADC'), (0, 6, 0, 'ADC'), (0, 8, 0, 'ADC'), (0, 10, 0, 'ADC'), (0, 13, 0, 'ADC'), (6, 0, 0, 4), (3, 5, 2, 4), (3, 14, 2, 4), (36, 14, 0, 0), (30, 14, 0, 0), (33, 14, 0, 0),
    (27, 14, 0, 'ei'), (20, 14, 0, 10), (7, 14, 0, 5), (14, 15, 0, 5), (0, 0, 0, 'SBC'), (0, 1, 0, 'SBC'), (0, 2, 0, 'SBC'), (0, 3, 0, 'SBC'), (0, 4, 0, 'SBC'), (0, 11, 0, 'SBC'), (9, 14, 0, 1), (3, 0, 2, 5), (3, 1, 2, 5), (38, 4, 0, 2), (35, 14, 0, 0), (2, 12, 1, 0),
    (13, 15, 0, 'c'), (20, 14, 0, 11), (7, 14, 0, 21), (14, 15, 0, 21), (0, 5, 0, 'SBC'), (0, 7, 0, 'SBC'), (0, 6, 0, 'SBC'), (0, 8, 0, 'SBC'), (0, 10, 0, 'SBC'), (0, 13, 0, 'SBC'), (6, 0, 0, 0), (3, 5, 2, 5), (3, 14, 2, 5), (37, 14, 0, 0), (32, 14, 0, 0), (4, 12, 1, 0),
    (27, 14, 0, 'di'), (20, 14, 0, 12), (7, 14, 0, 6), (14, 15, 0, 6), (2, 0, 0, 0), (2, 1, 0, 0), (2, 2, 1, 0), (2, 3, 0, 0), (38, 4, 0, 1), (2, 1, 0, 1), (9, 14, 0, 0), (2, 0, 0, 2), (2, 1, 0, 2), (1, 4, 0, 1), (35, 14, 0, 1), (29, 14, 0, 0),
    (13, 15, 0, 'nz'), (20, 14, 0, 13), (7, 14, 0, 22), (14, 15, 0, 22), (2, 5, 0, 0), (2, 7, 0, 0), (2, 6, 0, 0), (2, 8, 0, 0), (2, 0, 0, 1), (2, 9, 0, 1), (6, 0, 0, 1), (2, 5, 0, 2), (5, 14, 2, 3), (28, 14, 0, 1), (15, 15, 0, 1), (31, 14, 0, 0),
    (27, 14, 0, 'clrv'), (20, 14, 0, 14), (7, 14, 0, 7), (14, 15, 0, 7), (4, 0, 0, 0), (4, 1, 0, 0), (4, 2, 0, 0), (4, 3, 0, 0), (4, 4, 0, 0), (1, 1, 0, 1), (10, 14, 0, 0), (1, 0, 0, 2), (1, 1, 0, 2), (27, 14, 0, 'notc'), (35, 14, 0, 2), (25, 14, 0, 0),
    (13, 15, 0, 'z'), (20, 14, 0, 15), (7, 14, 0, 23), (14, 15, 0, 23), (4, 5, 0, 0), (4, 7, 0, 0), (4, 6, 0, 0), (4, 8, 0, 0), (1, 0, 0, 1), (1, 9, 0, 1), (6, 10, 0, 2), (1, 5, 0, 2), (5, 14, 2, 2), (28, 14, 0, 3), (16, 15, 0, 1), (26, 14, 0, 0),
)
assert len(DESC) == 256


# ===========================================================================
# Instruction semantics
# ===========================================================================
#
# Shared routines invoked by the generated closures above. One entry point per family;
# addressing-mode work happens in _eff_addr, which is what charges the memory accesses
# that make up each instruction's cycle count.

def _eff_addr(cpu, mode):
    """Effective address for the regular addressing modes."""
    read = cpu.read
    if mode == M_DP:
        return cpu.dp + cpu._fetch()
    if mode == M_ABS:
        return cpu._fetch16()
    if mode == M_INDX:
        return cpu.dp + cpu.x
    if mode == M_IDXX:
        a = cpu.dp + ((cpu._fetch() + cpu.x) & 0xFF)
        return read(a) | (read(a + 1) << 8)
    if mode == M_DPX:
        return cpu.dp + ((cpu._fetch() + cpu.x) & 0xFF)
    if mode == M_DPY:
        return cpu.dp + ((cpu._fetch() + cpu.y) & 0xFF)
    if mode == M_ABSX:
        return (cpu._fetch16() + cpu.x) & 0xFFFF
    if mode == M_ABSY:
        return (cpu._fetch16() + cpu.y) & 0xFFFF
    if mode == M_IDXY:
        a = cpu.dp + cpu._fetch()
        base = read(a) | (read(a + 1) << 8)
        return (base + cpu.y) & 0xFFFF
    raise AssertionError("no effective address for mode %d" % mode)


def _tick(cpu, n):
    """Idle cycles: internal overhead inside an instruction, charged as CPU cycles."""
    if n:
        cpu.tick_cycles(n)


def _branch(cpu, offset):
    cpu.pc = (cpu.pc + offset) & 0xFFFF
    _tick(cpu, 2)


def run_family(cpu, family, mode, extra, ctx):
    """Execute one instruction. All state changes go through `cpu`."""
    read = cpu.read
    fetch = cpu._fetch

    if family == F_BASE:
        op = ctx
        if mode == M_RMWDPS:
            d = cpu.dp + fetch()
            s = cpu.dp + fetch()
            cpu.write8(d, _alu(cpu, op, read(d), read(s)))
        elif mode == M_MOVDPIMP:
            d = cpu.dp + fetch()
            imm = fetch()
            cpu.write8(d, _alu(cpu, op, read(d), imm))
        elif mode == M_INT:
            x = cpu.dp + cpu.x
            y = cpu.dp + cpu.y
            b = read(y)
            cpu.write8(y, _alu(cpu, op, read(x), b))
        elif mode == M_IMM:
            imm = fetch()
            a = cpu.a
            if op == "CMP":
                cpu.cmp8(a, imm)
            elif op == "MOV":
                cpu.a = imm
                cpu.set_zn(imm)
            else:
                cpu.a = _alu(cpu, op, a, imm)
        else:
            addr = _eff_addr(cpu, mode)
            if op == "MOV":
                cpu.a = read(addr)
                cpu.set_zn(cpu.a)
            else:
                cpu.a = _alu(cpu, op, cpu.a, read(addr))
        return

    if family == F_SHIFT:
        if mode == M_NONE and ctx >= 4:          # INC A / DEC A
            cpu.a = ((cpu.a + 1) if ctx == 5 else (cpu.a - 1)) & 0xFF
            cpu.set_zn(cpu.a)
            _tick(cpu, extra)
            return
        if mode == M_NONE:
            cpu.a = _shift(cpu, ctx, cpu.a)
            cpu.set_zn(cpu.a)
            _tick(cpu, extra)
            return
        addr = _eff_addr(cpu, mode)
        v = _shift(cpu, ctx, read(addr))
        cpu.write(addr, v)
        cpu.set_zn(v)
        _tick(cpu, extra)
        return

    if family == F_INCDEC:
        if ctx == 0:
            cpu.x = (cpu.x + 1) & 0xFF
            v = cpu.x
        elif ctx == 1:
            cpu.x = (cpu.x - 1) & 0xFF
            v = cpu.x
        elif ctx == 2:
            cpu.y = (cpu.y + 1) & 0xFF
            v = cpu.y
        else:
            cpu.y = (cpu.y - 1) & 0xFF
            v = cpu.y
        cpu.set_zn(v)
        _tick(cpu, extra)
        return

    if family == F_LDACC:
        if mode == M_IMM:
            cpu.a = fetch()
            cpu.set_zn(cpu.a)
        elif mode == M_INDX or mode == M_IDXXA:
            cpu.a = read(cpu.dp + cpu.x)
            cpu.set_zn(cpu.a)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
        else:
            cpu.a = read(_eff_addr(cpu, mode))
            cpu.set_zn(cpu.a)
        return

    if family == F_LD:
        if mode == M_IMM:
            v = fetch()
        elif mode == M_IDXXA:
            v = read(cpu.dp + cpu.x)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
        else:
            v = read(_eff_addr(cpu, mode))
        if ctx == 1:
            cpu.x = v
        else:
            cpu.y = v
        cpu.set_zn(v)
        return

    if family == F_ST:
        if mode == M_IDXXA:
            cpu.write8(cpu.dp + cpu.x, cpu.a)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
            return
        if mode == M_INDX:
            cpu.write8(cpu.dp + cpu.x, cpu.a)
            _tick(cpu, extra)
            return
        if mode == M_MOVDPIMP:
            d = cpu.dp + fetch()
            cpu.write8(d, fetch())
            return
        addr = _eff_addr(cpu, mode)
        cpu.write(addr, cpu.x if ctx == 1 else (cpu.y if ctx == 2 else cpu.a))
        return

    if family == F_TRANSFER:
        if ctx == 0:
            cpu.a = cpu.x
            cpu.set_zn(cpu.a)
        elif ctx == 1:
            cpu.a = cpu.y
            cpu.set_zn(cpu.a)
        elif ctx == 2:
            cpu.x = cpu.a
            cpu.set_zn(cpu.x)
        else:
            cpu.y = cpu.a
            cpu.set_zn(cpu.y)
        return

    if family == F_MOVXSP:
        cpu.x = cpu.sp
        cpu.set_zn(cpu.x)
        return
    if family == F_MOVSPX:
        cpu.sp = cpu.x
        return

    if family == F_16:
        _run_16(cpu, ctx)
        return

    if family == F_BIT:
        addr = cpu._fetch16()
        v = read(addr)
        bit = ctx & 0x0F
        cpu.write(addr, (v & ~(1 << bit)) if (ctx & 0x10) else (v | (1 << bit)))
        return

    if family == F_BITBRANCH:
        v = read(cpu.dp + fetch())
        bit = ctx & 0x0F
        if bool(v & (1 << bit)) == (not (ctx & 0x10)):
            rel = fetch()
            _branch(cpu, rel - 256 if rel >= 0x80 else rel)
        return

    if family == F_BRANCH:
        rel = fetch()
        off = rel - 256 if rel >= 0x80 else rel
        cond = ctx
        ps = cpu.ps
        take = (cond is None or
                (cond == "z" and ps & Z_FLAG) or
                (cond == "nz" and not ps & Z_FLAG) or
                (cond == "c" and ps & C_FLAG) or
                (cond == "nc" and not ps & C_FLAG) or
                (cond == "v" and ps & V_FLAG) or
                (cond == "nv" and not ps & V_FLAG) or
                (cond == "n" and ps & N_FLAG) or
                (cond == "nn" and not ps & N_FLAG))
        if take:
            cpu.pc = (cpu.pc + off) & 0xFFFF
            _tick(cpu, 2)
        return

    if family == F_CBNE:
        v = read(cpu.dp + (cpu.x if ctx else 0))
        rel = fetch()
        if v != cpu.a:
            _branch(cpu, rel - 256 if rel >= 0x80 else rel)
        return

    if family == F_DBNZ:
        if ctx:                                  # DBNZ Y,rel
            cpu.y = (cpu.y - 1) & 0xFF
            v = cpu.y
            rel = fetch()
        else:
            d = cpu.dp + fetch()
            v = (read(d) - 1) & 0xFF
            cpu.write8(d, v)
            rel = fetch()
        if v != 0:
            _branch(cpu, rel - 256 if rel >= 0x80 else rel)
        return

    if family == F_JMP:
        if ctx:
            base = cpu._fetch16()
            cpu.pc = read((base + cpu.x) & 0xFFFF) | \
                      (read((base + cpu.x + 1) & 0xFFFF) << 8)
        else:
            cpu.pc = cpu._fetch16()
        return

    if family == F_CALL:
        target = cpu._fetch16()
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.pc = target
        return

    if family == F_PCALL:
        u = fetch()
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.pc = 0xFF00 | u
        return

    if family == F_TCALL:
        lo = ctx * 2
        target = read(lo) | (read(lo + 1) << 8)
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.pc = target
        return

    if family == F_RET:
        lo = cpu._pop()
        hi = cpu._pop()
        cpu.pc = (hi << 8) | lo
        return

    if family == F_RET1:
        cpu.ps = cpu._pop()
        cpu.dp = 0x100 if (cpu.ps & P_FLAG) else 0
        lo = cpu._pop()
        hi = cpu._pop()
        cpu.pc = (hi << 8) | lo
        return

    if family == F_BRK:
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.ps |= B_FLAG
        cpu._push(cpu.ps)
        cpu.ps |= I_FLAG
        cpu.ps &= ~B_FLAG
        cpu.pc = read(VEC_IRQ) | (read(VEC_IRQ + 1) << 8)
        return

    if family == F_NOP:
        return

    if family == F_SLEEP:
        cpu.slept = True
        cpu.stop_reason = "sleep"
        return

    if family == F_STOP:
        cpu.stopped = True
        cpu.stop_reason = "stop"
        return

    if family == F_FLAG:
        k = ctx
        ps = cpu.ps
        if k == "clrc":
            cpu.ps = ps & ~C_FLAG
        elif k == "setc":
            cpu.ps = ps | C_FLAG
        elif k == "notc":
            cpu.ps = ps ^ C_FLAG
        elif k == "clrv":
            cpu.ps = ps & ~V_FLAG
        elif k == "clrp":
            cpu.ps = ps & ~P_FLAG
            cpu.dp = 0
        elif k == "setp":
            cpu.ps = ps | P_FLAG
            cpu.dp = 0x100
        elif k == "ei":
            cpu.ps = ps | I_FLAG
        elif k == "di":
            cpu.ps = ps & ~I_FLAG
        return

    if family == F_PUSH:
        cpu._push(cpu.a if ctx == 1 else cpu.x if ctx == 2 else
                  cpu.y if ctx == 3 else cpu.ps)
        return

    if family == F_POP:
        v = cpu._pop()
        if ctx == 0:
            cpu.a = v
            cpu.set_zn(v)
        elif ctx == 1:
            cpu.x = v
            cpu.set_zn(v)
        elif ctx == 2:
            cpu.y = v
            cpu.set_zn(v)
        else:
            cpu.ps = v
            cpu.dp = 0x100 if (v & P_FLAG) else 0
        return

    if family == F_CMPI:
        if mode == M_IMM:
            other = fetch()
        elif mode == M_DP:
            other = read(cpu.dp + fetch())
        else:
            other = read(cpu._fetch16())
        cpu.cmp8(cpu.x if ctx == 1 else cpu.y, other)
        return

    if family == F_MUL:
        r = cpu.y * cpu.a
        cpu.y = (r >> 8) & 0xFF
        cpu.a = r & 0xFF
        cpu.set_zn(cpu.y)
        _tick(cpu, 8)
        return

    if family == F_DIV:
        ya = (cpu.y << 8) | cpu.a
        sub = cpu.x << 9
        for _ in range(9):
            ya = ((ya << 1) | 0x01) & 0x1FFFF if ya & 0x10000 else (ya << 1) & 0x1FFFF
            if ya >= sub:
                ya ^= 0x01
            if ya & 0x01:
                ya = (ya - sub) & 0x1FFFF
        if (cpu.y & 0x0F) >= (cpu.x & 0x0F):
            cpu.ps |= H_FLAG
        else:
            cpu.ps &= ~H_FLAG
        cpu.a = ya & 0xFF
        cpu.y = (ya >> 9) & 0xFF
        if ya & 0x100:
            cpu.ps |= V_FLAG
        else:
            cpu.ps &= ~V_FLAG
        cpu.set_zn(cpu.a)
        _tick(cpu, 10)
        return

    if family in (F_DAA, F_DAS):
        if family == F_DAA:
            if (cpu.ps & C_FLAG) or cpu.a > 0x99:
                cpu.a = (cpu.a + 0x60) & 0xFF
                cpu.ps |= C_FLAG
            if (cpu.ps & H_FLAG) or ((cpu.a & 0x0F) > 9):
                cpu.a = (cpu.a + 6) & 0xFF
        else:
            if not (cpu.ps & C_FLAG) or cpu.a > 0x99:
                cpu.a = (cpu.a - 0x60) & 0xFF
                cpu.ps &= ~C_FLAG
            if not (cpu.ps & H_FLAG) or ((cpu.a & 0x0F) > 9):
                cpu.a = (cpu.a - 6) & 0xFF
        cpu.set_zn(cpu.a)
        _tick(cpu, 2)
        return

    if family == F_XCN:
        cpu.a = ((cpu.a >> 4) | (cpu.a << 4)) & 0xFF
        cpu.set_zn(cpu.a)
        _tick(cpu, 3)
        return

    if family in (F_OR1, F_MOV1, F_NOT1):
        addr = cpu._fetch16()
        bit = (addr >> 13) & 0x07
        real = addr & 0x1FFF
        v = read(real)
        if family == F_OR1:
            carry = 1 if (cpu.ps & C_FLAG) else 0
            b = (v >> bit) & 1
            if ctx == 0:
                carry |= b
            elif ctx == 1:
                carry &= b
            else:
                carry ^= b
            cpu.ps = (cpu.ps & ~C_FLAG) | (C_FLAG if carry & 1 else 0)
            _tick(cpu, 1)
        elif family == F_MOV1:
            if ctx:
                cpu.ps = (cpu.ps & ~C_FLAG) | (C_FLAG if v & (1 << bit) else 0)
            else:
                v = (v | (1 << bit)) if (cpu.ps & C_FLAG) else (v & ~(1 << bit))
                cpu.write(real, v)
            _tick(cpu, 2)
        else:
            cpu.write(real, v ^ (1 << bit))
            _tick(cpu, 2)
        return

    if family in (F_TSET, F_TCLR):
        addr = cpu._fetch16()
        v = read(addr)
        cpu.cmp8(cpu.a, v)                       # equality test, per the ISA note
        cpu.write(addr, (v | cpu.a) if family == F_TSET else (v & ~cpu.a))
        _tick(cpu, 2)
        return

    raise AssertionError("unhandled family %d" % family)


def _alu(cpu, op, a, b):
    """One ALU result with flags applied. CMP is flag-only."""
    if op == "OR":
        r = a | b
        cpu.set_zn(r)
        return r
    if op == "AND":
        r = a & b
        cpu.set_zn(r)
        return r
    if op == "EOR":
        r = a ^ b
        cpu.set_zn(r)
        return r
    if op == "ADC":
        return cpu.add8(a, b)
    if op == "SBC":
        return cpu.sub8(a, b)
    if op == "CMP":
        cpu.cmp8(a, b)
        return a
    if op == "MOV":
        cpu.set_zn(b)
        return b
    raise AssertionError("unknown ALU op %s" % op)


def _shift(cpu, kind, v):
    ps = cpu.ps
    if kind == 0:
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x80 else 0)
        return (v << 1) & 0xFF
    if kind == 1:
        c = 1 if ps & C_FLAG else 0
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x80 else 0)
        return ((v << 1) | c) & 0xFF
    if kind == 2:
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x01 else 0)
        return v >> 1
    if kind == 3:
        c = 0x80 if ps & C_FLAG else 0
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x01 else 0)
        return (v >> 1) | c
    if kind == 4:
        return (v - 1) & 0xFF
    if kind == 5:
        return (v + 1) & 0xFF
    raise AssertionError("unknown shift kind %d" % kind)


def _run_16(cpu, ctx):
    """The 16-bit dp operations. `cpu.pc` must be positioned at the operand byte.

    The operand address is resolved through _eff_addr so the PC advances exactly once
    per operand byte no matter which entry point ran the instruction. Fetching it here
    instead made the PC skip a byte, so a caller that had already fetched the address
    read the wrong word (ADDW $00FF + $0001 came out $0101 instead of $0100).
    """
    read = cpu.read
    if ctx == 2:                           # MOV dp,dp (16-bit copy)
        dst = cpu.dp + cpu._fetch()
        src = cpu.dp + cpu._fetch()
        lo = read(src)
        hi = read(src + 1)
        cpu.write8(dst, lo)
        cpu.write8(dst + 1, hi)
        return

    d = _eff_addr(cpu, M_DP)
    if ctx == 0:                           # MOVW YA,dp
        lo = read(d)
        hi = read(d + 1)
        cpu.a = lo
        cpu.y = hi
        cpu.set_zn16((hi << 8) | lo)
        return
    if ctx == 1:                           # MOVW dp,YA
        cpu.write8(d, cpu.a)
        cpu.write8(d + 1, cpu.y)
        return
    if ctx == 6:                           # INCW dp
        r = ((read(d + 1) << 8) | read(d)) + 1
        cpu.set_zn16(r & 0xFFFF)
        cpu.write8(d, r & 0xFF)
        cpu.write8(d + 1, (r >> 8) & 0xFF)
        _tick(cpu, 2)
        return
    if ctx == 7:                           # DECW dp
        r = (((read(d + 1) << 8) | read(d)) - 1) & 0xFFFF
        cpu.set_zn16(r)
        cpu.write8(d, r & 0xFF)
        cpu.write8(d + 1, (r >> 8) & 0xFF)
        _tick(cpu, 2)
        return
    if ctx == 5:                           # CMPW YA,dp
        lo = read(d)
        hi = read(d + 1)
        cpu.cmp16((cpu.y << 8) | cpu.a, (hi << 8) | lo)
        return
    if ctx == 3:                           # ADDW YA,dp
        lo = read(d)
        hi = read(d + 1)
        value = (hi << 8) | lo
        ya = (cpu.y << 8) | cpu.a
        low_carry = 1 if (lo + cpu.a) > 0xFF else 0
        ps = cpu.ps & ~(C_FLAG | H_FLAG | V_FLAG)
        if ((cpu.y & 0x0F) + (hi & 0x0F) + low_carry) & 0x10:
            ps |= H_FLAG
        # C is the carry out of bit 15 of the 16-bit sum. Note the sum must NOT be
        # given an extra carry-in: `ya + value` is a full 16-bit addition, so the carry
        # out of bit 7 is already inside it. Adding lowCarry again double-counted it and
        # made $00FF + $0001 come out $0101.
        word = ya + value
        if word > 0xFFFF:
            ps |= C_FLAG
        r16 = word & 0xFFFF
        if (~(ya ^ value) & (ya ^ r16) & 0x8000):
            ps |= V_FLAG
        ps = (ps | Z_FLAG) if r16 == 0 else (ps & ~Z_FLAG)
        ps = (ps | N_FLAG) if r16 & 0x8000 else (ps & ~N_FLAG)
        cpu.ps = ps
        cpu.y = (r16 >> 8) & 0xFF
        cpu.a = r16 & 0xFF
        return
    if ctx == 4:                           # SUBW YA,dp
        lo = read(d)
        hi = read(d + 1)
        value = (hi << 8) | lo
        ya = (cpu.y << 8) | cpu.a
        # Borrow from the low byte. The reference core writes this as
        # `l > 0xFF` on a uint32_t of a-lo, which is only true when a < lo; in Python
        # a-lo simply goes negative, so the condition has to be spelled out. Getting it
        # wrong made SUBW $0100-$0001 return $01FF instead of $00FF.
        borrow = 1 if cpu.a < lo else 0
        h = cpu.y - hi - borrow
        ps = cpu.ps & ~(C_FLAG | H_FLAG | V_FLAG)
        if h <= 0xFF:
            ps |= C_FLAG
        if not (((cpu.y & 0x0F) - (hi & 0x0F) - borrow) & 0x10):
            ps |= H_FLAG
        r16 = ((h & 0xFF) << 8) | ((cpu.a - lo) & 0xFF)
        if (ya ^ value) & (ya ^ r16) & 0x8000:
            ps |= V_FLAG
        ps = (ps | Z_FLAG) if r16 == 0 else (ps & ~Z_FLAG)
        ps = (ps | N_FLAG) if r16 & 0x8000 else (ps & ~N_FLAG)
        cpu.ps = ps
        cpu.y = (r16 >> 8) & 0xFF
        cpu.a = r16 & 0xFF
        return
    raise AssertionError("unknown 16-bit ctx %d" % ctx)


# ---------------------------------------------------------------------------
# Dispatch table
# ---------------------------------------------------------------------------

def _make_op(family, mode, extra, ctx):
    def op(cpu):
        run_family(cpu, family, mode, extra, ctx)
    return op


OPS = [_make_op(*DESC[op]) for op in range(256)]


# ---------------------------------------------------------------------------
# Disassembler
# ---------------------------------------------------------------------------
#
# Formatting follows the SPC700 manual: dp = $xx, !abs = $xxxx, (X) = [X],
# [dp+X] = [$xx+X], [dp]+Y = [$xx]+Y. Branch targets are resolved, so a mis-stepped
# decode shows up as a nonsense target instead of hiding.

_REL1 = {0x2F, 0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xD0, 0xF0}
_REL2 = {0x03, 0x13, 0x23, 0x33, 0x43, 0x53, 0x63, 0x73,
         0x83, 0x93, 0xA3, 0xB3, 0xC3, 0xD3, 0xE3, 0xF3, 0x2E, 0x6E, 0xDE}
_PUSH_WHAT = {0x2D: "A", 0x4D: "X", 0x6D: "Y", 0x0D: "PSW",
              0xAE: "A", 0xCE: "X", 0xEE: "Y", 0x8E: "PSW"}


def disasm_line(mem, addr):
    """(raw_bytes, text, next_addr) for the instruction at addr."""
    op = mem[addr]
    mn, n = OPCODE_TABLE[op]
    raw = bytes(mem[addr:addr + 1 + n])
    if op in _REL1:
        off = raw[1] - 256 if raw[1] >= 0x80 else raw[1]
        text = "%-10s $%04X" % (mn, (addr + 2 + off) & 0xFFFF)
    elif op in _REL2:
        off = raw[2] - 256 if raw[2] >= 0x80 else raw[2]
        if op in (0x2E, 0xDE):
            head = "CBNE $%02X%s" % (raw[1], "+X" if op == 0xDE else "")
        elif op == 0x6E:
            head = "DBNZ $%02X" % raw[1]
        else:
            head = "%s $%02X.%d" % (mn, raw[1], op >> 5)
        text = "%-10s -> $%04X" % (head, (addr + 3 + off) & 0xFFFF)
    elif op == 0xFE:
        off = raw[1] - 256 if raw[1] >= 0x80 else raw[1]
        text = "%-10s -> $%04X" % ("DBNZ Y", (addr + 2 + off) & 0xFFFF)
    elif mn in ("SET1", "CLR1"):
        text = "%-10s $%02X.%d" % (mn, raw[1], op >> 5)
    elif mn.startswith("TCALL"):
        text = "TCALL %d" % int(mn[5:])
    elif mn in ("PUSH", "POP"):
        text = "%s %s" % (mn, _PUSH_WHAT[op])
    elif op == 0x8F:
        # operand order follows the ENCODING: <dp address> then <immediate>. Spelled out
        # explicitly because a bare `$F1F0` left a careful reader concluding the driver
        # never writes $FA/$FB, when $024D/$0250 are exactly those writes.
        text = "%-10s dp $%02X,#$%02X" % (mn, raw[1], raw[2])
    elif op == 0xFA:
        text = "%-10s dp $%02X,dp $%02X" % (mn, raw[1], raw[2])
    elif n == 0:
        text = mn
    elif n == 1:
        text = "%-10s $%02X" % (mn, raw[1])
    else:
        text = "%-10s $%04X" % (mn, raw[1] | (raw[2] << 8))
    return raw, text, addr + 1 + n


def disasm(mem, start, end):
    """Linear sweep; returns [(addr, raw_bytes, text)]."""
    out = []
    at = start & 0xFFFF
    while at < end:
        raw, text, nxt = disasm_line(mem, at)
        out.append((at, raw, text))
        at = nxt
    return out



# Port-trace replay and a synthesised handshake.
#
# The FF5 driver's initialisation ($0267-$0270) waits on port $FE, which the MAIN CPU
# drives. A .spc restores only the SPC's own state, so a standalone boot never completes
# that handshake and never reaches the music loop at $028C. Two ways to fix that:
#
#   1. --port-trace FILE   replay a real capture of the main CPU's APU port writes
#   2. --synth-handshake   synthesise a plausible handshake, so the replay path and the
#                          downstream code can be exercised before a real capture exists
#
# FORMAT FOR --port-trace (CSV, header required):
#     frame,port,value
#     0,2140,170
#     0,2141,187
#     1,2140,0
#   frame : SNES frame number, 0-based, NTSC 60.0988 Hz
#   port  : the MAIN CPU side port, $2140-$2143. These map to the SPC's $F4-$F7
#           ($2140->$F4, $2141->$F5, $2142->$F6, $2143->$F7). Ports may also be given
#           on the SPC side ($F4-$F7); anything in 0xF4..0xF7 is taken as SPC-side.
#   value : 0-255; decimal or 0x-prefixed
# An optional fourth column `ns` (nanoseconds into the frame) places the write inside the
# frame; without it the write is applied at the start of the frame.
#
# If your capture tool can emit SPC cycles instead of frames, name the first column
# `cycles` and the replay will use SPC CPU cycles directly.

SNES_FRAME_HZ = 60.0988


def _num(text):
    """Parse an APU port/value field.

    Accepts `$2140`, `0x2140`, `8512` (decimal) and bare `2140`. A bare number is read as
    HEX when every character is a hex digit and it is >= 0x100, because APU ports are
    always written that way; otherwise it is decimal.
    """
    t = text.strip()
    if t.startswith("$"):
        return int(t[1:], 16)
    if t.lower().startswith("0x"):
        return int(t, 16)
    try:
        int(t, 10)
    except ValueError:
        return int(t, 16)
    dec = int(t, 10)
    if dec >= 0x100 and all(c in "0123456789abcdefABCDEF" for c in t):
        return int(t, 16)
    return dec


def load_port_trace(path):
    """Read a port trace into [(cpu_cycle, spc_port, value)], sorted by cycle."""
    import csv
    events = []
    with open(path, newline="", encoding="utf-8") as fh:
        rdr = csv.reader(fh)
        header = None
        for row in rdr:
            if not row or row[0].strip().startswith("#"):
                continue
            if header is None:
                header = [c.strip().lower() for c in row]
                continue
            rec = dict(zip(header, [c.strip() for c in row]))
            port = _num(rec["port"])
            value = _num(rec["value"]) & 0xFF
            if 0x2140 <= port <= 0x2143:
                spc_port = 0xF4 + (port - 0x2140)
            elif 0xF4 <= port <= 0xF7:
                spc_port = port
            else:
                raise ValueError("port $%X is not an APU port ($2140-$2143 or $F4-$F7)"
                                 % port)
            if "cycles" in rec:
                cyc = _num(rec["cycles"])
            else:
                frame = _num(rec["frame"])
                cyc = int(frame * (1024000 / 2) / SNES_FRAME_HZ)
                if "ns" in rec and rec["ns"]:
                    cyc += int(_num(rec["ns"]) * 1.024e6 / 2 / 1e9)
            events.append((cyc, spc_port, value))
    events.sort()
    return events


def synth_handshake(cpu):
    """Make port $FE yield an increasing non-zero byte on every read.

    The driver's wait loop is `MOV Y,dp $FE / BEQ back / INC A / CMP A,#$10 / BNE back`,
    so any sequence of 16 non-zero reads satisfies it. This is a diagnostic aid for
    exercising the replay path, NOT a model of the real handshake: it proves the driver
    moves past $0270, and nothing about what the real main CPU sends.
    """
    state = {"n": 0}

    real_read = cpu.read

    def read(addr, cycles=True):
        if (addr & 0xFFFF) == 0x00FE:
            state["n"] += 1
            cpu.port_in[2] = state["n"] & 0xFF or 1
        return real_read(addr, cycles)

    cpu.read = read
    return state


# ===========================================================================
# Command line
# ===========================================================================

def _parse_range(text):
    """'0x1B00-0x1BFF' or '1B00:1BFF' -> (lo, hi)."""
    t = text.replace("0x", "").replace("$", "")
    for sep in ("-", ":", ","):
        if sep in t:
            lo, hi = t.split(sep, 1)
            return int(lo, 16), int(hi, 16)
    v = int(t, 16)
    return v, v


def _parse_regs(text):
    """'0C,1C,4C,6C' or 'all' -> set of DSP register numbers, or None for all."""
    if text.strip().lower() in ("all", "*"):
        return None
    out = set()
    for part in text.replace("$", "").split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            lo, hi = part.split("-", 1)
            out.update(range(int(lo, 16), int(hi, 16) + 1))
        else:
            out.add(int(part, 16))
    return out


def build_arg_parser():
    p = argparse.ArgumentParser(
        prog="spc700run.py",
        description="Deterministic SPC700 + S-DSP register-file interpreter with a "
                    "write trace, for measuring the FF5 AKAO V3 driver.")
    p.add_argument("--spc", required=True, help="path to a .spc snapshot")
    g = p.add_mutually_exclusive_group()
    g.add_argument("--seconds", type=float, default=None,
                   help="run this many EMULATED seconds (SPC700 clock 1.024 MHz)")
    g.add_argument("--cycles", type=int, default=None,
                   help="run this many SPC700 CPU cycles (1 cycle = 2 clocks)")
    g.add_argument("--steps", type=int, default=None,
                   help="run at most this many instructions")
    g.add_argument("--note-ons", type=int, default=None,
                   help="run until this many note-ons (non-zero KON writes)")
    p.add_argument("--boot", choices=("snapshot", "ipl"), default="snapshot",
                   help="snapshot (default): restore the .spc state and start at its PC. "
                        "ipl: power-on state, run the IPL ROM from the reset vector.")
    p.add_argument("--entry", metavar="ADDR", default=None,
                   help="start at this ARAM address instead of the snapshot PC. Use "
                        "0x0200 for the FF5 driver's initialisation: the snapshot PC "
                        "($02A1 in 61 of 68 files) is the closing DBNZ of the driver's "
                        "loader loop, not an entry point, and starting there stalls.")
    p.add_argument("--entry-x", metavar="BYTE", default=None,
                   help="set X before entering (the FF5 init expects X = $FF)")
    p.add_argument("--dsp-trace", metavar="FILE",
                   help="write a CSV of DSP register writes "
                        "(cycles,clocks,pc,reg,voice,value)")
    p.add_argument("--dsp-regs", default="all",
                   help="which DSP registers to trace: 'all' or a list like 0C,1C,4C,6C "
                        "(default all)")
    p.add_argument("--aram-watch", action="append", default=[], metavar="LO-HI",
                   help="record writes to this ARAM range, e.g. 0x1B00-0x1BFF "
                        "(repeatable)")
    p.add_argument("--aram-trace", metavar="FILE",
                   help="CSV of watched ARAM writes (cycles,pc,addr,value)")
    p.add_argument("--no-irq", action="store_true",
                   help="do not model timer interrupts (use to falsify IRQ reliance)")
    p.add_argument("--stats", action="store_true",
                   help="print a summary: cycles, timing, DSP writes, timer config")
    p.add_argument("--json", metavar="FILE",
                   help="write the summary as JSON (for other tools)")
    p.add_argument("--port-trace", metavar="FILE",
                   help="replay a capture of the main CPU's APU port writes "
                        "(CSV frame,port,value with ports $2140-$2143 or $F4-$F7). This "
                        "drives the handshake at $0267-$0270 that a snapshot boot cannot "
                        "complete on its own.")
    p.add_argument("--synth-handshake", action="store_true",
                   help="diagnostic fallback: make port $FE return an increasing "
                        "non-zero byte so the driver's init wait loop is satisfied. "
                        "Proves the driver can move past $0270; models nothing real.")
    p.add_argument("--dump-zero-page", action="store_true",
                   help="after the run, print dp $00-$FF and any 16-bit pointers found")
    p.add_argument("--disasm", metavar="LO-HI",
                   help="disassemble an ARAM range after the run, e.g. 0x0260-0x02A0")
    return p


def main(argv=None):
    args = build_arg_parser().parse_args(argv)
    spc = SpcFile(args.spc)
    cpu = Spc700(model_irq=not args.no_irq)
    if args.boot == "ipl":
        cpu.load_ipl()
    else:
        cpu.load_snapshot(spc)
    if args.entry is not None:
        cpu.pc = int(args.entry, 16)
    if args.entry_x is not None:
        cpu.x = int(args.entry_x, 16) & 0xFF
    if args.port_trace:
        events = load_port_trace(args.port_trace)
        cpu.set_port_trace(events)
        print("loaded %d port writes from %s (first at cycle %d, last at %d)"
              % (len(events), args.port_trace, events[0][0] if events else -1,
                 events[-1][0] if events else -1))
    synth = synth_handshake(cpu) if args.synth_handshake else None

    lo = hi = -1
    for rng in args.aram_watch:
        a, b = _parse_range(rng)
        lo = a if lo < 0 else min(lo, a)
        hi = b if hi < 0 else max(hi, b)
    cpu.trace_aram_lo, cpu.trace_aram_hi = lo, hi

    if args.dsp_trace:
        cpu.trace_dsp = True
        cpu.dsp_filter = _parse_regs(args.dsp_regs)

    t0 = time.time()
    if args.note_ons is not None:
        reason = cpu.run_note_ons(args.note_ons)
    elif args.seconds is not None:
        reason = cpu.run_seconds(args.seconds)
    elif args.cycles is not None:
        reason = cpu.run(max_steps=0x7FFFFFFF,
                         stop=lambda c: c.cycles >= args.cycles)
    elif args.steps is not None:
        reason = cpu.run(max_steps=args.steps)
    else:
        parser = build_arg_parser()
        parser.error("one of --seconds, --cycles, --steps or --note-ons is required")
    wall = time.time() - t0

    emu_sec = cpu.cycles * CLOCKS_PER_CPU_CYCLE / SPC_CLOCK_HZ
    summary = {
        "spc": os.path.basename(args.spc),
        "pc": "$%04X" % spc.pc,
        "entry_used": "$%04X" % (int(args.entry, 16) if args.entry else spc.pc),
        "song_selector_a": "$%02X" % spc.a,
        "boot": args.boot,
        "stop_reason": reason,
        "instructions": cpu.instr_count,
        "cpu_cycles": cpu.cycles,
        "spc_clocks": cpu.cycles * CLOCKS_PER_CPU_CYCLE,
        "emulated_seconds": round(emu_sec, 6),
        "wall_seconds": round(wall, 3),
        "emulated_seconds_per_wall_second": round(emu_sec / wall, 3) if wall else None,
        "dsp_writes": cpu.dsp_writes,
        "note_ons": len(cpu.kon_events),
        "note_offs": len(cpu.koff_events),
        "timer_interrupts": cpu.timer_irq_count,
        "interrupts_taken": cpu.irq_entered,
        "f1_control": "$%02X" % cpu.f1,
        "timer_targets": ["$%02X" % t[1] for t in cpu.timers],
        "timer_enabled": [bool(cpu.f1 & (1 << i)) for i in range(3)],
        "dsp_end_state": {
            "MVOL_L": cpu.dsp_regs[0x0C], "MVOL_R": cpu.dsp_regs[0x1C],
            "EVOL_L": cpu.dsp_regs[0x2C], "EVOL_R": cpu.dsp_regs[0x3C],
            "KON": cpu.dsp_regs[0x4C], "KOFF": cpu.dsp_regs[0x5C],
            "FLG": cpu.dsp_regs[0x6C], "DIR": cpu.dsp_regs[0x5D],
            "ESA": cpu.dsp_regs[0x6D], "ENDX": cpu.dsp_regs[0x7C],
        },
        "final_pc": "$%04X" % cpu.pc,
        "final_sp": "$%02X" % cpu.sp,
        "final_psw": "$%02X" % cpu.ps,
        "port_trace": args.port_trace or None,
        "port_writes_applied": cpu.port_event_index,
        "synth_handshake_writes": (synth["n"] if synth else 0),
    }
    static_ok = {
        "DIR_5D": cpu.dsp_regs[0x5D] == spc.dsp[0x5D],
        "ESA_6D": cpu.dsp_regs[0x6D] == spc.dsp[0x6D],
        "MVOL_0C": cpu.dsp_regs[0x0C] == spc.dsp[0x0C],
        "MVOL_1C": cpu.dsp_regs[0x1C] == spc.dsp[0x1C],
    }
    summary["static_dsp_anchors_match"] = static_ok

    if args.dsp_trace:
        with open(args.dsp_trace, "w", encoding="utf-8", newline="\n") as fh:
            fh.write("cycles,clocks,pc,reg,voice,value,name\n")
            for cyc, pc, reg, val in cpu.dsp_write_log:
                fh.write("%d,%d,$%04X,$%02X,%d,$%02X,%s\n" %
                         (cyc, cyc * CLOCKS_PER_CPU_CYCLE, pc, reg, reg >> 4, val,
                          dsp_reg_name(reg)))
        print("wrote %d DSP writes to %s" % (len(cpu.dsp_write_log), args.dsp_trace))

    if args.aram_trace:
        with open(args.aram_trace, "w", encoding="utf-8", newline="\n") as fh:
            fh.write("cycles,pc,addr,value\n")
            for cyc, pc, addr, val in cpu.aram_watch_log:
                fh.write("%d,$%04X,$%04X,$%02X\n" % (cyc, pc, addr, val))
        print("wrote %d watched ARAM writes to %s" %
              (len(cpu.aram_watch_log), args.aram_trace))

    if args.json:
        with open(args.json, "w", encoding="utf-8", newline="\n") as fh:
            json.dump(summary, fh, indent=2, sort_keys=True)
        print("wrote summary to %s" % args.json)

    if args.stats or not (args.dsp_trace or args.aram_trace or args.json):
        print("=== %s ===" % summary["spc"])
        for k in ("boot", "pc", "entry_used", "song_selector_a", "stop_reason",
                  "instructions",
                  "cpu_cycles", "spc_clocks", "emulated_seconds", "wall_seconds",
                  "emulated_seconds_per_wall_second", "dsp_writes", "note_ons",
                  "note_offs", "timer_interrupts", "interrupts_taken", "f1_control",
                  "timer_targets", "timer_enabled", "final_pc", "final_sp",
                  "final_psw", "port_trace", "port_writes_applied",
                  "synth_handshake_writes"):
            print("  %-32s %s" % (k, summary[k]))
        print("  %-32s %s" % ("static_dsp_anchors_match", static_ok))
        print("  %-32s %s" % ("dsp_end_state", summary["dsp_end_state"]))

    if args.dump_zero_page:
        print("--- zero page ---")
        for row in range(0, 0x100, 16):
            print("  $%02X: %s" % (row, " ".join("%02X" % cpu.ram[row + i]
                                                 for i in range(16))))
        print("--- 16-bit pointers in dp pointing into $0200-$3100 ---")
        for d in range(0, 0x100, 2):
            v = cpu.ram[d] | (cpu.ram[d + 1] << 8)
            if 0x0200 <= v < 0x3100:
                print("  dp $%02X -> $%04X" % (d, v))

    if args.disasm:
        a, b = _parse_range(args.disasm)
        print("--- disassembly $%04X-$%04X ---" % (a, b))
        for at, raw, text in disasm(cpu.ram, a, b):
            print("  $%04X: %-12s %s" % (at, raw.hex(" ").upper(), text))

    return 0


if __name__ == "__main__":
    sys.exit(main())
