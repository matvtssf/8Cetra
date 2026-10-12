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
