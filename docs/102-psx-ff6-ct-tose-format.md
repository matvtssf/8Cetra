# docs/102 — FF6 PSX / Chrono Trigger PSX: the TOSE "SNTp" sound driver

**Status:** research reference for the PSX input family used by *Final Fantasy VI* (PSX, 1999) and
*Chrono Trigger* (PSX, 1999). Format, driver and opcode set are **undocumented**; everything below is
either measured from the fixtures/driver image with the tools in `scratch/psxresearch/tose/`, or
inferred from driver code and marked as such. Nothing in `core/`, `ui/`, `tests/`, `app/` was modified.
The format was also independently corroborated by a public tool (`bin2seq`) naming "sntp (Final Fantasy 6,
Chrono Trigger)" and implementing the same descriptor/container — see §12.

**Companion documents:** docs/103 (independent corpus census + oracle validation by another owner),
docs/104 (conversion mapping to FF9 AKAO), docs/105 (external provenance/references).

---

## 0. TL;DR for the 8Cetra porting work

* FF6 PSX and CT PSX use **the same sequence/bank format** and the **same driver code** in the PSF host
  library image. The PSF library for the FF6 set is *CT's executable* with an FF6 sample/instrument
  payload swapped in (see §12); the CT set has the real CT library.
* Sequence data is a stream of 32-bit little-endian words: 10-bit time delta, 8-bit opcode, 14-bit
  argument. Opcodes `0x00..0x7F` are **note-on events** (pitch = opcode), `0x80..0xFF` are commands
  dispatched through a 128-entry jump table at `0x8003501C`.
* The driver has **no explicit note-off events**: a note event carries its own **gate duration**, and
  the driver keys the voice off when that duration expires. The audible legato comes from three measured
  facts: **59.8 % (FF6) / 47.2 % (CT) of consecutive same-track notes are exact butt joints** (new note
  starts exactly when the old gate ends), **7.4 % / 13.6 %** overlap the previous gate (old voice still
  sounding when the new one starts), and the remaining 33 % / 39 % have a rest gap; ADSR release tails
  and reverb smoothing cover most butt joints. See §7.2 for the exact statistic, its definition, and a
  reconciliation with the alternative onset convention used by docs/103 (which reports 19.7 % / 24.9 %).
* Instruments are not multisamples: each 16-byte SNTp record points to one shared sample plus its own
  ADSR/volume/pan/tuning, and the driver uses **24 SPU voices** flat (no hardware key splits).
* Effects: per-track volume/pan, transpose/tuning (`0x88`), per-track LFOs (pan, vibrato, tremolo),
  pitch slide, reverb send on/off and reverb type/volume/delay parameters, tempo changes, loops/calls.
  No note-level pitch bend; no per-note velocity layers (velocity is a 0..120 amplitude in 8-unit steps).

---

## 1. Fixtures and provenance (measured)

| Corpus | Location | Docs | PSF lib | Notes |
|---|---|---|---|---|
| FF6 PSX | `FFAPSX/FF6` | **85** | `ff6.psflib` (433,544 B) | decompressed image 1,884,672 B |
| CT PSX | `CTPSX` | **75** | none in fixture dir; real lib at `scratch/psxresearch/externals/ct_joshw/ct.psflib` (430,615 B) | same decompressed image size |

Both lib images decompress to **1,884,672 bytes**; the PS-X EXE header says `text_vma = 0x80034500`,
`text_size = 0x1CBA00` (image range `0x80034500..0x801FFF00`, i.e. the 2 MB PS1 main RAM from the
driver's load address up), initial PC `0x80035FE8`.

Provenance corrections established by the externals workstream (docs/105) and used here:

* **`ff6.psflib` is not an FF6 retail binary.** It is CT's executable code with the FF6
  sample/instrument payload inserted at `0x80180000`/`0x801F8000` and four song-buffer immediate
  patches (at `0x8003F5B0`, `0x8003F69C`, `0x8003FE6C`, `0x80040A90`: `0x8015` → `0x8017`), proved by
  exact byte reconstruction. Consequences: (a) all driver *code* semantics measured on this image are
  CT's 1999 TOSE driver, valid for both corpora; (b) **retail-driver identity for FF6 PSX is OPEN** (it
  is format- and layout-compatible by all measurements, but we have not seen FF6's own EXE). The
  per-song song-data buffer is the only game-specific address in the shared driver: overlays load at
  `0x80150000` (FF6 set) / `0x80170000` (CT set), which is exactly what those four patched immediates
  select.
* The real CT PSF library `scratch/psxresearch/externals/ct_joshw/ct.psflib` decompresses to an image with
  the **same code** but the CT payload (CT bank at `0x801F8000`, count 38, payload size `0x63820`).
  Use it for any CT oracle work; the scratch `player/ct/ct.psflib` is a hybrid and must not be used as
  evidence (757/8449 oracle events differ on CT 101).
* Per-song overlays load at `0x80150000` (FF6 set) and `0x80170000` (CT set); both are PS-X EXE bodies
  with initial PC `0x80035FE8` whose text is the song container below.

---

## 2. Container: per-song overlay (measured, all 160 docs)

The overlay text (= `prog[0x800:0x800+text_size]`) is:

```
+0x00  u32  descriptor version = 2            (all 160 docs)
+0x04  u32  bank_off                        (= 0x0C in all 160 docs)
+0x08  u32  seq_off
+0x0C  ...  SNTp bank header + records + sample-offset table
+seq_off ... sequence (see §4), then zero padding to the text size
```

Verified in every FF6/CT document by `tose/probe`-style parsing (`toselib.parse_song`). Text sizes are
multiples of 0x800 (PS-X EXE granularity): FF6 `0x7000..0x30000`, CT `0x5000..0xA000`. Bytes after the
sequence's last track stop word are **zero padding**, not data.

---

## 3. SNTp instrument bank (measured; fields resolved against driver readers)

### 3.1 Header (per-song overlay bank, also used verbatim for the shared lib bank)

| Off | Size | Value/meaning | Evidence |
|---|---|---|---|
| +0x00 | 4 | `"SNTp"` magic | literal |
| +0x04 | u32 | **original bank data size** (header+records+table+samples on CD). FF6 298,992..339,552; CT 318,048..394,320. Not used by the song path in PSF (see §3.4) | corpus |
| +0x08 | u16 | **record (instrument) count** | driver `0x80045B5C` computes table ptr from it |
| +0x0A | u16 | low byte: unused/seen 0x1E..0x7A; **high byte (+0xB) is a per-bank global volume byte** used by the note volume law | note-on `0x800460C4` `lbu s5,0xB(bank)`; track setup `0x80043E9C` |
| +0x0C | u32 | 0 (all docs) | corpus |
| +0x10 | count×16 | records, §3.2 | driver readers |
| +0x10+16·count | u16[] | **sample-offset table**: `table[sample_id]` = sample start offset **in 8-byte units** into the shared sample payload (§3.3) | note-on `0x80046150..0x80046190`; patch experiment |

The table length is not stored; it is the space between the record area and `seq_off`:
`table_len = (seq_off - bank_off - 0x10 - 16*count)/2`. Measured: FF6 76/78/80/82 entries,
CT 70/72/74/76/78 entries. `table_len >= max_sid+1` in every doc (checked).

### 3.2 16-byte instrument records (every field resolved against driver reads)

| Off | Type | Meaning | Read at |
|---|---|---|---|
| +0 | u8 | not read by the driver (0 in all corpora) | — |
| +1 | u8 | **sample id** into the bank's u16 table → sample start | note-on `0x80046140..0x80046168` |
| +2 | u8 | **instrument volume** (0..127), feeds the note volume law | `0x800461E0` reads `2(a3)` |
| +3 | u8 | **instrument pan** (0x40 = centre in data; compared to 0x41 in the law) | `0x800461E0` reads `3(a3)` |
| +4 | u16 | **base note/tuning word**, stored to voice struct +0x18 and passed to libsnd's note+fine pitch calculator; e.g. `0x4146`, `0x3D7C`, `0x4800` | `0x80046178`; pitch calc `0x8004A030` |
| +6 | u8 | **transpose scaling for positive `0x88` arg** (0x00/0x02/0x0C/0x18 seen) | `0x800436E8` handler, `lbu 0x16(record)` |
| +7 | u8 | **transpose scaling for negative `0x88` arg** | `0x800436E8`, `lbu 0x17(record)` |
| +8 | u16 | **ADSR1** (PS1 SPU encoding, e.g. `0x80FF`, `0xAAFF`) | stored to voice struct +0x3A at `0x8004619C` |
| +0xA | u16 | **ADSR2** (e.g. `0x5FC6`) | stored to voice struct +0x3C at `0x800461A0` |
| +0xC | u8 | not read by the driver in any path found. Correlates with +0xD (both zero or equal); probably VAB-tone-style sustain/loop fields carried over | — |
| +0xD | u8 | not read (mostly 0x78 or 0x7F) | — |
| +0xE | u8 | **flags**: bit 0x04 = enable reverb send (EON) for notes using this instrument (same convention as VAB tone mode bit 4) | `0x800460C0` `lbu 0xE(record)`, tested against 4 |
| +0xF | u8 | not read (0 everywhere) | — |

### 3.3 Sample data: where the samples actually live (measured, patch-confirmed)

FF6/CT PSFs do **not** put samples in the overlay (the bank section is only the header+records+table;
the rest of the overlay is sequence+zero padding — measured on 101a: bank section 328 B, then seq, then
26,360 zero bytes).

Sample data lives **in the PSF library image**:

1. **Global instrument bank** at `0x801F8000` in both lib images. Same SNTp header layout; FF6 payload
   count 28 / size field `0x5B250`; real CT payload count 38 / size `0x63820`. The u16 table there has
   one entry per sample; **the last table entry × 8 equals the size field** (`0xB64A×8 = 0x5B250` FF6,
   `0xC704×8 = 0x63820` CT), proving the 8-byte-unit interpretation and that the size field is the
   payload byte length.
2. **Sample payload at fixed main-RAM `0x80180000`** in both images, length = bank+4 size field.
3. The boot code `0x80040E78(0x80180000)` → `0x80040CD0` copies the three 0x800-byte bank headers,
   registers banks with `0x80045B5C`, allocates SPU RAM with libsnd `spu_malloc` (`0x800493D0`) and
   uploads the whole payload with libsnd `SpuWrite` (`0x80049210`, source `0x80180000`, size = bank+4)
   to **SPU RAM byte address 0x1010** (SPU transfer-address register value `0x202`).

Per-song bank registration at song start (`0x8003F2F0`):
`0x80045B5C(bankbase)` returns a bank-descriptor slot (8 slots, stride 16, base `0x8009B8B0`);
`0x80045CE8(0x8009B320, slot)` stores the *sample base* into slot+4. The global `0x8009B320` holds
`0x1010` for the PSF song path (set by sound init), i.e. **SPU byte address of sample table 0**.

**Note-on sample addressing chain (measured):**

```
sample address (SPU bytes) = slot4 + 8*table[sid]
                          = 0x1010 + 8*table[sid]
libsnd converts to SPU register units: SSA = (value)>>3 = 0x202 + table[sid]
```
Verified against an SPU oracle trace of FF6 101a: instrument 9 → record sid 44 → its bank's
`table[44] = 0x5E48` → predicted `SSA = 0x202+0x5E48 = 0x604A` = **24650**, exactly the SSA written by
the driver in the oracle trace. The driver's own audio also changed completely when this sample's
payload bytes were zeroed in a scratch copy (`corr(base, patched) = 0.007`), and when the per-song
table entry was patched (`corr = 0.003`), while zeroing the wrong candidate offset left audio
bit-identical — the addressing chain above is the only interpretation consistent with all three runs.

**Shared table vs per-song table:** the per-song bank carries a *copy* of the global sample-offset table
entries (its length covers the highest sample id used). It is **not** a prefix match in all songs
(FF6 18/85, CT 13/75 are exact prefixes at every length checked) — i.e. some songs'
tables diverge from the lib payload's table. This is **OPEN**: it may mean the FF6 PSF set's payload was
rebuilt from a different original bank than some songs, or that later table entries were patched when
the overlays were made. The address chain itself (`slot4 + 8*table[sid]`) is measured and unaffected.

### 3.4 Bank census (measured; `tose/census_report.txt`)

| Field | FF6 (85) | CT (75) |
|---|---|---|
| header count (records) | 1..22, most 8..17; total 987 | 1..21, most 9..14; total 762 |
| bank+4 size field | 298,992..339,552 | 318,048..394,320 |
| bank+0xB volume byte | 0x1E..0x64 | 0x1E..0x5A mostly 0x30..0x3C |
| overlay table_len | 76/78/80/82 | 70/72/74/76/78 |
| record volume | 127 (955/987) | 127 (683/762) |
| record pan | 0x40 (919) | 0x40 (760) |
| ADSR1 | `0x80FF` (633), then att/dec variants | `0x80FF` (524), `0xAAFF` (65), ... |
| ADSR2 | `0x5FC6/5FC5/5FC3` dominate | `0x5FC6` (239), `0x5346`, `0x5206`, `0x4EC6` |
| base-note word (+4) | 113 distinct, top `0x4028`,`0x3C00`,`0x4300` | 52 distinct, top `0x3D7C`,`0x4800`,`0x5400` |
| +6/+7 | 0 (504), 12 (199), 2 (142), 24 (142) | 12 (542), 0 (206), 24 (13) |
| +0xE reverb flag | 0x04 (641), 0x00 (346) | 0x04 (595), 0x00 (167) |
| +0xC/+0xD | 0/0 in 876; equal non-zero otherwise | all 0 |

---

## 4. Sequence format (measured, all 160 docs)

### 4.1 Header and track table

```
+0 u8   version      0x22 (FF6 74, CT 60) or 0x23 (FF6 11, CT 15); parser rejects other values
+1 u8   ppqn         = 48 in every FF6/CT document (and the only value seen)
+2 u8   header tempo BPM (FF6 40..200 median 110; CT 56..220 median 112) — BPM at 48 ppqn
+3 u8   track count  (FF6 2..15 avg 10.3; CT 2..16 avg 10.6)
+4 ..   track_count × u32 offsets
```
`track data pointer = seq + 4 + track_count*4 + (offset & ~3)`.
The low 2 bits of the offset entries are masked off; observed entries are word-aligned in practice.
Entries 0 and 1 behave as small fixed offsets in practice: `entry[0] = 0`, `entry[1] = 4` in 159/160
documents (docs/103 measurement; the exception is FF6 `107`, `entry[1] = 8`, the 8-track document with the
0xA5 tempo lane), i.e. track 0 is the one-word `0x80` stop track and real note tracks start at entry 2.
**The formula is implemented in driver `0x80041B9C`** (`base = 4+count*4`), and empirically decoded
every track in all 160 docs without desync: each stream starts with setup commands that usually include
`81 <track index>` and `87 <instrument>`, and ends with `80 0` (track stop) or an infinite `85` loop.

### 4.2 Event word bitfields

```
bits 31..22  time delta (10 bits, units: ticks; Q14 value = delta<<14)
bits 21..14  opcode (8 bits)
bits 13..0   argument (14 bits)
```
* if delta == `0x3FF`: the **next word** is the full 32-bit **Q14** time delta.
* `opcode < 0x80` = **note event**, `opcode >= 0x80` = command (jump table `0x8003501C`,
  index `opcode-0x80`); index >= 0x80 → default handler `0x80043CB0` (no-op, consumes the word).

Time is kept per-track in a 32-bit Q14 accumulator (`track+0`), decremented by the player's per-tick step
(`player+0xC`); the reader (`0x80043180`) adds the current event's delta to the accumulator and returns the
advanced data pointer, stored to `track+4`. **The delta is the wait *after* the event** (it is added when
the event is processed, before dispatch), so an event's audible onset is the accumulator **before** its own
delta — validated live on FF6 101a (§7.2). The per-frame charge is
`player+0xC = f((tempo + player+6) * ppqn)` through the `0x91A2B3C5` fixed-point constant; docs/103 derives
the equivalent form `charge = floor(tempo*ppqn*16384/3600)+1` Q14 per tick round and measures the PSF
oracle running its tick rounds at ~62.5/s instead of 60/s (≈4 % fast), which is an oracle-environment
caveat, not a format property.

**NOTE (measured, both paths):** the reader advances `track+4` past the opcode word before dispatch, so
the 14-bit argument is the *entire* command operand. Commands never consume extra words; only the two
`0x3FF` escapes do (time and note duration). This was validated by decoding every one of the 877 FF6 and
798 CT track streams to a clean `0x80` stop or loop without word desynchronisation.

**Note event decoding** (driver note paths `0x80042F34` for track 0 and `0x80043208..0x800433DC` in
`0x80043180` for tracks 1..n):

```
pitch     = op8 + track+0x34 (coarse transposed pitch) + player+0x16 (player transpose)
           + trackstate[player,track]+0 (per-voice pitch offset, command 0xC0)
velocity  = (arg >> 7) & 0x78          # 0..120, 16 levels (multiples of 8)
duration  = arg & 0x3FF                # ticks; if 0x3FF -> next word is full Q14 duration
fine pitch = track+0x36 (fine transposed pitch) + trackstate+2 (0xC0 fine offset)
```
The duration is stored **Q14** at `0x8009B980 + voice*4`; the per-tick engine decrements it by
`player+0xC` and flags key-off when it goes <=0. The voice's owner id `(player<<8)|track` is stored at
`0x8009BA10 + voice*2`, velocity byte at `0x8009BA40+voice`, instrument bus byte at
`0x8009B890+voice`, pitch u16 at `0x8009B9E0 + voice*2` (pending voice write).

### 4.3 Track object layout (100 bytes each, arena `0x801F5000`; all fields measured from
init `0x80041E00`, handlers and the per-tick effect code)

| Off | Meaning |
|---|---|
| +0x00 | Q14 time accumulator |
| +0x04 | current data pointer |
| +0x08..+0x24 | loop/call target pointers, slots 0..7 (`0x90..0x97` write `ptr_after_cmd+4`) |
| +0x1C | track-array pointer (in the player object) |
| +0x28 | volume (init 0x80; `0x83` sets; clamped with +0x58 at 0x7F in the mixer) |
| +0x2A | pan (init 0x41; `0x84` sets 0..0x81; 0x41 = centre) |
| +0x2C/+0x2E | computed left/right volumes (from volume+pan; used per note) |
| +0x30 | instrument index (`0x87` sets; init 0) |
| +0x32 | transpose argument of `0x88` (signed 16-bit; arg>=0x2000 means arg-0x4000) |
| +0x34/+0x36 | coarse/fine pitch offsets derived by `0x88` from record fields +6/+7 |
| +0x38 | loop counter for `0x86` |
| +0x39 | reverb-send flag (`0x89` sets 1, `0x8A` clears 0; note path uses it for EON) |
| +0x3A..+0x41 | loop/call counters, slots 0..7 (`0x90..0x97` write arg) |
| +0x42/+0x44 | auto-pan depth / phase (`0xD0`; `0x84` resets phase = arg<<6) |
| +0x46/+0x48 | auto-pan low/high limits (`0xD1`) |
| +0x4A | vibrato depth (`0xD2`; arg>=0x2000 means arg-0x4000) |
| +0x4C/+0x4E | vibrato limits (`0xD3`) |
| +0x50 | vibrato phase |
| +0x52 | tremolo rate (signed 8-bit, `0xD4`) |
| +0x54/+0x56 | tremolo up/down limits (`0xD5`) |
| +0x58 | tremolo current offset (added to volume by the mixer; init 0) |
| +0x5A/+0x5C/+0x5E | pitch-slide start/target/progress (`0xD6/0xD7/0xD9/0xDA`) |
| +0x60 | pitch-slide curve/speed (`0xD8`) |
| +0x62 | track mute/suspend flag: when nonzero the note path consumes the note but does not key it on. Setter is the game-facing API `0x800411E4` (validates player<4, track<count, stores byte, returns track ptr); no in-image caller was found — **OPEN** who sets it in retail (paused by SE/voice stealing is the likely use) |

---

## 5. Driver architecture (measured; VMAs in the ff6/CT lib image)

| Address | Role |
|---|---|
| `0x8003F2F0` | song start: reads overlay descriptor, registers bank (`0x80045B5C`), sets sample base (`0x80045CE8`), parses sequence (`0x80041B9C`), resets reverb/voices, starts playback |
| `0x80041B9C` | sequence parser + player/track init (validates version 0x22/0x23, sets ppqn/tempo/track count/player struct, allocates 100-byte track objects in the `0x801F5000` arena) |
| `0x8004281C` | **per-tick engine**: loops players 0..3, per track subtracts `player+0xC` from the track's Q14 accumulator and processes all due events; then applies LFO/slide/pan/tremolo updates and writes per-voice pitches |
| `0x80042F34` | note-event handler used for **track 0** (fast path); forwards commands to `0x80043180` |
| `0x80043180` | **event reader + command dispatch** for tracks 1..n: reads/advances word, updates time, decodes notes (0x80043208 path) or jumps through the command table (`0x800433E0..0x80043410`) |
| `0x80043CE0` | track voice refresh/mixer: recomputes L/R volumes from volume+pan, updates all voices owned by the track, calls `0x800461E0` |
| `0x80046040` | **note-on**: voice struct fill, sample address, ADSR, volume law, EON, libsnd voice program + keyon |
| `0x800461E0` | volume/pan law (record volume/pan × bank volume × track L/R volumes) |
| `0x80049180` → `0x8004A230` | libsnd voice programming (shadow SPU regs) then keyon (`0x80048FC0`) |
| `0x80047BB0` | libsnd helper converting a byte SPU address to the SSA register unit (>>3) |
| `0x80045B5C` | register a bank: 8 descriptors at `0x8009B8B0` (stride 16): +0 bank ptr, +4 sample base, +8 u16-table ptr, +0xC 0 |
| `0x80040E78`/`0x80040CD0`/`0x80045BBC` | boot: upload the shared sample payload `0x80180000` to SPU 0x1010, register 3 sub-banks at `0x801F8000 + i*0x800` |
| `0x800466F8` | audio tick wrapper (calls `0x80049D04`, the per-tick engine, then keyon/keyoff mask flush) |

Voice allocation (note path `0x80043288`): scan voices 0..23 in order; free iff its bit in
`gp+0x234`/the 24-bit busy mask is clear **and** its instrument byte `0x8009B890+v` is 0. If all 24 are
busy the note is dropped (no stealing). The mask bit is set through `0x80048DF0(1,mask)` and cleared by
the tick engine's key-off path (`0x80048FC0(0,mask)` + `0x80047EB0(0,mask)`).

Note-on volume law (`0x800461E0`, measured):

```
base = (record+2 + 1) * (bank+0xB) * (track_vol_side + 1) >> 7, minus 1
side A = full; side B is attenuated by (pan/0x41) if record+3<0x41,
                        or by ((0x81-pan)/0x41) if record+3>0x41
```
where `track_vol_side` comes from the note path's `(track+0x2C/0x2E * velocity) >> 7`.
`gp+0x22C` selects a mono branch (both sides equal).

---

## 6. Complete opcode table 0x80..0xFF

Handlers are entries of the jump table at `0x8003501C` (128 × u32); every reachable handler was
disassembled (`scratch/psxresearch/tose/dis_driver.txt`, `dis_43414_43D00.txt`). Counts are static
occurrences over all 85 FF6 / 75 CT documents (`tose/census.py`). `—` = 0 occurrences.
**Every opcode 0x80..0xFF is accounted for; no handler is left unnamed.**

| Op | Handler | Operand (14-bit arg) | Effect (measured unless marked) | FF6 | CT |
|---|---|---|---|---|---|
| 0x80 | 0x80043414 | — | **track stop / end of stream**: release the track's voices (mask), store track-end state, invoke per-track end callback when last track mask clears; reader stops at it (all decoders treat it as terminator) | 877 | 798 |
| 0x81 | default 0x80043CB0 | ignored | **no-op** (marker). In data it almost always carries the **track index** (0,1,2,...) — an editor/tool annotation; the driver ignores it | 818 | 723 |
| 0x82 | default | — | no-op, unused in both corpora | — | — |
| 0x83 | 0x80043494 | volume 0..0x80 | **track volume** → track+0x28, then refresh voices via `0x80043CE0` | 1360 | 3411 |
| 0x84 | 0x800434B4 | pan 1..0x81 | **track pan** → track+0x2A=arg, track+0x44=arg<<6, then refresh voices. 0x41 = centre | 1848 | 1865 |
| 0x85 | 0x800434F4 | slot 0..7 | **loop/call jump**: take target pointer `track+8+slot*4` (written by 0x90..0x97), set track+4 to it, subtract current delta from track time; counter `track+0x3A+slot`: 0x7F = infinite (never decrements), 0x7E = load count from global 0x8006498C, otherwise decrement and jump only while non-zero. Also updates per-player voice mask state and can trigger end-of-song when the last track mask clears | 780 | 645 |
| 0x86 | 0x80043658 | loop id | **marker scan** (not used by FF6; CT — none): with arg==0 sets track+0x38=1; otherwise scans forward to the next word `0x86 | (track+0x38)` marker, moves the data pointer there, rewinds one delta and increments the counter. Exact musical use **OPEN** (no occurrences in either fixture corpus) | — | — |
| 0x87 | 0x800436E0 | instrument 0..count-1 | **program/instrument change** → track+0x30; refreshes voices | 1394 | 910 |
| 0x88 | 0x800436E8 | s14 transpose (>=0x2000 = arg-0x4000) | **transpose/detune**: track+0x32=arg; recomputes coarse/fine pitch (+0x34/+0x36) by multiplying the arg with the *instrument record's* +6 (positive) or +7 (negative) scaling byte. Emitted extremely often (≈1.5 per note), i.e. the sequencer writes tuning before most notes | 117404 | 45723 |
| 0x89 | 0x80043870 | — | **reverb send ON for this track**: track+0x39=1 → subsequent notes get EON (reverb) unless muted by the global flag | 634 | 631 |
| 0x8A | 0x8004387C | — | **reverb send OFF**: track+0x39=0 | 175 | 98 |
| 0x8B | 0x80043884 | arg passed | **external callback**: if `gp+0x248` non-null, call it with (player, arg); if it returns non-zero, reload track+4. No hook installed in the PSF host → no audible effect; intended as a game-side sync/marker | 14 | 3 |
| 0x8C | 0x800438B4 | bit 0x2000 + data | if **bit 13 set**: release all voices owned by this track (`0x80047EB0` + `0x80046470` masks). Otherwise: **note trigger/retrigger on an explicitly allocated voice** via `0x800440B4` (allocates voice from the 24-voice mask, computes volumes, calls 0x80046354): low 5 bits → voice/velocity selector, sign-extended 8-bit field → volume scale | 16 | — |
| 0x8D..0x8F | default | — | no-op, unused | — | — |
| 0x90 | 0x80043944 | counter | **set loop/call target slot 0**: `track+8 = ptr_after_cmd+4`, `track+0x3A = arg`. If arg==0x7F also saves player voice-mask state (used for song loop start) | 613 | 570 |
| 0x91 | 0x80043944 | counter | same, slot 1 | 103 | 45 |
| 0x92 | " | counter | same, slot 2 | 35 | 14 |
| 0x93 | " | counter | same, slot 3 | 13 | 6 |
| 0x94 | " | counter | same, slot 4 | 9 | 5 |
| 0x95 | " | counter | same, slot 5 | 3 | 3 |
| 0x96 | " | counter | same, slot 6 | 2 | 2 |
| 0x97 | " | counter | same, slot 7 | 1 | — |
| 0x98..0x9F | default | — | no-op, unused | — | — |
| 0xA0 | 0x800439C0 | 0..0x3F | **reverb work-area base** (SPU CNT bits 8..13 at `0x1F801DAA`): `0x800481A0(arg)` writes `(clamp(arg,0,0x3F))<<8`, returns the clamped value. Called with 0 at song start | 13 | — |
| 0xA1 | 0x800439D0 | mode 0..7 (seen 1,3,4,7) | **global audio mix/volume setup**: `0x80045E6C(1, arg, 0,0,0,0)` stores a 0x18-byte config block at `0x8009B8D0` and calls `0x800483F0` + `0x80048210(1)` (SPU CNT CD/external-audio control). Exact field meaning **INFERRED** (CD-volume style); no audible change measured in PSF (no CD audio path) | 85 | 75 |
| 0xA2 | 0x800439F4 | vol pairs | **reverb volume L/R**: arg is split so L and R get `(arg<<2)` with 0x4000 wrap handling; `0x8004A850` writes SPU reverb volume registers (`0x1F801D84/D86`) | 88 | 75 |
| 0xA3 | 0x80043A24 | type 0..35 (0 = off/room0) | **reverb type / characteristics**: `0x8004A880(arg)` builds the 67-byte reverb parameter block from a preset table and calls `0x800488D0` | 3 | 71 |
| 0xA4 | 0x80043A34 | 0..75 (0 default) | **reverb delay/time**: `0x8004A9A0(arg)` writes delay-derived reverb parameters | 3 | 72 |
| 0xA5 | 0x80043A44 | BPM (10..220 seen) | **tempo change**: player+4=arg, then recompute the Q14 per-tick step `player+0xC` from `(tempo+player+6)*ppqn` through the 0x91A2B3C5 fixed-point scale (skipped if the "tempo locked" flag `gp+0x244` is set). 515 events across 28/85 FF6 songs, 75 events across 17/75 CT songs (many songs ramp tempo) | 515 | 75 |
| 0xA6..0xAF | default | — | no-op, unused | — | — |
| 0xB0 | 0x80043AF8 | packed | **field-modify op 0**: modifies field 0 of a 32-bit packed per-target config entry in the table at `0x8009B830` (index from arg bits: `((arg>>7)&0xf)*4 + ((arg>>4)&0xf)`). Target-selection variant bit 0x40 of `(arg>>7)`: if clear, `0x800464C4(bank_index,...)`; if set, `0x8004660C(op_index,...)`. Table pairs are 16-bit fields with per-field bit-layout dispatch tables at `0x80035384`/`0x800353AC`. Field names **INFERRED** (voice/VAB-style ADSR/config words); function is a measured read-modify-write | 121 | 37 |
| 0xB1 | 0x80043AF8 | packed | field op 1 | 1 | — |
| 0xB2 | " | packed | field op 2 | 3 | 5 |
| 0xB3 | " | packed | field op 3 | 3 | 5 |
| 0xB4 | " | packed | field op 4 | 24 | 17 |
| 0xB5 | " | packed | field op 5 | 1 | — |
| 0xB6 | " | packed | field op 6 | 25 | 12 |
| 0xB7 | " | packed | field op 7 | — | 5 |
| 0xB8 | " | packed | field op 8 | 1 | — |
| 0xB9..0xBF | default | — | no-op, unused | — | — |
| 0xC0 | 0x80043B74 | two packed offsets | **per-track pitch offset**: writes `trackstate[player,track]+0` = signed 6-bit coarse (`arg>>8`, bits 5..0 sign-extended) and `+2` = signed 7-bit fine (`arg&0xFF`, 0x80 = -128..0), where `trackstate = 0x8009BA70 + player*0x40 + track*4`. Added to the note pitch and fine pitch by both note paths (measured) | 12 | 16 |
| 0xC1..0xCF | default | — | no-op, unused | — | — |
| 0xD0 | 0x80043BCC | depth (s16, 0x3FFF-tested) | **auto-pan depth** → track+0x42 (arg>=0x2000 → arg-0x4000); 0 disables | 23 | 316 |
| 0xD1 | 0x80043BE4 | two 7-bit limits | **auto-pan low/high limits**: `track+0x46 = ((arg>>7)+1)<<6`, `track+0x48 = ((arg&0x7F)+1)<<6` | 21 | 39 |
| 0xD2 | 0x80043C08 | depth (s16) | **vibrato depth** → track+0x4A (arg>=0x2000 → arg-0x4000), resets vibrato phase +0x50=0 | 10 | 1 |
| 0xD3 | 0x80043C24 | limit (s16) | **vibrato limits** `track+0x4C = arg`, `track+0x4E = -arg` | 10 | 1 |
| 0xD4 | 0x80043C34 | rate s8 | **tremolo rate** → track+0x52 (8-bit signed: >=0x80 → arg-0x100) | 18 | — |
| 0xD5 | 0x80043C54 | depth s16 | **tremolo depth** `track+0x54 = arg`, `track+0x56 = -arg` | 12 | — |
| 0xD6 | 0x80043C64 | s16 | **pitch slide**: `track+0x5A = arg` (>=0x2000 → arg-0x4000) | — | — |
| 0xD7 | 0x80043C78 | s16 target | **pitch slide target**: `track+0x5C = arg`, progress `track+0x5E = 0` | — | — |
| 0xD8 | 0x80043C84 | s16 speed | **pitch slide curve/speed** → track+0x60 (>=0x2000 → arg-0x4000) | — | — |
| 0xD9 | 0x80043CA0 | s16 | **pitch slide start** (unsigned arg variant) `track+0x5A = arg` | — | — |
| 0xDA | 0x80043CA8 | s16 | **pitch slide start = -arg** | — | — |
| 0xDB..0xFE | default | — | no-op, unused | — | — |
| 0xFF | default | 0 | **marker/no-op word** (word `0x003FC000`): appears immediately after `0x90 0x7F` loop-start commands; the loop target pointer's `+4` skips it, so it marks the loop body start. No harmonic effect | 806 | 678 |

Notes on the table:

* `0x81` is a no-op marker whose argument is the editor-side track index (it survives in the data as
  the second word of nearly every track); this is why every track begins `89 0` / `81 <trackid>` /
  `87 <inst>`: reverb on, track-id marker, instrument select.
* Handler bodies for the default entries are a single `move v0,s6; j epilogue` (0x80043CB0).
* The 0x85/0x90 loop pair is the entire looping mechanism: **73/85 FF6 and 59/75 CT songs contain at
  least one infinite loop** (`0x90 0x7F` … `0x85 0`); counters other than 0x7F implement finite
  repeats (multi-pass sections). 604 of 780 FF6 jump-backs are infinite.
* Operand ranges in the corpus are consistent with the field widths above (e.g. `0x83` args 1..128,
  `0x84` args 1..128 with 0x41 = 319 occurrences).

**MEASURED 2026-10-20 (docs/110 §4.2, retail driver through the PSF-SPU oracle; the four engines update once
per 60 Hz driver frame, registers 735 samples apart):**
* **`0xD2/0xD3` vibrato** — triangle ±L with step D per frame; pitch offset = phase/4096 semitones ⇒
  amplitude ±L/4096 st (L=`0x100` → ±6.3 c, `0x400` → ±25.1 c, `0x1000` → ±100.1 c); rate 15·D/L Hz
  (period 4L/D frames; `0x400`/`0x40` = 0.94 Hz); D ≥ 2L bounces every frame ⇒ 30 Hz square (FF6 `313`:
  L=`0x1F4`, D=`0x1FFF`, measured ±12.2 c).
* **`0xD4/0xD5` tremolo** — triangle accumulator between +min(D, 0x7F−volume) and −D, added to track
  volume before the pan/volume law; VOLL 3775..1855 at D=`0x40`/V=`0x7F`; rate
  30·|R|/(min(D,V)+min(D,0x7F−V)); at/above range ⇒ 30 Hz square.
* **`0xD0/0xD1` auto-pan** — triangle between pan endpoints `(arg&0x7F)+1` and `(arg>>7)+1`, pan =
  phase>>6; rate 30·|D|/((hi−lo)<<6); fast ⇒ 30 Hz square; the source pan law is one-sided (loud side
  full, quiet side 60·pan−65 linear below centre / 60·(0x81−pan)−65 above).
* **`0xD6..0xDA` pitch slide** — start S (`D6` signed, `D9` raw, `DA` negated), target T frames (`D7`,
  resets progress), speed V (`D8`): the engine adds offset(x) = (2V·x(1−x)+S·x²)/256 semitones to every
  sounding voice, x = progress/T, last update at x=(T−1)/T. S=`0x400`, T=`0x100` → +3.97 st; S=`0x200` →
  +1.97 st; S=`0xFE00` → −2.01 st; S=`0x400`/V=`0xFE00` dips −0.5 st mid-slide, ends +4 st.
* Implementation: docs/110 §4.3 (vibrato → `0xB4/B5/B6`, tremolo → `0xB8/B9/BA`, auto-pan → `AA` +
  `BC/BD/BE`, slide → key offset + relative `A4` ramps; carried counters FF6 34/20/28/0, CT 355/2/0/0;
  `droppedEvents` reduced by exactly those, census unchanged).

---

## 7. Note semantics, envelope/key-off and the "mostly legato" question

### 7.1 What a note event is (measured)

One word = one note-on. There are **no note-off, tie, slur or rest opcodes** in the event stream:
a rest is just a time delta with no event; a note's length is its 10-bit gate duration
(ticks). The per-tick engine counts the duration down and keys the voice off at expiry
(`0x80048FC0(0,mask)` after setting the voice free). So the *written* gate length alone determines
when the driver starts the release; the audible length also includes the instrument's ADSR release.

### 7.2 Legato mechanisms in the engine (measured)

**Note-onset convention used here (validated live).** The 10-bit time field of an event word is the
wait **after** that event until the next event on the same track: when an event is processed the driver
adds its delta to the track's time accumulator and then waits that long before the next event
(`0x800431E8` is executed before dispatch). Therefore the *audible onset* of an event is the accumulated
time **before** adding its own delta. This was verified live: in FF6 101a the track-5 note whose stream
position follows a 101-tick pan command and a 480-tick note delta is read by the event reader 3.09 s
after engine start (oracle trace: keyon at 3.441 s, engine start 0.352 s), i.e. it fires 102 ticks in —
not 582 ticks — which is exactly the audible-onset convention above. (docs/103 counts onsets with the
event's own delta added and reports a different overlap percentage; see the reconciliation below.)

**Measured note-to-note transition census** (`tose/census.py` extended probe; adjacent note events on
the same track, escaped-duration "tie" notes excluded from pairs):

| statistic | FF6 (85 docs) | CT (75 docs) |
|---|---|---|
| consecutive note pairs | 77,991 | 83,740 |
| **overlap (duration > onset gap = old voice still sounding)** | **5,793 (7.4 %)** | **11,383 (13.6 %)** |
| exact butt joint (duration == onset gap) | 46,646 (59.8 %) | 39,523 (47.2 %) |
| rest/staccato gap (duration < onset gap) | 25,552 (32.8 %) | 32,834 (39.2 %) |
| docs with ≥1 overlap | 46/85 | 54/75 |
| overlap size: median / p95 / max (ticks) | 12 / 135 / 576 | 12 / 120 / 864 |

This is the audibly correct picture behind "the ports sound mostly legato": about **60 % (FF6) / 47 %
(CT) of note changes have no gap at all** (the next gate begins exactly when the previous one ends), and
another **7 % / 14 %** keep the old voice ringing into the new note. The remaining engine contributions:

1. **Exact butt joints + ADSR release**: the old voice is keyed off exactly when the next starts, but its
   ADSR release (and reverb send on 65 %/78 % of records) continues to sound, filling the join.
2. **Overlapping note gates** (the table above): the old voice is not released and remains audible while
   the new note starts — genuine polyphonic legato; CT uses this about twice as often as FF6, matching
   the informal observation that the CT port sounds more legato than FF6.
3. **Reverb send**: record+0xE bit 4 (65 % FF6 / 78 % CT of records) and per-track `0x89` enable EON;
   reverb tails smooth the joins.
4. **Pitch continuity**: `0x88` writes tuning before most notes; with `0xC0` per-track pitch offsets and
   the pitch-slide commands, adjacent notes keep a continuous pitch contour instead of jumping.

**Reconciliation with docs/103 (same data, same convention after correction).** An earlier docs/103 draft
reported 15,335 (19.7 %) FF6 and 20,893 (24.9 %) CT "duration overlaps next onset": its parser accumulated
`acc += e.time_q14` *including the event's own delta* before recording a note onset, so every onset was
shifted forward by its own delta (the wait that actually follows the note). Measured with that convention,
the decoder here reproduced those numbers exactly; with the audible convention derived from the driver
code and the live trace it gives 5,793 / 11,383. **docs/103 §6.2 has since been corrected to the audible
convention and now matches this table cell-for-cell** (7.4 %/59.8 %/32.8 % FF6, 13.6 %/47.2 %/39.2 % CT);
its note-level oracle validation (order and pitch) was unaffected by the convention.

Measured gate statistics (static decode, all songs): duration p50 = 13 ticks (FF6) / 14 ticks (CT),
p90 = 94/64, max 878,182,400 (an escape value, see below); velocity 16 discrete levels 0..120,
p50 80 (FF6) / 88 (CT).

### 7.3 Durations/time escapes (measured)

`arg&0x3FF == 0x3FF` means the next word is the full Q14 duration. 10 such notes in FF6, 0 in CT.
The 16-bit time field escape (`delta==0x3FF`) is used 645× (FF6) / 0× (CT) for long rests/section gaps,
with the next word a Q14 tick value (e.g. `0x1214000` = 1156.25 ticks). These long gaps are the
"intros" of multi-part songs (e.g. 101a plays a sparse 18 s intro before the full arrangement enters).

---

## 8. Effects catalogue (what the driver can do, and what the corpora use)

| Effect | Commands / driver site | Used by | Notes |
|---|---|---|---|
| Volume (track) | 0x83 → +0x28, mixer 0x80043CE0 | FF6 1360 / CT 3411 | 7-bit, clamp 0x7F |
| Pan (track) | 0x84 → +0x2A/+0x44 | FF6 1848 / CT 1865 | 0..0x81, 0x41 centre; 0x44 phase for auto-pan |
| Volume/pan per instrument | record +2/+3 + bank+0xB in 0x800461E0 | all notes | per-note law |
| Auto-pan (triangle LFO) | 0xD0/D1 + per-tick engine (0x80042A54 region) | FF6 23 / CT 316 | depth + low/high limits; writes track pan each tick |
| Vibrato (pitch triangle LFO) | 0xD2/D3 + engine | FF6 10 / CT 1 | modulates transpose path 0x80042C04..0x80042C44 |
| Tremolo (volume triangle LFO) | 0xD4/D5 + engine | FF6 18 / CT 0 | triangle added to track+0x58, consumed by mixer |
| Pitch slide | 0xD6..0xDA + engine interpolation 0x80042C58..0x80042D7C | not used in either corpus | start/target/progress/curve; per-voice pitch updated |
| Per-track pitch offset | 0xC0 → trackstate | FF6 12 / CT 16 | coarse 6-bit + fine 7-bit, added to note pitch |
| Transpose + tuning | 0x88 (record +6/+7 scaling) | FF6 117,404 / CT 45,723 | effectively "per-note tuning" |
| Instrument change | 0x87 | FF6 1394 / CT 910 | per track |
| Reverb send | 0x89/0x8A, record+0xE bit 4, EON masks | FF6 634 on/175 off; CT 631/98 | per track/note |
| Reverb config | 0xA0 work area, 0xA2 L/R volume, 0xA3 type, 0xA4 delay | FF6 few; CT nearly every song sets A2/A3/A4 once | reverb type/delay applied globally |
| Tempo | 0xA5 | FF6 515 events/28 songs, CT 75 events/17 songs | includes accelerando/ritardando ramps |
| Loop / call | 0x90..0x97 + 0x85 (infinite = 0x7F) | 73/85 FF6, 59/75 CT songs | per-track, up to 8 nested slots |
| Track pause/mute | track+0x62, setter 0x800411E4 | no in-image caller found (OPEN) | note path bails while set |
| External callback | 0x8B + gp+0x248 | FF6 14 / CT 3 | no hook in PSF host → silent |
| Packed config field ops | 0xB0..0xB8 → table 0x8009B830 | FF6 ~154 / CT ~61 | exact fields OPEN |
| Note-level retrigger / release | 0x8C | FF6 16 / CT 0 | release-mask or explicit-voice note |
| Key-off | duration expiry in the tick engine | all notes | no event-stream note-off |
| Polyphony | 24 voices, flat allocation, no steal | 24 × FF6/CT | no hardware splits |

Not present: per-note pitch bend (mod wheel/CC-style), sweep/portamento on individual notes (only the
track-wide slide), velocity layers, ADSR override commands, echo/chorus (PS1 has only reverb), noise
controls, loop points other than the 0x85 mechanism.

---

## 9. Corpus census (all 160 documents; `tose/census.py`, `tose/census_report.txt`)

| Metric | FF6 (85) | CT (75) |
|---|---|---|
| notes | 78,752 | 84,517 |
| commands | 127,897 | 56,952 |
| events total | 206,649 | 141,469 |
| tracks total | 877 | 798 |
| tracks/song | 2..15, avg 10.3 | 2..16, avg 10.6 |
| ppqn | 48 | 48 |
| header tempo | 40..200 (median 110) | 56..220 (median 112) |
| sequence versions | 0x22 ×74, 0x23 ×11 | 0x22 ×60, 0x23 ×15 |
| time escapes | 645 | 0 |
| duration escapes | 10 | 0 |
| tempo events ($0xA5) | 515 in 28 songs | 75 in 17 songs |
| songs with at least one 0x85 loop | 73/85 (780 jumps) | 59/75 (645 jumps) |
| note durations (ticks) p50 / p90 | 13 / 87 | 14 / 64 |
| velocity p50 (16 levels) | 80 | 88 |
| consecutive note pairs | 77,991 | 83,740 |
| overlap: gate outlasts next onset | 7.4 % | 13.6 % |
| exact butt joint (gate ends at next onset) | 59.8 % | 47.2 % |
| rest/staccato gap | 32.8 % | 39.2 % |
| bank record volume 127 | 955/987 | 683/762 |
| records with reverb flag | 641/987 | 595/762 |

Structural cross-checks independently measured by docs/103 (cite rather than re-derive): track entry
`entries[1] == 4` in 159/160 documents (the exception, FF6 `107`, is the 8-track document carrying the
0xA5 tempo lane and has 8); entry[0] is always 0, so **track 0 is the one-word `0x80` stop track** and
the first sounding track uses entry 1; every decoded track ends with an `0x80` stop; `0x86` never occurs
in either corpus; exactly 779/780 FF6 and 645/645 CT jump-backs have a matching earlier `0x90..0x97`
setup in the same track (0 orphan jumps).

Top pitch histograms are in the report; both corpora concentrate on MIDI notes 48..72 (octaves 3-5)
with a strong `0x35/0x41/0x42` spike pattern.

---

## 10. Oracle validation

Tooling: `C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe <psf> <jsonl> <secs>`
(headless SPU register/voice trace; no MOTW prompt). Fixtures: `scratch/psxresearch/player/ff6`
(101a + ff6.psflib) for FF6; for CT use the **real** `scratch/psxresearch/externals/ct_joshw/ct.psflib`
(the scratch `player/ct` lib is a hybrid and invalid for evidence).

**Cross-checked result (docs/103, independent parser + independent note extractor):** 8 songs validated
(5 FF6 + 3 CT, exceeding the 3+3 required; CT against the real `ct.psflib`):

* **859/859 decoded note events matched the oracle's key-ons 1:1 in order** — 0 missing, 0 extra — using
  the note table of the song's bank (instrument → record → sample id → table → SSA) as the match key;
* **pitch agreement exact to ≤0.021 semitone** (SPU PITCH register converted back through the libsnd
  note+fine calculator), and velocity/volume comparisons monotone-positive;
* timing law checked against the driver's stored charge (`floor(tempo*ppqn*16384/3600)+1` Q14/frame);
  the oracle environment runs tick rounds at ~62.5/s rather than 60/s (≈4 % fast) — an environment caveat
  to be divided out of any absolute-time comparison, not a format error.
* live loop evidence (docs/103): FF6 `314e` executed 35 real `0x85` jump-backs in 8 s at store PC
  `0x8004356C`, confirming that the loop commands are executed as decoded.

**My own measurements (docs/102) on FF6 101a, 20 s trace:**

* The driver writes per-note SPU state in the expected order (VOLL/VOLR → PITCH → SSA → ADSR1/ADSR2 →
  KEYON), exactly as the note-on code predicts.
* Predicted sample address from the measured chain for instrument 9 (bank record 5, sid 44,
  `table[44]=0x5E48`) is `SSA = 0x604A = 24650`; the oracle trace records **SSA = 24650 for every
  note** of the song. Pitch ratios between consecutive notes are exact 4/3 (5 semitones), matching the
  decoded note pitches 40,45,50,... of tracks 6,5,4,...
* Note timing: engine start is at 0.352 s; the track-5 note due 102 ticks after start is read by the
  event reader at 3.44 s and the A5 39 BPM tempo takes effect at 0.445 s → predicted 3.08 s after tempo
  change, measured 3.09 s. The arrangement's chord burst begins at 18.2 s, matching the decoded second
  notes of tracks 1..9 (582-870 ticks at the ramped tempo).
* Patched-fixture validation of the sample chain: zeroing the payload bytes of sample 44 in a scratch
  lib copy changed the rendered audio completely (correlation 0.007 vs baseline); zeroing a wrong
  candidate offset changed nothing (corr 1.0); patching the per-song table entry changed the audio
  (corr 0.003). Tools: `tose/patch_psf.py`, `tose/pcm_dump.c`.

**My own CT runs against the real ct.psflib (docs/102, `tose/validate_ct.py`, 20 s traces each):**

The model was checked end-to-end as a *predictor*: decode the overlay statically (instrument tracking
through `0x87`, record → sample id → bank table → `SSA = 0x202 + table[sid]`), then compare the predicted
SSA sequence with the oracle's key-on SSA sequence, note by note, in order.

| song | predicted notes (static) | oracle key-ons in 20 s | **SSA order match** | normalised onset rate vs static tempo |
|---|---|---|---|---|
| FF6 101a Opening Theme 1 | 311 | 22 | **22/22** | (tempo automation song; not a constant-rate check) |
| CT 101 Presentiment | 221 | 165 | **165/165** | 0.945 (≈5.5 % fast) |
| CT 105 Memories of Green | 559 | 114 | **114/114** | 0.978 |
| CT 111 Secret of the Forest | 1168 | 118 | **118/118** | 0.977 |

* 419/419 oracle key-ons across the 4 songs carry exactly the predicted sample address, in the predicted
  order (the static stream is longer than 20 s, so predicted counts exceed the played prefix; every
  oracle SSA value occurs in the predicted multiset and the order is identical).
* The sample address formula needs **no adjustment for CT** with the real lib: `SSA = 0x202 + table[sid]`
  works against CT's own payload (e.g. CT 101's SSA set {22680, 31100, 32672, 33266, 34014, 5496} is
  reproduced exactly).
* The normalised onset rates (measured inter-onset seconds ÷ static-tick expectation at the header tempo)
  are 0.94–0.98, i.e. the PSF oracle runs 2–6 % fast — the same direction and magnitude as docs/103's
  measured ~62.5 tick rounds/s (≈4 % fast). This is an oracle-environment property; it is divided out of
  the format model.
* Note that the oracle plays only the beginning of each static stream in 20 s (the sequences contain long
  sections/loops); the 1:1 order match over the played prefix is the meaningful statement.

**CT:** additionally validated by docs/103 against the real ct.psflib (3 songs, same 1:1 note/SSA/pitch
method); the format-level predictions are identical to FF6 because the overlay/bank/sequence layout and
the driver chain are the same (all 75 CT overlays parse; 13/75 CT per-song tables are exact prefixes of
the real lib's shared table, same table/8-byte-unit rule).

---

## 11. Model implications (what the FF7-shaped / piano-roll model cannot express)

1. **No note-off/tie/slur**: the only note length is a gate duration in ticks, followed by ADSR release.
   A model that assumes explicit note-off must synthesise key-off at `onset+duration` (this is what the
   driver does) and must keep the instrument's release envelope to reproduce the legato feel.
2. **Velocity is 16 levels (0..120 step 8)** — not 0..127. Rescale, don't copy.
3. **Per-track state machine**: every track has a current instrument, volume, pan, transpose/tuning,
   four LFOs, a slide, and up to 8 loop/call slots; notes are relative to that state. A flat
   "note + program" stream loses the `0x87`/`0x88`/`0x83`/`0x84` automation between notes.
4. **Loops are control flow, not markers**: `0x90 slot`/`0x85 slot` with counters (0x7F = infinite,
   finite repeat counts). An importer must either unroll (bounded) or model per-track loop stacks.
5. **Tempo is an automation lane**: 0xA5 can change BPM at any event (including ramps); ppqn = 48.
6. **Instrument = single sample + envelope + tuning**, not a multisample: SNTp records reference one
   sample each; the "key splits" of FF9/VAB-style banks do not exist here.
7. **Reverb is global SPU reverb** configured per song (type/volume/delay/work-area) with per-note EON
   sends; there is no per-voice reverb bus beyond EON.
8. **24 flat voices, no stealing**: dense passages can drop notes by design; a faithful port must
   reproduce the drop behaviour or accept a difference.
9. **Word-oriented, state-relative encoding**: events are 32-bit words with 10-bit time deltas, 7-bit
   pitches, 14-bit arguments and two escape words; note pitch is relative to per-track transpose/tuning
   state maintained by earlier commands. A clean model needs the raw word bitfields and the per-track
   state, not a MIDI-like variable-length byte stream.

---

## 12. Provenance and external cross-check

* `bin2seq` (public tool) lists a format **"sntp (Final Fantasy 6, Chrono Trigger)"** and implements
  the same descriptor/SNTp container, independently corroborating §2/§3 layout. It does not document
  opcode semantics or the bank record fields — those remain our measurement.
* `ff6.psflib` is CT's 1999 TOSE driver executable with an FF6 payload (samples at `0x80180000`,
  instrument bank at `0x801F8000`) and 4 song-buffer immediate patches; real CT lib is at
  `scratch/psxresearch/externals/ct_joshw/ct.psflib` (decompressed image sha256 prefix
  `2860c410ca02dc3d`). The FF6 retail driver binary has not been observed (**OPEN**, format-compatible).
* PSF tags of the real CT lib: `copyright=Tose, Square`, `year=1999-11-02`.

---

## 13. Status: measured vs inferred vs open

**Measured (repeatable with the tools below):**
container descriptor, SNTp header/record fields except +0/+0xC/+0xD/+0xF (all resolved against the
driver readers for +1,+2,+3,+4,+6,+7,+8,+0xA,+0xE), u16 table (8-byte units), shared bank at
`0x801F8000`, payload at `0x80180000`, upload to SPU 0x1010, note-on SSA chain (patch-confirmed),
sequence header/track formula, 32-bit word bitfields, delta-is-gap-after-event semantics (live
event-reader trace), both time and duration escapes, note path (pitch/velocity/duration/transpose/voice
allocation), voice tables, note-on and volume law, all 128 jump-table entries (32 distinct handlers),
syntax + operand width of every command, corpus counts and arg distributions for every opcode, loop
mechanism (with live 0x85 jump-backs from docs/103), effect field assignments, audible-definition legato
statistics, 101a oracle match of SSA/pitches/timing and the 18 s structure, sample-chain patch
experiments; note-level oracle validation cross-checked by docs/103 (859/859 notes, ≤0.021 semitone).

**Inferred (driver code is clear but semantic naming is convention):** exact names of A1 (global
CD/external-audio mix), A3/A4 (reverb type/delay parameterisation), 0xB0-0xB8 packed field names,
0x8C's two modes' musical intent, `track+0x62`'s retail use.

**Open:**
1. Per-song bank table vs lib payload table divergence for most songs (§3.3): some songs' tables were
   apparently rebuilt/patched; interpretation of later entries open (docs/103 lists the same question as
   "what `bank.size` measures and which shared-bank span each song's table references").
2. `0x86` marker-scan semantics (zero occurrences in both corpora).
3. Which track+0x62 writer retail games use (setter identified, caller not in image).
4. FF6 retail driver binary identity (format- and layout-compatible; binary identity not observed).
5. Exact musical intent of `0x8C`'s explicit-voice mode and of the `0xB0..0xB8` packed field ops.
6. Onset-convention reconciliation with docs/103 §6.2 (docs/102 uses the live-validated audible convention
   — a delta is the wait *after* its event; docs/103's 19.7 %/24.9 % overlap figures are the same data
   with the next-event delta folded into the onset). This is a definition to converge, not a data defect.

---

## 14. Reproduction commands

```powershell
$py = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
cd C:\AI_Work\Akao_Sequencer\scratch\psxresearch\tose

# corpus parse + census (writes census.json, census_report.txt)
& $py census.py

# driver static analysis: jump table + handler disassembly to dis_*.txt, dis_driver.txt
& $py analyze_static.py
& $py dump_big.py

# sample-chain patch experiments (writes patched PSF copies; render with pcm_dump)
& $py patch_psf.py <lib_in> <lib_out> 0x801AF240 0x801B0500
& '.\pcm_dump.exe' 'exp_samp\101a Opening Theme (part 1).psf' pcm_exp.raw 8

# oracle (headless; no GUI)
& 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe' `
  '..\player\ff6\101a Opening Theme (part 1).psf' oracle.jsonl 20

# load/store watcher (built from tose_trace.c, links the PSF-SPU-Player static libs)
& '.\tose_trace_ts.exe' <psf> out.txt <seconds> <lo-hex> <hi-hex>

# oracle-model validation (FF6 101a + 3 CT songs against the real ct.psflib; prints SSA order match
# and normalised onset rate). Fixtures are in tose/player_ctreal/ (real ct.psflib + 3 CT minipsfs).
& $py validate_ct.py
```

Expected numbers: 85 FF6 and 75 CT documents parse; 78,752/84,517 notes and 206,649/141,469 events;
opcode counts as in §6; 132/160 songs use at least one `0x85` loop (73/85 FF6, 59/75 CT; 1,157/1,425
jump-backs are infinite 0x7F loops); FF6 `0x88` = 117,404 and CT `0x88` = 45,723; audible-definition
legato 7.4 % FF6 / 13.6 % CT (§7.2); every track stream ends at an `0x80` stop.
