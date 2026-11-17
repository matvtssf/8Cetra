import io
import os
import re
import glob

# RESOLVED FROM THIS FILE, NOT HARDCODED. `ui` used to be the literal
# `C:\AI_Work\Akao_Sequencer\ui`, which is correct on exactly one machine at one checkout location. Move
# the repo (or run a copy) and `glob` returns nothing: the audit printed "0 declared signals, 0
# connected" and exited 0 - a green check that scanned no files at all, which is the same class of
# defect this audit was written to catch.
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ui = os.path.join(REPO_ROOT, 'ui')

# An empty scan is a FAILURE, not a pass. Without this, a moved/renamed `ui/` produced the most
# reassuring possible output ("=== UNCONNECTED (0) ===") from the least possible evidence.
if not glob.glob(os.path.join(ui, '*.h')):
    print('signal_audit: no headers found under %s' % ui)
    print('signal_audit: refusing to report success on an empty scan')
    raise SystemExit(2)

# THE SCAN MUST COVER EVERY FILE THAT CONNECTS, NOT ONLY shell.cpp.
#
# The first version of this audit looked for `connect(...)` in `shell.cpp` alone and reported
# `SampleViewPane::sampleSelected` as unconnected. It is connected — by `InstrumentPanel`, which owns the pane
# and is the right owner for it. An audit that assumes one owner invents defects, which is worse than the
# check it replaced because it sends someone to fix working code.
all_ui = ''
for path in sorted(glob.glob(os.path.join(ui, '*.cpp'))):
    all_ui += io.open(path, encoding='utf-8').read()

# Signals that are genuinely internal to their own widget, with the reason. An allow-list is required and it
# must state WHY: an allow-list without reasons becomes a place to hide defects.
INTERNAL = {
    'tabChanged': 'the rack switches its own stack; the shell drives the tabs',
    'keyPressed': 'the on-screen keyboard sounds notes itself',
    'keyReleased': 'the on-screen keyboard sounds notes itself',
    'modulationChanged': 'the dialog applies on accept',
    'trackHeaderClicked': 'the pane handles its own header click',
    'playPauseRequested': 'owned by the transport strip, connected inside it',
    'stopRequested': 'owned by the transport strip',
    'rewindRequested': 'owned by the transport strip',
    'loopRequested': 'owned by the transport strip',
    'reverbToggled': 'owned by the transport strip',
    'snapRequested': 'owned by the transport strip',
    'tempoCommitted': 'owned by the transport strip',
    'fileNewRequested': 'owned by the menu action',
    'fileOpenRequested': 'owned by the menu action',
    'fileSaveRequested': 'owned by the menu action',
    'fileExportRequested': 'owned by the menu action',
    # INTENTIONALLY unconnected, with the reason and the decision recorded. The bank is `const`, so there
    # is nothing to write; the pane renders the envelope the audio plays and its knobs are DISABLED so the
    # affordance matches the behaviour. Whoever builds envelope editing connects this.
    'fieldsChanged': 'envelope editing not implemented - knobs disabled, see envelope_pane.h',
    # The piano roll's own Auto-Slur badge (2026-11-16, a99d83bb): the toggle is applied INSIDE the view -
    # `setAutoSlurEnabled` feeds `allowSlurOverlapInSpan`, which is what lets the next note overlap by a slur - so
    # the shipped behaviour does not depend on a consumer. Nothing in the shell reads it today; whoever persists
    # the setting (it is per session, not saved) connects it rather than re-deriving the state by polling.
    'autoSlurChanged': 'the piano roll applies the toggle itself (allowSlurOverlapInSpan); no shell consumer yet',
}

declared = {}
for path in sorted(glob.glob(os.path.join(ui, '*.h'))):
    name = os.path.basename(path)
    lines = io.open(path, encoding='utf-8').read().split('\n')
    in_signals = False
    for line in lines:
        if re.match(r'^\s*signals\s*:', line):
            in_signals = True
            continue
        if re.match(r'^\s*(public|private|protected|signals)\s*:', line):
            in_signals = False
            continue
        if not in_signals:
            continue
        m = re.match(r'^\s*void\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(', line)
        if m:
            declared.setdefault(m.group(1), []).append(name)

unconnected = []
internal = []
for sig, owners in sorted(declared.items()):
    if re.search(r'&\w+::' + sig + r'\b', all_ui):
        continue
    if sig in INTERNAL:
        internal.append((sig, INTERNAL[sig]))
    else:
        unconnected.append((sig, owners))

print('files scanned: %d headers, %d sources' %
      (len(glob.glob(os.path.join(ui, '*.h'))), len(glob.glob(os.path.join(ui, '*.cpp')))))
print('declared signals:', len(declared))
print('connected somewhere in ui/:', len(declared) - len(unconnected) - len(internal))
print('internal, with the reason:', len(internal))
print()
print('=== UNCONNECTED (%d) ===' % len(unconnected))
for sig, owners in unconnected:
    print('  %-24s declared in %s' % (sig, ','.join(owners)))
if not unconnected:
    print('  (none)')

# SAID OUT LOUD, IN THE LOG, BECAUSE THE EXIT CODE DOES NOT SAY IT. This tool always exits 0 when it
# can run at all; the gate wired in tests/signal_audit.cmake therefore passes even with unconnected
# signals present. Printing the caveat here means the ctest log cannot be read as a clean bill of
# health without the number right above it.
print()
print('RESULT: %d unconnected signal(s).' % len(unconnected))
# AUDIT 04 T-05: this used to always exit 0, so `gate_signal_audit` could never fail. An unconnected
# signal is exactly what the gate exists to catch; the exit code now says so and ctest goes red.
print('        Exit 0 means ZERO unconnected signals. See docs/29-unconnected-signals.md.')
if unconnected:
    raise SystemExit(1)
raise SystemExit(0)
