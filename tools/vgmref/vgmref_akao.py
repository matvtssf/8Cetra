"""A port of VGMTrans' AKAO event walk, used as an independent reference.

Every control-flow and operand-length rule here is transcribed from
`vgmtrans/src/main/formats/Akao/AkaoSeq.cpp` (zlib licence), which is kept next
to this file under `scratch/vgm_ref/` for citation:

  * AkaoTrack::readEvent()                    -- the whole walk
  * AkaoSeq::LoadEventMap()                   -- VERSION_1_0 / VERSION_1_1 map
  * AkaoSeq::parseHeader()/parseTrackPointers()
  * AkaoSeq::getTempoInBPM()
  * VGMSeq::loadTracksMain() + SeqTrack::loadTrackMainLoop()  -- stop rules
  * SeqTrack::onEvent()/isOffsetUsed()        -- visited-address bookkeeping

It is NOT derived from this project's decoder. Where the two disagree, this
file is the VGMTrans side of the comparison.

Read mode matters. VGMTrans reads a sequence three times (ADD_TO_UI,
FIND_DELTA_LENGTH, CONVERT_TO_MIDI). This port models READMODE_ADD_TO_UI,
because that is the pass that produces the event list a human compares against
and the one the `0xA0..0xFF` map above is written for. Consequences that are
easy to get wrong, all preserved here:

  * an 0xEF CPU-conditional jump is *never taken* on its first visit; the
    destination is only remembered and used if the instruction is read again;
  * an 0xEE unconditional jump to an already-visited destination only stops the
    track on the *second* visit, because `addLoopForever` is the call that
    records the event for that offset (see EVENT_UNCONDITIONAL_JUMP);
  * 0xC9/0xCA back-edges have no revisit guard at all in the reference, so this
    port bounds them (--loop-guard) and says so, rather than hanging.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field

# --- constants straight from AkaoSeq.cpp -----------------------------------

DELTA_TIME_TABLE = (192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4)
NOTE_VELOCITY = 127
PPQN = 0x30

VERSION_1_0 = "1_0"
VERSION_1_1 = "1_1"
VERSION_1_2 = "1_2"
VERSION_2 = "2"
VERSION_3_0 = "3_0"
VERSION_3_2 = "3_2"

VERSION_ORDER = [VERSION_1_0, VERSION_1_1, VERSION_1_2, VERSION_2, VERSION_3_0, VERSION_3_2]


def version_ge(a: str, b: str) -> bool:
    return VERSION_ORDER.index(a) >= VERSION_ORDER.index(b)


def version_le(a: str, b: str) -> bool:
    return VERSION_ORDER.index(a) <= VERSION_ORDER.index(b)


# event_map, VERSION_1_0 branch (AkaoSeq::LoadEventMap). Values are the names
# used by the reference; EVENT_UNIMPLEMENTED has no case in the switch and so
# falls to default -> addUnknown + return false.
V1_EVENT_MAP = {
    0xA0: "END",
    0xA1: "PROGCHANGE",
    0xA2: "ONE_TIME_DURATION",
    0xA3: "VOLUME",
    0xA4: "PITCH_SLIDE",
    0xA5: "OCTAVE",
    0xA6: "INCREMENT_OCTAVE",
    0xA7: "DECREMENT_OCTAVE",
    0xA8: "EXPRESSION",
    0xA9: "EXPRESSION_FADE",
    0xAA: "PAN",
    0xAB: "PAN_FADE",
    0xAC: "NOISE_CLOCK",
    0xAD: "ADSR_ATTACK_RATE",
    0xAE: "ADSR_DECAY_RATE",
    0xAF: "ADSR_SUSTAIN_LEVEL",
    0xB0: "ADSR_DECAY_RATE_AND_SUSTAIN_LEVEL",
    0xB1: "ADSR_SUSTAIN_RATE",
    0xB2: "ADSR_RELEASE_RATE",
    0xB3: "RESET_ADSR",
    0xB4: "VIBRATO",
    0xB5: "VIBRATO_DEPTH",
    0xB6: "VIBRATO_OFF",
    0xB7: "ADSR_ATTACK_MODE",
    0xB8: "TREMOLO",
    0xB9: "TREMOLO_DEPTH",
    0xBA: "TREMOLO_OFF",
    0xBB: "ADSR_SUSTAIN_MODE",
    0xBC: "PAN_LFO",
    0xBD: "PAN_LFO_DEPTH",
    0xBE: "PAN_LFO_OFF",
    0xBF: "ADSR_RELEASE_MODE",
    0xC0: "TRANSPOSE_ABS",
    0xC1: "TRANSPOSE_REL",
    0xC2: "REVERB_ON",
    0xC3: "REVERB_OFF",
    0xC4: "NOISE_ON",
    0xC5: "NOISE_OFF",
    0xC6: "PITCH_MOD_ON",
    0xC7: "PITCH_MOD_OFF",
    0xC8: "LOOP_START",
    0xC9: "LOOP_UNTIL",
    0xCA: "LOOP_AGAIN",
    0xCB: "RESET_VOICE_EFFECTS",
    0xCC: "SLUR_ON",
    0xCD: "SLUR_OFF",
    0xCE: "NOISE_ON_DELAY_TOGGLE",
    0xCF: "NOISE_DELAY_TOGGLE",
    0xD0: "LEGATO_ON",
    0xD1: "LEGATO_OFF",
    0xD2: "PITCH_MOD_ON_DELAY_TOGGLE",
    0xD3: "PITCH_MOD_DELAY_TOGGLE",
    0xD4: "PITCH_SIDE_CHAIN_ON",
    0xD5: "PITCH_SIDE_CHAIN_OFF",
    0xD6: "PITCH_TO_VOLUME_SIDE_CHAIN_ON",
    0xD7: "PITCH_TO_VOLUME_SIDE_CHAIN_OFF",
    0xD8: "TUNING_ABS",
    0xD9: "TUNING_REL",
    0xDA: "PORTAMENTO_ON",
    0xDB: "PORTAMENTO_OFF",
    0xDC: "FIXED_DURATION",
    0xDD: "VIBRATO_DEPTH_FADE",
    0xDE: "TREMOLO_DEPTH_FADE",
    0xDF: "PAN_LFO_FADE",
    0xE0: "UNIMPLEMENTED",
    0xE1: "UNIMPLEMENTED",
    0xE2: "UNIMPLEMENTED",
    0xE3: "UNIMPLEMENTED",
    0xE4: "UNIMPLEMENTED",
    0xE5: "UNIMPLEMENTED",
    0xE6: "UNIMPLEMENTED",
    0xE7: "UNIMPLEMENTED",
    0xE8: "TEMPO",
    0xE9: "TEMPO_FADE",
    0xEA: "REVERB_DEPTH",
    0xEB: "REVERB_DEPTH_FADE",
    0xEC: "DRUM_ON_V1",
    0xED: "DRUM_OFF",
    0xEE: "UNCONDITIONAL_JUMP",
    0xEF: "CPU_CONDITIONAL_JUMP",
    0xF0: "LOOP_BRANCH",
    0xF1: "LOOP_BREAK",
    0xF2: "PROGCHANGE_NO_ATTACK",
    0xF3: "F3_FF7",
    0xF4: "OVERLAY_VOICE_ON",
    0xF5: "OVERLAY_VOICE_OFF",
    0xF6: "OVERLAY_VOLUME_BALANCE",
    0xF7: "OVERLAY_VOLUME_BALANCE_FADE",
    0xF8: "ALTERNATE_VOICE_ON",
    0xF9: "ALTERNATE_VOICE_OFF",
    0xFA: "UNIMPLEMENTED",
    0xFB: "UNIMPLEMENTED",
    0xFC: "UNIMPLEMENTED",
    0xFD: "TIME_SIGNATURE",
    0xFE: "MEASURE",
    0xFF: "UNIMPLEMENTED",
}
# VERSION_1_1 replaces exactly one entry.
V1_1_EVENT_MAP = {**V1_EVENT_MAP, 0xF3: "F3_SAGAFRO", 0xFC: "PROGCHANGE_KEY_SPLIT_V1"}


def tempo_bpm(raw_tempo: int, version: str) -> float:
    """AkaoSeq::getTempoInBPM."""
    if raw_tempo == 0:
        return 1.0
    freq = 0x43D1 if version == VERSION_1_0 else 0x44E8
    return 60.0 / (PPQN * (65536.0 / raw_tempo) * (freq / (33868800.0 / 8)))


@dataclass
class Event:
    track: int
    index: int
    offset: int          # sequence-relative, matching psfinfo's "+0x..."
    opcode: int
    tick: int
    category: str        # note | tie | rest | other | end | jump | ...
    name: str
    key: int = -1
    dur: int = -1        # duration as emitted (VGMTrans addNoteByDur)
    delta: int = -1
    detail: str = ""
    operand_len: int = 1
    dur_final: int = -1  # after a later Tie's makePrevDurNoteEnd
    tie_extended: bool = False
    is_new: bool = True  # VGMTrans' onEvent(): first time this offset was recorded

    def as_row(self) -> str:
        return (f"{self.track},{self.index},0x{self.offset:X},{self.opcode:02X},"
                f"{self.tick},{self.category},{self.name},{self.key},{self.dur},"
                f"{self.dur_final},{self.delta},{self.operand_len},{1 if self.is_new else 0},"
                f"{self.detail}")


@dataclass
class BranchLog:
    track: int
    offset: int
    opcode: int
    name: str
    tick: int
    count: int
    dest: int
    loop_layer: int
    loop_counter: int
    decision: str
    reason: str = ""


@dataclass
class TrackResult:
    track: int
    start: int
    events: list[Event] = field(default_factory=list)
    branches: list[BranchLog] = field(default_factory=list)
    end_reason: str = ""
    end_offset: int = 0
    end_tick: int = 0
    overruns: int = 0


class SeqData:
    """The bytes a track may read, plus bounds accounting."""

    def __init__(self, data: bytes):
        self.data = data

    def u8(self, i: int) -> int:
        if 0 <= i < len(self.data):
            return self.data[i]
        return 0

    def s8(self, i: int) -> int:
        v = self.u8(i)
        return v - 256 if v >= 0x80 else v

    def u16(self, i: int) -> int:
        return self.u8(i) | (self.u8(i + 1) << 8)

    def s16(self, i: int) -> int:
        v = self.u16(i)
        return v - 0x10000 if v >= 0x8000 else v


class TrackWalker:
    def __init__(self, seq: SeqData, track_no: int, start: int, stop: int,
                 version: str, max_events: int = 100000, loop_guard: int = 4096,
                 single_pass: bool = False):
        self.seq = seq
        self.track = track_no
        self.start = start
        self.stop = stop
        self.version = version
        self.max_events = max_events
        self.loop_guard = loop_guard
        # single_pass: NOT the reference. It walks the same parse rules but refuses
        # to re-read a loop body (continues past 0xC9/0xCA and never takes 0xF0/0xF1),
        # which is this project's documented model. Comparing our stream against
        # *this* mode isolates parse-level differences from loop-model differences.
        self.single_pass = single_pass

        self.cur = start
        self.time = 0
        self.octave = 0
        self.slur = False
        self.legato = False
        self.portamento = False
        self.drum = False
        self.transpose = 0
        self.prev_key = 0
        self.last_delta_time = 0
        self.use_one_time_delta_time = False
        self.one_time_delta_time = 0
        self.delta_time_overwrite = 0
        self.loop_layer = 0
        self.loop_begin_loc = [0, 0, 0, 0]
        self.loop_counter = [0, 0, 0, 0]
        self.conditional_jump_destinations: list[int] = []
        self.visited: set[int] = set()
        self.backedge_hits: dict[int, int] = {}

        self.result = TrackResult(track=track_no, start=start)
        self.event_map = V1_1_EVENT_MAP if version == VERSION_1_1 else V1_EVENT_MAP
        self.last_note: Event | None = None

    # -- bookkeeping that mirrors SeqTrack::onEvent / isOffsetUsed -----------

    def _add(self, ev: Event) -> None:
        ev.index = len(self.result.events)
        ev.is_new = self._used(ev.offset) is False
        self.result.events.append(ev)
        self.visited.add(ev.offset)

    def _used(self, off: int) -> bool:
        return off in self.visited

    def _log_branch(self, off, op, name, count, dest, decision, reason=""):
        self.result.branches.append(BranchLog(
            track=self.track, offset=off, opcode=op, name=name, tick=self.time,
            count=count, dest=dest, loop_layer=self.loop_layer,
            loop_counter=self.loop_counter[self.loop_layer], decision=decision,
            reason=reason))

    # -- main loop (VGMSeq::loadTracksMain -> SeqTrack::loadTrackMainLoop) ---

    def run(self) -> TrackResult:
        r = self.result
        while self.cur < self.stop and len(r.events) < self.max_events:
            if not self._read_event():
                break
        if not r.end_reason:
            if self.cur >= self.stop:
                r.end_reason = "offset_reached_stop"
            elif len(r.events) >= self.max_events:
                r.end_reason = "event_cap"
            else:
                r.end_reason = "stopped"
        r.end_offset = self.cur
        r.end_tick = self.time
        return r

    def _backedge_ok(self, dest: int) -> bool:
        """Bound 0xC9/0xCA back-edges: the reference has no guard here."""
        n = self.backedge_hits.get(dest, 0) + 1
        self.backedge_hits[dest] = n
        if n > self.loop_guard:
            self.result.end_reason = f"loop_guard(dest=0x{dest:X})"
            return False
        return True

    def _read_event(self) -> bool:
        seq = self.seq
        begin = self.cur
        status = seq.u8(self.cur)
        self.cur += 1

        op_note_with_length = version_ge(self.version, VERSION_3_0) and 0xF0 <= status <= 0xFD

        if status <= 0x99 or op_note_with_length:
            note_byte = ((status - 0xF0) * 11) if op_note_with_length else status
            op_rest = note_byte >= 0x8F
            op_tie = (not op_rest) and note_byte >= 0x83
            op_note = (not op_rest) and (not op_tie)
            delta_from_op = DELTA_TIME_TABLE[note_byte % 11]

            delta_time = 0
            if op_note_with_length:
                delta_time = seq.u8(self.cur)
                self.cur += 1
            if self.use_one_time_delta_time:
                delta_time = self.one_time_delta_time
                self.use_one_time_delta_time = False
            if self.delta_time_overwrite != 0:
                delta_time = self.delta_time_overwrite & 0xFF
            if delta_time == 0:
                delta_time = delta_from_op

            dur = delta_time
            if not version_ge(self.version, VERSION_3_0) and not self.slur and not self.legato:
                dur = max(dur - 2, 0)

            self.last_delta_time = delta_time
            length = self.cur - begin

            if op_note:
                relative_key = note_byte // 11
                real_key = (self.octave * 12 + relative_key) & 0xFF
                key = real_key
                if version_le(self.version, VERSION_2):
                    key = (24 + relative_key) & 0xFF if self.drum else real_key
                ev = Event(self.track, 0, begin, status, self.time, "note", "Note",
                           key=key, dur=dur, delta=delta_time, operand_len=length)
                ev.dur_final = dur
                self._add(ev)
                self.last_note = ev
                self.prev_key = key
                self.time += delta_time
            elif op_tie:
                # makePrevDurNoteEnd(getTime() + dur): retroactively lengthens the
                # previous note. `dur` above stays the as-emitted value so the
                # comparison is not polluted by this representation choice.
                if self.last_note is not None:
                    end = self.time + dur
                    self.last_note.dur_final = max(end - self.last_note.tick, 0)
                    self.last_note.tie_extended = True
                ev = Event(self.track, 0, begin, status, self.time, "tie", "Tie",
                           dur=dur, delta=delta_time, operand_len=length)
                self._add(ev)
                self.time += delta_time
            else:
                ev = Event(self.track, 0, begin, status, self.time, "rest", "Rest",
                           delta=delta_time, operand_len=length)
                self._add(ev)
                self.time += delta_time
            return True

        if 0x9A <= status <= 0x9F:
            self._add(Event(self.track, 0, begin, status, self.time, "other", "Undefined",
                            operand_len=1))
            self.result.end_reason = f"undefined_opcode(0x{status:02X})"
            return False

        name = self.event_map.get(status, "UNIMPLEMENTED")
        if name == "UNIMPLEMENTED":
            # default: -> addUnknown(beginOffset, curOffset - beginOffset); logUnknownEvent; return false
            self._add(Event(self.track, 0, begin, status, self.time, "other",
                            "Unknown", operand_len=1))
            self.result.end_reason = f"unknown_opcode(0x{status:02X})"
            return False

        s = seq
        detail = ""
        if name == "END":
            self._add(Event(self.track, 0, begin, status, self.time, "end", name))
            self.result.end_reason = "END"
            return False

        elif name == "PROGCHANGE":
            art = s.u8(self.cur); self.cur += 1
            detail = f"art={art}"
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=detail, operand_len=self.cur - begin))

        elif name == "ONE_TIME_DURATION":
            d = s.u8(self.cur); self.cur += 1
            self.last_delta_time = self.one_time_delta_time = d
            self.use_one_time_delta_time = True
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"length={d}", operand_len=self.cur - begin))

        elif name == "VOLUME":
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"vol={v}", operand_len=self.cur - begin))

        elif name == "VOLUME_FADE":
            raw = s.u8(self.cur); self.cur += 1
            vol = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw or 256} vol={vol}", operand_len=self.cur - begin))

        elif name == "PITCH_SLIDE":
            raw = s.u8(self.cur); self.cur += 1
            semi = s.s8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw or 256} semi={semi}", operand_len=self.cur - begin))

        elif name == "OCTAVE":
            new_oct = s.u8(self.cur); self.cur += 1
            self.octave = new_oct
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"octave={new_oct}", operand_len=self.cur - begin))

        elif name == "INCREMENT_OCTAVE":
            self.octave = (self.octave + 1) & 0xFF   # SeqTrack::addIncrementOctave: octave++
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"octave={self.octave}", operand_len=self.cur - begin))

        elif name == "DECREMENT_OCTAVE":
            self.octave = (self.octave - 1) & 0xFF
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"octave={self.octave}", operand_len=self.cur - begin))

        elif name == "EXPRESSION":
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"expr={v}", operand_len=self.cur - begin))

        elif name in ("EXPRESSION_FADE", "EXPRESSION_FADE_PER_NOTE"):
            raw = s.u8(self.cur); self.cur += 1
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw or 256} target={v}", operand_len=self.cur - begin))

        elif name == "PAN":
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"pan={v}", operand_len=self.cur - begin))

        elif name == "PAN_FADE":
            raw = s.u8(self.cur); self.cur += 1
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw or 256} pan={v}", operand_len=self.cur - begin))

        elif name == "NOISE_CLOCK":
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"raw={v}", operand_len=self.cur - begin))

        elif name in ("ADSR_ATTACK_RATE", "ADSR_DECAY_RATE", "ADSR_SUSTAIN_LEVEL",
                      "ADSR_SUSTAIN_RATE", "ADSR_RELEASE_RATE", "ADSR_ATTACK_MODE",
                      "ADSR_SUSTAIN_MODE", "ADSR_RELEASE_MODE", "TREMOLO_DEPTH",
                      "PAN_LFO_DEPTH", "ALTERNATE_VOICE_ON"):
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"v={v}", operand_len=self.cur - begin))

        elif name == "ADSR_DECAY_RATE_AND_SUSTAIN_LEVEL":
            a = s.u8(self.cur); self.cur += 1
            b = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"{a},{b}", operand_len=self.cur - begin))

        elif name in ("RESET_ADSR", "VIBRATO_OFF", "TREMOLO_OFF", "PAN_LFO_OFF",
                      "REVERB_ON", "REVERB_OFF", "NOISE_ON", "NOISE_OFF",
                      "PITCH_MOD_ON", "PITCH_MOD_OFF", "RESET_VOICE_EFFECTS",
                      "SLUR_OFF", "LEGATO_OFF", "PITCH_SIDE_CHAIN_ON",
                      "PITCH_SIDE_CHAIN_OFF", "PITCH_TO_VOLUME_SIDE_CHAIN_ON",
                      "PITCH_TO_VOLUME_SIDE_CHAIN_OFF", "OVERLAY_VOICE_OFF",
                      "ALTERNATE_VOICE_OFF", "DRUM_OFF", "UNDEFINED"):
            if name == "SLUR_OFF":
                self.slur = False
            elif name == "LEGATO_OFF":
                self.legato = False
            elif name == "DRUM_OFF":
                self.drum = False
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name == "SLUR_ON":
            self.slur = True
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name == "LEGATO_ON":
            self.legato = True
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name == "VIBRATO":
            a = s.u8(self.cur); self.cur += 1
            b = s.u8(self.cur); self.cur += 1
            c = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"{a},{b},{c}", operand_len=self.cur - begin))

        elif name == "VIBRATO_DEPTH":
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"depth={v & 0x7F} type={v >> 7}", operand_len=self.cur - begin))

        elif name == "TREMOLO":
            a = s.u8(self.cur); self.cur += 1
            b = s.u8(self.cur); self.cur += 1
            c = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"{a},{b},{c}", operand_len=self.cur - begin))

        elif name == "PAN_LFO":
            a = s.u8(self.cur); self.cur += 1
            b = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"{a},{b}", operand_len=self.cur - begin))

        elif name == "TRANSPOSE_ABS":
            k = s.s8(self.cur); self.cur += 1
            self.transpose = k
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"transpose={k}", operand_len=self.cur - begin))

        elif name == "TRANSPOSE_REL":
            k = s.s8(self.cur); self.cur += 1
            self.transpose = (self.transpose + k)
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"transpose={self.transpose}", operand_len=self.cur - begin))

        elif name in ("NOISE_ON_DELAY_TOGGLE", "NOISE_DELAY_TOGGLE",
                      "PITCH_MOD_ON_DELAY_TOGGLE", "PITCH_MOD_DELAY_TOGGLE"):
            raw = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"delay={1 if raw == 0 else raw + 1}",
                            operand_len=self.cur - begin))

        elif name == "TUNING_ABS":
            t = s.s8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"tuning={t}", operand_len=self.cur - begin))

        elif name == "TUNING_REL":
            t = s.s8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"tuning+={t}", operand_len=self.cur - begin))

        elif name == "PORTAMENTO_ON":
            raw = s.u8(self.cur); self.cur += 1
            self.portamento = True
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"speed={raw or 256}", operand_len=self.cur - begin))

        elif name == "PORTAMENTO_OFF":
            self.portamento = False
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name == "FIXED_DURATION":
            rel = s.s8(self.cur); self.cur += 1
            self.delta_time_overwrite = min(max(self.last_delta_time + rel, 1), 255)
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"rel={rel} overwrite={self.delta_time_overwrite}",
                            operand_len=self.cur - begin))

        elif name in ("VIBRATO_DEPTH_FADE", "TREMOLO_DEPTH_FADE", "PAN_LFO_FADE",
                      "VIBRATO_RATE_FADE", "TREMOLO_RATE_FADE", "PAN_LFO_RATE_FADE",
                      "OVERLAY_VOLUME_BALANCE_FADE"):
            raw = s.u8(self.cur); self.cur += 1
            v = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw or 256} v={v}", operand_len=self.cur - begin))

        # ---- loops -------------------------------------------------------
        elif name == "LOOP_START":
            self.loop_layer = (self.loop_layer + 1) & 3
            self.loop_begin_loc[self.loop_layer] = self.cur
            self.loop_counter[self.loop_layer] = 0
            self._add(Event(self.track, 0, begin, status, self.time, "loop_start", name,
                            detail=f"layer={self.loop_layer} "
                                   f"begin=0x{self.loop_begin_loc[self.loop_layer]:X}"))

        elif name == "LOOP_UNTIL":
            raw = s.u8(self.cur); self.cur += 1
            count = 256 if raw == 0 else raw
            self._add(Event(self.track, 0, begin, status, self.time, "loop_until", name,
                            detail=f"count={count}", operand_len=self.cur - begin))
            self.loop_counter[self.loop_layer] = (self.loop_counter[self.loop_layer] + 1) & 0xFFFF
            if self.loop_counter[self.loop_layer] == count:
                self._log_branch(begin, status, name, count, self.cur, "fallthrough",
                                 f"counter={self.loop_counter[self.loop_layer]}==count")
                self.loop_layer = (self.loop_layer - 1) & 3
            elif self.single_pass:
                # this project's model: record the repeat, keep walking forward
                self._log_branch(begin, status, name, count, self.cur, "fallthrough",
                                 f"single_pass model; counter={self.loop_counter[self.loop_layer]}"
                                 f"<count={count}; loop range recorded")
                self.loop_layer = (self.loop_layer - 1) & 3
            else:
                dest = self.loop_begin_loc[self.loop_layer]
                self._log_branch(begin, status, name, count, dest, "backjump",
                                 f"counter={self.loop_counter[self.loop_layer]}<count")
                if not self._backedge_ok(dest):
                    return False
                self.cur = dest

        elif name == "LOOP_AGAIN":
            self._add(Event(self.track, 0, begin, status, self.time, "loop_again", name))
            self.loop_counter[self.loop_layer] = (self.loop_counter[self.loop_layer] + 1) & 0xFFFF
            dest = self.loop_begin_loc[self.loop_layer]
            if self.single_pass:
                self._log_branch(begin, status, name, 0, dest, "fallthrough",
                                 f"single_pass model; counter={self.loop_counter[self.loop_layer]}")
            else:
                self._log_branch(begin, status, name, 0, dest, "backjump",
                                 f"counter={self.loop_counter[self.loop_layer]}")
                if not self._backedge_ok(dest):
                    return False
                self.cur = dest

        elif name == "LOOP_BRANCH":
            raw = s.u8(self.cur); self.cur += 1
            count = 256 if raw == 0 else raw
            rel = s.s16(self.cur)
            dest = self.cur + rel + (0 if version_ge(self.version, VERSION_3_0) else 2)
            self.cur += 2
            taken = (self.loop_counter[self.loop_layer] + 1) == count
            if self.single_pass:
                taken = False
            self._log_branch(begin, status, name, count, dest,
                             "jump" if taken else "fallthrough",
                             f"counter={self.loop_counter[self.loop_layer]}+1 "
                             f"{'==' if taken else '!='} count={count}")
            self._add(Event(self.track, 0, begin, status, self.time, "loop_branch", name,
                            detail=f"count={count} dest=0x{dest:X} "
                                   f"counter={self.loop_counter[self.loop_layer]} "
                                   f"taken={1 if taken else 0}",
                            operand_len=self.cur - begin))
            if taken:
                self.cur = dest

        elif name == "LOOP_BREAK":
            raw = s.u8(self.cur); self.cur += 1
            count = 256 if raw == 0 else raw
            rel = s.s16(self.cur)
            dest = self.cur + rel + (0 if version_ge(self.version, VERSION_3_0) else 2)
            self.cur += 2
            taken = (self.loop_counter[self.loop_layer] + 1) == count
            if self.single_pass:
                taken = False
            self._log_branch(begin, status, name, count, dest,
                             "jump" if taken else "fallthrough",
                             f"counter={self.loop_counter[self.loop_layer]}+1 "
                             f"{'==' if taken else '!='} count={count}")
            self._add(Event(self.track, 0, begin, status, self.time, "loop_break", name,
                            detail=f"count={count} dest=0x{dest:X} "
                                   f"taken={1 if taken else 0}",
                            operand_len=self.cur - begin))
            if taken:
                self.cur = dest
            self.loop_layer = (self.loop_layer - 1) & 3

        # ---- jumps -------------------------------------------------------
        elif name == "UNCONDITIONAL_JUMP":
            rel = s.s16(self.cur)
            dest = self.cur + rel + (0 if version_ge(self.version, VERSION_3_0) else 2)
            self.cur += 2
            if not self._used(dest):
                self._log_branch(begin, status, name, 0, dest, "jump", "dest unused")
                self._add(Event(self.track, 0, begin, status, self.time, "jump", name,
                                detail=f"dest=0x{dest:X}", operand_len=self.cur - begin))
                self.cur = dest
            else:
                is_new = begin not in self.visited      # SeqTrack::addLoopForever -> onEvent
                self._log_branch(begin, status, name, 0, dest,
                                 "loop_forever" if is_new else "stop",
                                 "dest used" + ("" if is_new else "; instruction revisited"))
                self._add(Event(self.track, 0, begin, status, self.time, "loop_end", name,
                                detail=f"dest=0x{dest:X}", operand_len=self.cur - begin))
                if not is_new:
                    if self._any_unvisited_cond_dests():
                        # readEvent returns true: the walk continues from `dest`
                        self.cur = dest
                    else:
                        self.result.end_reason = f"jump_loop_point(dest=0x{dest:X})"
                        return False
                else:
                    self.cur = dest

        elif name == "CPU_CONDITIONAL_JUMP":
            target = s.u8(self.cur); self.cur += 1
            rel = s.s16(self.cur)
            dest = self.cur + rel + (0 if version_ge(self.version, VERSION_3_0) else 2)
            self.cur += 2
            if begin not in self.visited:      # READMODE_ADD_TO_UI: remember, do not jump
                self.conditional_jump_destinations.append(dest)
                decision, reason = "fallthrough", "first visit: destination remembered"
            else:
                self.cur = dest
                decision, reason = "jump", "instruction revisited"
            self._log_branch(begin, status, name, target, dest, decision,
                             f"cond={target}; {reason}")
            self._add(Event(self.track, 0, begin, status, self.time, "cond_jump", name,
                            detail=f"cond={target} dest=0x{dest:X} {decision}",
                            operand_len=self.cur - begin))

        # ---- misc V1 opcodes --------------------------------------------
        elif name == "TEMPO":
            raw = s.u16(self.cur); self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"raw={raw} bpm={tempo_bpm(raw, self.version):.3f}",
                            operand_len=self.cur - begin))

        elif name == "TEMPO_FADE":
            raw_len = s.u8(self.cur); self.cur += 1
            raw = s.u16(self.cur); self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw_len or 256} raw={raw} "
                                   f"bpm={tempo_bpm(raw, self.version):.3f}",
                            operand_len=self.cur - begin))

        elif name == "REVERB_DEPTH":
            d = s.u16(self.cur); self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"depth={d}", operand_len=self.cur - begin))

        elif name == "REVERB_DEPTH_FADE":
            raw_len = s.u8(self.cur); self.cur += 1
            d = s.u16(self.cur); self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"len={raw_len or 256} depth={d}",
                            operand_len=self.cur - begin))

        elif name == "DRUM_ON_V1":
            rel = s.s16(self.cur); self.cur += 2
            rel_off = self.cur - self.start
            drum_off = self.cur + rel
            self.drum = True
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"drum_off=0x{drum_off - self.start:X} "
                                   f"(track-rel 0x{rel_off:X})",
                            operand_len=self.cur - begin))

        elif name == "DRUM_ON_V2":
            self.drum = True
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name == "PROGCHANGE_NO_ATTACK":
            art = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"art={art}", operand_len=self.cur - begin))

        elif name in ("F3_FF7", "F3_SAGAFRO"):
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name == "OVERLAY_VOICE_ON":
            a = s.u8(self.cur); self.cur += 1
            b = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"{a},{b}", operand_len=self.cur - begin))

        elif name == "OVERLAY_VOLUME_BALANCE":
            b = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"balance={b}", operand_len=self.cur - begin))

        elif name == "TIME_SIGNATURE":
            tpb = s.u8(self.cur); self.cur += 1
            bpm_measure = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"ticksPerBeat={tpb} beatsPerMeasure={bpm_measure}",
                            operand_len=self.cur - begin))

        elif name == "MEASURE":
            m = s.u16(self.cur); self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"measure={m}", operand_len=self.cur - begin))

        elif name in ("E0",):
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        elif name in ("E1",):
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))

        elif name == "E2":
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))

        # VERSION_1_1 / V2-only opcodes, for completeness
        elif name == "PROGCHANGE_KEY_SPLIT_V1":
            rel = s.s16(self.cur); self.cur += 2
            dest = self.cur + rel
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"off=0x{dest:X}", operand_len=self.cur - begin))

        elif name == "PROGCHANGE_KEY_SPLIT_V2":
            p = s.u8(self.cur); self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            detail=f"prog={p}", operand_len=self.cur - begin))

        elif name == "FC_0C":
            self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FC_0D":
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))
        elif name == "FC_0E":
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FC_0F":
            self.cur += 2
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FC_10":
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FC_11":
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))
        elif name == "ALLOC_RESERVED_VOICES":
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FREE_RESERVED_VOICES":
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))
        elif name == "USE_RESERVED_VOICES":
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))
        elif name == "USE_NO_RESERVED_VOICES":
            self._add(Event(self.track, 0, begin, status, self.time, "other", name))
        elif name == "FE_1C":
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FE_1A":
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))
        elif name == "FE_1B":
            self.cur += 1
            self._add(Event(self.track, 0, begin, status, self.time, "other", name,
                            operand_len=self.cur - begin))

        else:
            # A mapped name with no transcription: stop loudly rather than
            # silently desync (an unknown operand length is worse than a stop).
            self._add(Event(self.track, 0, begin, status, self.time, "other",
                            f"UNPORTED:{name}"))
            self.result.end_reason = f"unported_case({name})"
            return False

        return True

    def _any_unvisited_cond_dests(self) -> bool:
        return any(d not in self.visited for d in self.conditional_jump_destinations)


# --- header / sequence ------------------------------------------------------

@dataclass
class AkaoSeqInfo:
    offset: int          # sequence offset inside the flattened image
    id: int
    size: int            # header "size" field (block length is 0x10 + size)
    reverb_type: int
    timestamp: str
    track_bits: int
    version: str
    tracks: list[int]    # sequence-relative track offsets


def parse_akaofile(image: bytes, offset: int, version: str = VERSION_1_0) -> AkaoSeqInfo:
    if image[offset:offset + 4] != b"AKAO":
        raise ValueError(f"no AKAO signature at +0x{offset:X}")
    seq_id, size, reverb = struct.unpack_from("<HHH", image, offset + 4)
    ts = image[offset + 0xA : offset + 0x10]
    timestamp = "-".join(f"{b:02X}" for b in ts)
    track_bits = struct.unpack_from("<I", image, offset + 0x10)[0]

    if version_ge(version, VERSION_3_0):
        track_header_offset = 0x40
    elif version == VERSION_2:
        track_header_offset = 0x20
    else:
        track_header_offset = 0x14

    # AkaoSeq::parseTrackPointers: pointers are PACKED -- the i-th pointer belongs
    # to the i-th set bit, and only popcount(track_bits) pointers exist. FF7 songs
    # with bits like 0x0FFFE0 (104) are decoded wrongly by indexing on the bit
    # number, which is how this port was wrong until the whole-set sweep caught it.
    n_tracks = bin(track_bits).count("1")
    tracks = []
    for i in range(n_tracks):
        p = track_header_offset + i * 2
        base = p + (0 if version_ge(version, VERSION_3_0) else 2)
        rel = struct.unpack_from("<H", image, offset + p)[0]
        tracks.append(base + rel)

    return AkaoSeqInfo(offset=offset, id=seq_id, size=size, reverb_type=reverb,
                       timestamp=timestamp, track_bits=track_bits, version=version,
                       tracks=tracks)


def walk_sequence(image: bytes, info: AkaoSeqInfo, max_events: int = 100000,
                  loop_guard: int = 4096, single_pass: bool = False) -> list[TrackResult]:
    seq = SeqData(image[info.offset:])   # reads past the block fall into the image, as the reference does
    stop = 0x10 + info.size
    out = []
    for i, start in enumerate(info.tracks):
        w = TrackWalker(seq, i + 1, start, stop, info.version,
                        max_events=max_events, loop_guard=loop_guard,
                        single_pass=single_pass)
        out.append(w.run())
    return out


def csv_header() -> str:
    return ("track,index,offset,opcode,tick,category,name,key,dur,dur_final,delta,oplen,"
            "is_new,detail\n")
