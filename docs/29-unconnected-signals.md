# 29 — Three signals that were declared, emitted, and never connected

Found while building a mechanical check for a defect class that no previous test could see. Recorded because
two of the three are still open, and because the way they hid is the reusable lesson.

## The class of defect

`ui/shell.cpp` wires the panes with `connect(...)`. A signal that is declared in a header and **never
connected** produces a feature that looks finished: the widget draws, the interaction runs, the signal fires
— into nothing. No test noticed, because a test of the VIEW exercises the view.

### `PianoRollView::noteStartMoved` — FIXED this round

Declared, emitted on every committed time drag, and **never connected**. Dragging a note to change its
timing did nothing at all, silently. That is the user's original item 5.

Worse, my own headless check reported it as *working*:

```
note drag: commits=1 → "a horizontal drag commits exactly once"
```

That check **wires its own temporary lambda** to count emissions. A self-test that connects the signal it is
testing cannot see that the application never does. It proved the gesture emits; the connection, which is
what makes it a feature, was untested.

Now connected, with three distinct outcomes reported in the user's own language rather than a raw core
string, and both numbers on success:

* `status.move.looped` — this track uses counted loops/branches, so a note cannot be moved in time (every
  FF7 track)
* `status.move.refused` — no expressible distance for this note (the catalog's pre-existing key)
* `status.move.nowhere` — no room to move
* `status.move.done` — `note moved 144 ticks (asked 800)`

### `EnvelopePane::fieldsChanged` — RESOLVED: the pane is now honestly read-only

The header states the contract plainly:

> "The fields changed. The pane does not write to the bank: the shell owns that, because a bank write costs a
> Player rebuild and one rebuild per pixel of a drag is not a gesture anyone wants."

**Nothing connects it.** So turning one of the eight envelope knobs redraws the curve, emits into the void,
and the artifact's own bytes never change — the edit is not applied, not saved and not undoable.

**The three questions, answered from the code:**

1. **Who writes?** Not the shell. `InstrumentPanel` builds the pane (`instrument_panel.cpp:234`) and holds the
   bank — so the header's comment named the wrong owner.
2. **Is the bank mutable?** **No.** It is held as `const AkaoBank*` (`instrument_panel.h:187`). There is
   nothing to write to, which is why no amount of connecting the signal would have worked.
3. **What would editing cost?** Either mutating the parsed bank and paying a `Player` rebuild per write, or
   writing the flattened image the bank was parsed from. Both are real work, and the second is a different
   owner again.

**So the pane stops lying instead of half-implementing editing.** The knobs had working drag gestures, a
`Qt::SizeVerCursor` saying "drag me", and a value ring that turned — all changing a picture. They are now
`setEnabled(false)`, the drag cursor is gone, and the tooltip says why in the user's language:

> `shown as played; editing the envelope is not implemented yet` (`instrument.knob.readonly`)

The pane's own header already described it correctly — a faithful render of the level generator, the same
`chip::spu::Envelope::configure(adsrFromFields(fields))` the audio steps — so this makes the affordance match
the description rather than pretending to be an editor.

**The signal is KEPT, not deleted, with the reason written beside it.** Whoever builds editing needs it, and an
explained signal is a better hint than a missing one. `tools/signal_audit.py` lists it as an intentional
exemption with that reason, so the audit reports *it* as explained rather than as an oversight — the audit's
overall unconnected count is 3, listed below, and not 0.

### `SampleViewPane::sampleSelected` — NOT a defect; my first audit invented it

`InstrumentPanel` connects it at `instrument_panel.cpp:218`. It is the pane's OWNER doing the connecting, which
is the right place.

My first version of the audit reported it as unconnected because the audit looked for `connect(...)` in
`shell.cpp` **alone**. An audit that assumes one owner does not just miss defects — it **invents** them, and
sends someone to change working code. The corrected version scans every `ui/*.cpp`. The lesson is worth more
than the check: the assumption was hidden inside the tool, where no review of the code would have found it.
**[measured 2026-10-12]** it now reports **48 declared, 42 connected, 3 internal, 3 genuinely unconnected** —
the counts have moved since this paragraph was first written, because `ui/` has grown.

### The rest are benign, and checked individually

Three are internal with a stated reason — `tabChanged` (the rack switches its own stack),
`keyPressed`/`keyReleased` (the on-screen keyboard sounds notes itself) — and the transport strip's own signals
are connected inside the strip. I checked each rather than assuming, which is the point of enumerating.

## The check that now exists: `tools/signal_audit.py`

It parses every `ui/*.h` for names under `signals:`, then asserts each appears in a `connect(...)` somewhere in
`ui/`, with an allow-list for the genuinely internal ones that states WHY each is exempt.

```
files scanned: 26 headers, 26 sources
declared signals: 48
connected somewhere in ui/: 42
internal, with the reason: 3

=== UNCONNECTED (3) ===
  bodyWidthChanged         declared in piano_roll_view.h
  saveRequested            declared in instrument_panel.h
  verticalZoomChanged      declared in arrangement_view.h

RESULT: 3 unconnected signal(s).
        Exit 0 means "the audit ran", NOT "zero unconnected signals".
```

That is the whole audit. The three signals it currently classes as intentional exemptions — each with its
reason — are `fieldsChanged` (`envelope_pane.h`), `modulationChanged` (`modulation_dialog.h`) and `tabChanged`
(`effect_rack_view.h`). The `INTERNAL` allow-list in the tool holds 17 names, but only the ones that are
actually declared and unconnected are reported, which is why the printed count is 3 and not 17 — the rest are
connected inside their own widget, or no longer declared at all.

It would have caught `noteStartMoved` mechanically instead of needing me to read the right 200 lines at the
right moment.

**It cannot verify a connection WORKS, only that it exists.** That is why the zoom buttons are pressed
(`zoomWiring ... roundTrip=PASS`) and the region drag is driven (`regionDrag requestedTick=1760`) rather than
merely inspected.

**It is now wired into ctest as `gate_signal_audit`** — `tests/signal_audit.cmake`, included from
`tests/CMakeLists.txt` (2026-10-12). Before that it was a deliberate manual step; a source-level check that
nobody runs is how a declared-but-unconnected signal survives to a release, so ctest re-runs it.

**Be honest about what the gate is worth.** `tools/signal_audit.py` has no `sys.exit()` at all — it prints what
it finds and exits 0 — so the gate **cannot fail on an unconnected signal**. It is green *today*, with the 3
above still unconnected. Its value is narrower and real: ctest re-runs the audit and records even a *passing*
test's output in `Testing/Temporary/LastTest.log`, so a **fourth** unconnected signal shows up in the log on
the next run. The tool now prints that caveat on its own last line, so the log cannot be read as a clean bill
of health, and `docs/20 §20.6.5` says the same thing.

**A green `gate_signal_audit` does not mean "zero unconnected signals".** Turning it from a "the audit ran"
gate into a real defect gate means making the tool exit non-zero — which needs the 3 signals above either
fixed or explicitly allow-listed first. That is open work, not something this note can wish away.
