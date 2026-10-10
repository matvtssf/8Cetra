import io
import re
import glob

ui = r'C:\AI_Work\Akao_Sequencer\ui'

# THE SCAN MUST COVER EVERY FILE THAT CONNECTS, NOT ONLY shell.cpp.
#
# The first version of this audit looked for `connect(...)` in `shell.cpp` alone and reported
# `SampleViewPane::sampleSelected` as unconnected. It is connected — by `InstrumentPanel`, which owns the pane
# and is the right owner for it. An audit that assumes one owner invents defects, which is worse than the
# check it replaced because it sends someone to fix working code.
all_ui = ''
for path in sorted(glob.glob(ui + r'\*.cpp')):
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
}

declared = {}
for path in sorted(glob.glob(ui + r'\*.h')):
    name = path.rsplit('\\', 1)[-1]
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

print('files scanned: %d headers, %d sources' % (len(glob.glob(ui + r'\*.h')), len(glob.glob(ui + r'\*.cpp'))))
print('declared signals:', len(declared))
print('connected somewhere in ui/:', len(declared) - len(unconnected) - len(internal))
print('internal, with the reason:', len(internal))
print()
print('=== UNCONNECTED (%d) ===' % len(unconnected))
for sig, owners in unconnected:
    print('  %-24s declared in %s' % (sig, ','.join(owners)))
if not unconnected:
    print('  (none)')
