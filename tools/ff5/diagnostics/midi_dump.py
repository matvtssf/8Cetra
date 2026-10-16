"""scratch/lead/midi_dump.py -- a minimal SMF reader, so a reference MIDI can be compared with our decode.

Written because the reference for FF5 is the user's own VGMTrans/MML-sourced MIDI set under
`I:\\Music Work\\SPC\\ff5\\`, and nothing in the tree reads a MIDI on the command line.

USAGE:
    python scratch/lead/midi_dump.py notes  <file.mid> [track]
    python scratch/lead/midi_dump.py bends  <file.mid> [track]
    python scratch/lead/midi_dump.py summary <file.mid>
"""
import struct
import sys
from collections import defaultdict


def read_vlq(data, pos):
    value = 0
    while True:
        b = data[pos]
        pos += 1
        value = (value << 7) | (b & 0x7F)
        if not (b & 0x80):
            return value, pos


def parse(path):
    data = open(path, 'rb').read()
    assert data[:4] == b'MThd', 'not a MIDI file'
    header_len = struct.unpack('>I', data[4:8])[0]
    fmt, ntrks, division = struct.unpack('>HHH', data[8:14])
    pos = 8 + header_len
    tracks = []
    for _ in range(ntrks):
        assert data[pos:pos + 4] == b'MTrk', 'expected MTrk at %d' % pos
        length = struct.unpack('>I', data[pos + 4:pos + 8])[0]
        body = data[pos + 8:pos + 8 + length]
        pos += 8 + length
        tracks.append(body)
    return fmt, division, tracks


def events(body):
    """Yield (tick, status-nibble, channel, d1, d2) with running status resolved."""
    pos = 0
    tick = 0
    running = None
    end = len(body)
    while pos < end:
        delta, pos = read_vlq(body, pos)
        tick += delta
        if pos >= end:
            break
        status = body[pos]
        if status & 0x80:
            pos += 1
            if status < 0xF0:
                running = status
        else:
            status = running
            if status is None:
                raise ValueError('running status with no prior status')
        if status == 0xFF:
            meta = body[pos]
            pos += 1
            length, pos = read_vlq(body, pos)
            payload = body[pos:pos + length]
            pos += length
            yield tick, 0xFF, meta, payload, None
            continue
        if status in (0xF0, 0xF7):
            length, pos = read_vlq(body, pos)
            pos += length
            continue
        kind = status & 0xF0
        chan = status & 0x0F
        if kind in (0x80, 0x90, 0xA0, 0xB0, 0xE0):
            d1, d2 = body[pos], body[pos + 1]
            pos += 2
        elif kind in (0xC0, 0xD0):
            d1, d2 = body[pos], None
            pos += 1
        else:
            raise ValueError('bad status %02X' % status)
        yield tick, kind, chan, d1, d2


def notes(path, only_track=None):
    fmt, division, tracks = parse(path)
    out = defaultdict(list)
    for ti, body in enumerate(tracks):
        if only_track is not None and ti != only_track:
            continue
        pending = defaultdict(list)
        on = {}
        for tick, kind, chan, d1, d2 in events(body):
            if kind == 0x90 and d2 and d2 > 0:
                on.setdefault(chan, []).append((tick, d1, d2))
            elif kind in (0x80,) or (kind == 0x90 and (d2 == 0 or d2 is None)):
                stack = on.get(chan)
                if stack:
                    t0, note, vel = stack.pop()
                    out[ti].append((t0, note, vel, tick - t0))
    return fmt, division, out


def summary(path):
    fmt, division, tracks = parse(path)
    print('%s: format %d, %d track(s), division %d' % (path, fmt, len(tracks), division))
    for ti, body in enumerate(tracks):
        name = None
        counts = defaultdict(int)
        first = last = 0
        for tick, kind, a, b, c in events(body):
            counts[kind] += 1
            last = tick
            if kind == 0xFF and a == 0x03:
                name = b.decode('latin-1', 'replace')
        lo = hi = None
        for t0, note, vel, dur in notes(path, ti)[2].get(ti, []):
            lo = note if lo is None else min(lo, note)
            hi = note if hi is None else max(hi, note)
        print('  track %2d: %-24s events %-5d notes %-5d range %s-%s endTick %d' % (
            ti, name or '-', sum(counts.values()),
            len(notes(path, ti)[2].get(ti, [])), lo, hi, last))


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    mode, path = sys.argv[1], sys.argv[2]
    track = int(sys.argv[3]) if len(sys.argv) > 3 else None
    if mode == 'summary':
        summary(path)
        return 0
    fmt, division, out = notes(path, track)
    if mode == 'notes':
        for ti in sorted(out):
            rows = sorted(out[ti])
            print('track %d: %d notes' % (ti, len(rows)))
            for t0, note, vel, dur in rows:
                print('  tick=%-7d note=%-4d vel=%-4d dur=%d' % (t0, note, vel, dur))
    elif mode == 'bends':
        fmt, division, tracks = parse(path)
        for ti, body in enumerate(tracks):
            if track is not None and ti != track:
                continue
            for tick, kind, chan, d1, d2 in events(body):
                if kind == 0xE0:
                    value = ((d2 << 7) | d1) - 8192
                    print('track %d tick=%-7d chan=%d pitchbend=%d (%.2f semitones)' % (
                        ti, tick, chan, value, value / 8192.0 * 2.0))
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())
