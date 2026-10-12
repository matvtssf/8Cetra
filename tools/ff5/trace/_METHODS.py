# Authoritative source for the interpreter-class methods that the assembler substitutes
# into spc700run.py. Each block must start with "    def <name>(" at class indent.
#
# Only methods that have needed correcting live here; the rest of the class stays in
# spc700run.py. Keeping them here means re-running _assemble.py cannot silently revert
# a fix (which happened once with tick_cycles and once with write8).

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

