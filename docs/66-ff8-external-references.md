# 66 — FF8 external references: what the world has already documented about AKAO, PSF and FF8

Status: research deliverable for the FF8 input/output driver goal. Written 2026-10-17 by the
external-research track. Scope: **external knowledge and citations only.** Product code was not touched
and nothing was committed.

How to read this document:

- **[V]** = verified by fetching the cited source and reading the quoted code/text myself.
- **[M]** = our own measurement against the fixtures in `FF8PSF/` (this repository). Marked separately
  because it is *not* externally documented; the byte-level teammates should re-derive anything they rely on.
- **[UNVERIFIED]** = a claim we could not confirm from a primary source, or a plausible inference.
- External documentation covers **FF7** (VERSION_1_0) well and **FF8** almost not at all. This is the
  single most important fact in this document: FF8's opcode/effect/bank semantics are *not* written down
  anywhere public. Only FF7's are. Everything FF8 must therefore be derived from the driver, using FF7 as
  the reference model.

---

## 1. Method

1. Read the repository's existing external-knowledge base first (`docs/02-formats-psf-akao.md` §2.12–2.13,
   `docs/10-akao-driver.md`, `docs/12-instrument-sample-model.md`) so this document only adds what is new.
2. Fetched the primary sources for AKAO: the FF7 modding wiki's sound pages (two live mirrors were located),
   then VGMTrans source and its issue/PR history.
3. Fetched the PSF format specification (Neill Corlett v1.4) from a verbatim copy, and read the two strongest
   open-source PSF implementations' handling of PSF1: VGMTrans's `PSFLoader` and the Audacious-derived PSF core
   vendored inside PSF-SPU-Player (local read-only checkout `C:\AI_Work\PSF-SPU-Player`).
4. Located the AKAO driver-detection implementation that PSF-SPU-Player actually uses for its
   `driverType=2` readout: `source/src/providers/psf2_provider_audacious.cc` in that checkout, and verified the
   same file is public on GitHub. Read the detection, tempo and beat/tick/measure logic line by line.
5. Fetched ValleyBell's `AKAO2MID` (an independent third-party AKAO→MIDI implementation) and the FF8 pages of
   the Qhimm modding wiki, and searched for FF8-specific reverse engineering (OpenVIII, Ifrit, Deling, Hyne,
   PuPu, Qhimm threads, soundfont projects).
6. Searched specifically for any public FF8 sequence-opcode or voice-priority documentation. Found none;
   recorded that as a negative result with the searches that establish it (§6.6).
7. Saved every fetched page/source under `scratch/ff8/web/` (§11) so the next round does not re-fetch.

Sites that were unavailable: `qhimm-modding.fandom.com` returns HTTP 403 to non-browser clients (Cloudflare),
but its MediaWiki API is readable; the `ff7-mods.github.io` flat-wiki mirror was used where it has the page.
`grep.app` (code search) is behind a Vercel challenge and could not be used.

---

## 2. Source inventory

| # | Source | URL | What it covers | Trust |
|---|---|---|---|---|
| S1 | FF7 modding wiki — AKAO sequence (flat-wiki mirror, complete) | <https://ff7-mods.github.io/ff7-flat-wiki/FF7/PSX/Sound/AKAO_sequence.html> | FF7 header layout, channel bitmask, **full opcode table with operands and semantics**, drum map, worked example | High. Community reverse engineering, but internally consistent and matches VGMTrans and the driver code map |
| S2 | FF7 modding wiki — Code Map | <https://ff7-mods.github.io/ff7-flat-wiki/FF7/PSX/Sound/Code_Map.html> | **FF7 driver function addresses and struct layouts** (`AkaoPlayer`, `AkaoPlayerTrack`, `AkaoSpuVoiceAttr`, opcode dispatch tables), LIBSPU/LIBETC/LIBAPI surface | High. Named by a researcher from the actual SCUS binary; symbol names are theirs, layouts are observed |
| S3 | FF7 modding wiki — INSTRx.ALL / INSTRx.DAT | <https://qhimm-modding.fandom.com/wiki/FF7/PSX/Sound/INSTRx.ALL> and `.../INSTRx.DAT` (API `?action=parse&prop=wikitext`) | FF7 sample-data file layout and the **FF7 instrument-index record** (offsets, ADSR bytes, 12 base-pitch words) | High for FF7; the page is explicit where it does not know |
| S4 | FF7 modding wiki — Frame/overview pages | <https://qhimm-modding.fandom.com/wiki/FF7/PSX/Sound/AKAO_frames>, `.../Overview`; FFRTT mirror <https://wiki.ffrtt.ru/index.php?title=FF7/AKAO_frames> | Older, shorter version of S1/S3 plus a home-made AKAO example | Medium (superseded by S1/S2, kept for cross-check) |
| S5 | FF7 modding wiki — opcode pages 0xA8/0xAA/0xA3, 0xB4/0xB5, 0xFD | <https://ff7-mods.github.io/ff7-flat-wiki/FF7/PSX/Sound/Opcodes/0xa8aa.html>, `.../0xb4b5.html`, `.../0xfd.html` | The only per-opcode detail pages that survive: the **256-entry L/R volume tables** and pan formula, **the 16 LFO waveform tables verbatim**, time-signature parameter plumbing | High (Raw data/table dumps, not prose) |
| S6 | VGMTrans AKAO format source | <https://github.com/vgmtrans/vgmtrans/tree/master/src/main/formats/Akao> — files: `AkaoFormatVersion.h`, `AkaoSeq.cpp/.h`, `AkaoInstr.cpp/.h`, `AkaoFormat.cpp`, `AkaoScanner.cpp`, `AkaoMatcher.cpp` | The **only machine-readable AKAO implementation** covering VERSION_1_0 … VERSION_3_2. Version→game table, per-version headers, per-version event maps, 3.x instrument/art record layouts, tempo formula, multi-collection matching | High as source; **medium as truth** — it guesses in places and cannot detect 3.0/3.1 from bytes (§7) |
| S7 | VGMTrans PSF loading | <https://github.com/vgmtrans/vgmtrans/blob/master/src/main/loaders/PSFLoader.cpp>, `PSFMetadataHints.cpp` | How a PSF1 `_lib` chain is overlaid to a *single* image before scanning; no PSF1-AKAO version hint exists | High (code read) |
| S8 | VGMTrans AKAO issues/PRs | #526/#527/#528 (multi-collection matching, FF8 explicitly named); #126, #124, #125, #98, #195, #300, #434, #793 | Known limitations: multi-sample-collection games (FF8, Vagrant Story), sample-rate, loop points, velocity, ADSR-merge | High (author statements) |
| S9 | PSF specification v1.4 by Neill Corlett | <https://gist.github.com/SaxxonPike/a0b47f8579aad703b842001b24d40c00> (raw: <https://gist.githubusercontent.com/SaxxonPike/a0b47f8579aad703b842001b24d40c00/raw/a6fa28b44fb598b8874923dbffe932459f6a61b9/psf_format.txt>) | The authoritative PSF1 container/PS-X EXE/MiniPSF/PSFLib rules, including **which EXE's PC and SP are used** | Authoritative. Written by the format's author |
| S10 | `psflib` (Kode54) | <https://github.com/kode54/psflib> | C library that implements the `_lib` chain under MIT (the library this repo already vendors — see docs/02 §2.7.1) | High (implementation, licence verified in docs/02) |
| S11 | `psfpoint` (Loveemu, by Neill Corlett) | <https://github.com/loveemu/psfpoint> | Minimal PSF tag editor; useful for rewriting `length`/`fade`/`volume` when testing FF8 PSFs | High (tool) |
| S12 | PSF-SPU-Player (brr890) — public source | <https://github.com/brr890/PSF-SPU-Player> | Working PSF1/PSF2 player. Its fork of the Audacious PSF core adds the **AKAO monitor**: sequence scan, early/late classification, tempo/meter/measure extraction, beat/tick counters | High as *observed behaviour*: it plays all FF8 songs. The AKAO monitor is heuristic by construction — see its own confidence logic |
| S13 | PSF-SPU-Player AKAO monitor source | <https://github.com/brr890/PSF-SPU-Player/blob/main/source/src/providers/psf2_provider_audacious.cc> (local: `C:\AI_Work\PSF-SPU-Player\source\src\providers\psf2_provider_audacious.cc`) | Lines 560–655 initial state, 679–846 sequence scan/early-vs-late, 848–936 counter discovery; 8612–8634 of `source/app/psf2_spu2_player.c` for the tempo divisor | High (code read; same file public) |
| S14 | Audacious PSF plugin (upstream) | <https://github.com/audacious-media-player/audacious-plugins/tree/master/src/psf> | Stock PSF1/PSF2 emulation core (PeOPS/PeOPS2 SPU) that PSF-SPU-Player vendors. **Does not contain the AKAO monitor** — that is brr890's addition | High |
| S15 | ValleyBell `AKAO2MID.bas` | <https://github.com/ValleyBell/MidiConverters/blob/master/AKAO2MID.bas> | Independent FF7-AKAO → MIDI converter in BASIC; second opinion on opcode behaviour, and the only implementation that extracts note velocity (see VGMTrans #300) | Medium-high (independent implementation; FF7 only) |
| S16 | FF8 Qhimm wiki page — PlaystationMedia | <https://qhimm-modding.fandom.com/wiki/FF8/PlaystationMedia> (API `?action=parse&page=FF8/PlaystationMedia&prop=wikitext`) | FF8 PSX ISO layout. States **root file IDs 30→127 are "AKAO files (music)"**; field `.DAT` section 8 = "Sounds/AKAOs" | Medium-high (wiki, one author, but specific and testable) |
| S17 | OpenVIII (MaKiPL) | <https://github.com/MaKiPL/OpenVIII-monogame> — `Core/AV/Music/Music.cs`, `Core/AV/Sound/Sound.cs`, `Core/Field/Core/Services/Implementation/MusicService.cs` | Open-source FF8 engine. **It plays the PC version's music, not PSX AKAO**: `.sgt`/`.ogg`/`.wav`/`.mp3` via DirectMusic/NAudio, and `Sound/audio.fmt` for PC sound effects. No AKAO parser | High (code read) — and valuable mainly as a *negative* result |
| S18 | FF8 PC soundfont (community) | <https://musical-artifacts.com/artifacts/7937> | "Converted the `ff8.dls` file (from the PC version) … into .sf2". Confirms the **PC** port's music data is DLS, unrelated to PSX AKAO | Medium (community artifact). **Unavailable on re-check 2026-10-17 (HTTP 403) — see §13.1: snippet-only evidence** |
| S19 | Qhimm forum — "FF7/FF8 Midi audio" | <https://forums.qhimm.com/index.php?topic=19234.0> | Community discussion only: FF7 PC used MIDI synthesis; FF8 PC had a MIDI/DLS-based soundtrack before OGG. No PSX AKAO content | Low (anecdote), cited only for the PC-port distinction |
| S20 | Qhimm forum — "[FF8] Engine reverse engineering" | <https://forums.qhimm.com/index.php?topic=16838.25> | Battle/kernel/save reverse engineering. **Contains no sound-driver work** — the thread the task pointed at is not a sound source | Negative result, recorded |
| S21 | r/FinalFantasy "Final Fantasy 8 Sound Chip?" | <https://www.reddit.com/r/FinalFantasy/comments/t5as3l/final_fantasy_8_sound_chip/> | Community statement that PSX FF8 music is "AKAO frames in a format similar to FF7" with an `INSTR.ALL` of 16-byte ADPCM frames | Low (community), consistent with S1/S6 |
| S22 | PSF-SPU-Player MCP interface doc | local: `C:\AI_Work\PSF-SPU-Player\MCP-BUILD.md` | Documents that the player exposes `open_song` ("did the core recognise an AKAO driver") and a run summary including "AKAO detection" — i.e. the tool the other track already drives can report `driver_type` directly | High (local doc) |

Unavailable / not usable: `grep.app` code search (Vercel challenge); `qhimm-modding.fandom.com` page HTML (403;
API works); the flat-wiki mirror only has 6 of the FF7/PSX/Sound pages, so the per-opcode pages that the main AKAO
page links to are mostly 404 there and were taken from the Fandom API instead.

---

## 3. AKAO baseline: what FF7 (VERSION_1_0) documents

This is the reference model the team asked to lean on. Everything in this section is **FF7** unless stated
otherwise; §9 says what we may assume carries over to FF8.

### 3.1 Sequence container, FF7 shape

From S1, quoted structure:

> `struct AkaoSeqHeader { magic[4]="AKAO"; uint16 id; uint16 length; uint16 reverb_type; AkaoTimeStamp timestamp; }`
> — header size 16 bytes, where `length` is "data length - sizeof(header)".

> "First there is 32-bit number (offset 0x10), which represents bitmask of used channels in this song. After this
> bitmask, there is offsets to channel opcode data counting from current offset. Each offsets is a relative offset
> based on the address *next to* the offset itself. (This is a general rule for early versions of AKAO to interpret
> relative offsets.)"

That "+2 bias" (relative to the address after the 16-bit field) is the single most important structural
difference between early and late AKAO: the 3.x versions drop it, and VGMTrans, the wiki and PSF-SPU-Player all
agree on this (§5.3). The FF7 header also carries a **BCD creation timestamp** (year/month/day/hour/min/sec) at
`0x0A`–`0x0F` (S1), which VGMTrans still parses for < VERSION_2 (`readTimestampAsText`, S6 `AkaoSeq.cpp:191-209`).

Drum map when `0xEC` (turn on drum mode) is used: a table at the end of the sequence of 5-byte records
`{ instrument, key, volume(16-bit, low 8 bits fractional), pan }` (S1).

### 3.2 Timing model (FF7)

- Notes are `0x00–0x99`: "The opcode indicates the note key and length. The note will be keyed off 2 ticks before
  the next note." Within that range the split is notes `0x00–0x82`, ties `0x83–0x8E`, rests `0x8F–0x99` (S1's
  ties/rests descriptions; VGMTrans computes the same split at `AkaoSeq.cpp:566-574`). `0x9A–0x9F` unused.
- Delta time is **stateful** (docs/02 §2.13): `0xA2` overwrites the next note's length, `0xDC` fixes the length for
  subsequent notes with a signed addend. "When `length` is 0, it will be translated to 256 ticks" is a repeated rule
  across slides/LFO delays (S1).
- Tempo is a 16-bit value: `0xE8` sets it, `0xE9` slides it over N ticks. **FF7's conversion is special** and the
  wiki says so explicitly, in the `0xE8` row of S1:

  > "tempo: uint16 | `bpm = tempo / 214.998204` (approximate). More strictly,
  > `bpm = 60.0 / (48 * (65536.0 / tempo) * (0x44E8 / (33868800.0 / 8)))`
  > Note that this coefficient is different from other games with PlayStation AKAO."

  The approximate constant 214.998204 is the FF7 one; VGMTrans derives the same number from a different
  frequency constant (`0x43D1`) and uses `0x44E8` for every other AKAO version (S6 `AkaoSeq.cpp:211-220`). The
  strict formula printed on the wiki page appears to carry `0x44E8` (the "other games" constant) while its
  approximate result is the FF7 one — the page is internally inconsistent at this one point. VGMTrans's code is
  unambiguous: `freq = (version == VERSION_1_0) ? 0x43D1 : 0x44E8`. Both constants are confirmed by the
  independent PSF player (§5.4), so the `0x43D1` reading is the one to use for FF7.
- Time signature `0xFD` (ticks_per_beat, beats_per_measure — "two parameters can be 0 … used for
  initialization") and measure `0xFE` (short) exist (S1). PPQN is 48 (`setPPQN(0x30)`, S6 `AkaoSeq.cpp:132`).

### 3.3 FF7 opcode and effect semantics — the table to use as the baseline

From S1's opcode table (`0x00-0x99` notes, `0xA0-0xFF` commands). Opcode lengths and operand meanings as stated
there, grouped by domain. This is the most complete public FF7 table and is the one to put next to FF8's derived
table.

| Opcodes | Length | Meaning (S1, paraphrased) |
|---|---|---|
| `0x00–0x99` | 1 | Note / tie / rest; note keyed off 2 ticks before the next note |
| `0x9A–0x9F` | 1 | Unimplemented |
| `0xA0` | 1 | Finish channel (end of track) |
| `0xA1` | 2 | Load instrument (0–127) |
| `0xA2` | 2 | Overwrite next note length |
| `0xA3` | 2 | Channel master volume |
| `0xA4` | 3 | Pitch bend slide: `length, semitones(s8)`; length 0 ⇒ 256 |
| `0xA5` / `0xA6` / `0xA7` | 2 / 1 / 1 | Set octave (0–15) / increment / decrement |
| `0xA8` / `0xA9` | 2 / 3 | Channel volume / volume slide (`length, volume`) |
| `0xAA` / `0xAB` | 2 / 3 | Channel pan (64 = centre) / pan slide |
| `0xAC` | 2 | Noise clock frequency (0–0x3F) |
| `0xAD`–`0xB3`, `0xB7`, `0xBB`, `0xBF` | 2 or 1 | ADSR: attack rate, decay rate, sustain level, decay+sustain, sustain rate, release rate, reset, attack mode (1/5), sustain mode (1/3/5/7), release mode (3/7) |
| `0xB4` / `0xB5` / `0xB6` | 4 / 2 / 1 | Vibrato (delay, rate, **form 0–15**), vibrato depth, off. Depth bit7 selects range: 0 ⇒ about ±50 cents, 1 ⇒ about ±700 cents |
| `0xB8` / `0xB9` / `0xBA` | 4 / 2 / 1 | Tremolo (delay, rate, form), depth, off |
| `0xBC` / `0xBD` / `0xBE` | 3 / 2 / 1 | Pan LFO (rate, form), depth, off |
| `0xC0` / `0xC1` | 2 | Transpose absolute / relative |
| `0xC2` / `0xC3` | 1 | Reverb on / off (per channel) |
| `0xC4` / `0xC5` | 1 | Noise on / off |
| `0xC6` / `0xC7` | 1 | Frequency modulation on / off |
| `0xC8` | 1 | Loop point (push nesting level) |
| `0xC9` | 2 | Return to loop point up to N times (0 ⇒ 256) |
| `0xCA` | 1 | Return to loop point (infinite) |
| `0xCB` | 1 | Reset sound effects (noise, FM, reverb, overlay, alternate) |
| `0xCC` / `0xCD` | 1 | Legato on / off ("stop the regular key on and key off … update the pitch only") |
| `0xCE` / `0xCF` | 2 | Noise on/off with a delayed toggle (delay 0 ⇒ 257 ticks) |
| `0xD0` / `0xD1` | 1 | Full-length note mode on / off ("stop the regular key off") |
| `0xD2` / `0xD3` | 2 | FM + delayed toggle |
| `0xD4` / `0xD5` | 1 | Playback-rate side chain on / off (duplicate previous voice's frequency) |
| `0xD6` / `0xD7` | 1 | Pitch→volume side chain on / off |
| `0xD8` / `0xD9` | 2 | Channel fine tuning absolute / relative. **Not cents**: "the `amount` is the multiplicand for the playback frequency … when `amount` is 127 the pitch will be multiplied by 127/128" |
| `0xDA` / `0xDB` | 2 / 1 | Portamento on (speed) / off |
| `0xDC` | 2 | Fix note length (signed addend to current length) |
| `0xDD` / `0xDE` / `0xDF` | 3 | Vibrato depth slide / tremolo depth slide / pan-LFO depth slide |
| `0xE0–0xE7` | 1 | Unimplemented in FF7, code-referenced to `0xA0` |
| `0xE8` / `0xE9` | 3 / 4 | Tempo / tempo slide |
| `0xEA` / `0xEB` | 3 / 4 | Reverb depth (u16) / reverb depth slide |
| `0xEC` / `0xED` | 3 / 1 | Turn on drum mode (s16 offset to drum map) / off |
| `0xEE` | 3 | Unconditional jump (s16 relative) — "can be used to make an infinite loop" |
| `0xEF` | 4 | CPU-conditional jump (`condition` byte + s16) — condition variable set by the game |
| `0xF0` / `0xF1` | 4 | Jump on Nth repeat / break loop on Nth repeat (`times`, s16 dest) |
| `0xF2` | 2 | Load instrument with no attack sample (silence before loop point) |
| `0xF3` | 1 | Unknown, "no actual use in music"; S2 records that it alters the otherwise-unused `AkaoPlayer` field at `+0x54` |
| `0xF4` / `0xF5` / `0xF6` / `0xF7` | 3 / 1 / 2 / 3 | Overlay voice on (instrument, instrument2) / off / volume balance / balance slide — "Play the same melody by different instruments on two voice channels … the two channels share the playback rate … Used in the song 'Anxious Heart'" |
| `0xF8` / `0xF9` | 2 / 1 | Alternate voice on (release_rate) / off — alternate notes on two channels; cited uses "Opening - Bombing Mission", "Tifa's Theme", "Fortress of the Condor" |
| `0xFA–0xFC` | 1 | Unimplemented, code-referenced to `0xA0` |
| `0xFD` | 3 | Time signature (`ticks_per_beat` u8, `beats_per_measure` u8); both may be 0 as init. S5's 0xFD page shows it writing the words at `0x8009A104+0x5a` and `+0x56` and clearing `+0x58`/`+0x5c` — i.e. `ticks_per_beat`, `beats_per_measure`, `beat`, `tick` — an independent confirmation of the `AkaoPlayer` layout in §3.4 |
| `0xFE` | 3 | Measure number (short) |
| `0xFF` | 1 | Unimplemented, code-referenced to `0xA0` |

Effect detail that is easy to get wrong, from S5 (the `0xA8/0xAA/0xA3` page): FF7 does **not** compute
`volume/128` panning. It indexes two 256-entry lookup tables with the pan parameter and then scales:

```
left_volume  = VOLUME_TABLE_L[pan] * ((A8_value * A3_value * 0x7F) / 128) / 256 / 128;
right_volume = VOLUME_TABLE_R[pan] * ((A8_value * A3_value * 0x7F) / 128) / 256 / 128;
// if no 0xA3 appears, use 0x7F for the master volume
```

The same page dumps both tables verbatim; S2 places them at `0x80049C44` (`VOLUME_TABLE_L[128]` — note the wiki's
table array is declared 256 entries and used with an 8-bit index) and `0x80049E44`, and the LFO forms at
`0x8004A5CC` (`LFO_FORMS[16]`, one pointer per form value used by `0xB4/0xB8/0xBC`). S5's `0xB4/0xB5` page dumps
all 16 signed-16-bit wave tables (forms 0x00–0x0F, forms 0x0D/0x0E aliased to 0x09/0x08). **If FF8's LFO tables are
the same, these 16 arrays can be reused as-is; if not, FF8's tables must be located in the FF8 image and compared.**

### 3.4 FF7 driver code map and runtime structures — the model to map FF8 onto

S2 is a symbol map of the FF7 driver derived from `SCUS_941.63`. The names are the wiki author's, but the addresses
are real and the structs are laid out from observation. Highest-value entries:

| Address | Symbol | Why it matters |
|---|---|---|
| `0x800294BC` | `_AkaoReset` | Driver reset |
| `0x8002988C` | `AkaoInitialize` | Init + load initial instrument set |
| `0x80029AF0` | `AkaoSetReverbMode` | Reverb type (matches header `reverb_type`) |
| `0x80029B78` | `_AkaoTransferSeqBody` | Copies the AKAO sequence into RAM at `0x80083580` (`g_AkaoSeqData`) |
| `0x80029C48` | `_AkaoLoadTracks` | Builds the track objects |
| `0x8002DA7C` | `AkaoPostMessage` | Command queue. **Opcode 0x10 = load and start a sequence** (returns 0 success / 1 already loaded / −1 bad signature); **opcode 0x92 = set the `0xEF` condition variable** |
| `0x8002E478` | `_AkaoDspOnTick` | Per-tick DSP |
| `0x8002ED34`, `0x8002F24C` | `_AkaoCalculateVolumeAndPitch`, `...2` | Volume/pan/pitch math |
| `0x8002F738` | `_AkaoDspOverlayVoice` | `0xF4` overlay voices |
| `0x80030148` | `_AkaoSpuPitchLFOVoice` | Pitch LFO (the `B4` vibrato) |
| `0x80030234` | `_AkaoTimerCallback` | "Sound callback event that is periodically triggered by root counter 2" — this is the driver's tick source |
| `0x80030E7C` | `_AkaoDispatchVoice` | "Dispatch voice opcodes until the next note or end of track" |
| `0x80031820` | `AkaoSetInstrument` | Program change (`0xA1`) |
| `0x800318BC` / `0x80031A70` | `_AkaoReadNextNote` / `_AkaoFindNextEndPoint` | Note timing |
| `0x80049548` | `MESSAGE_HANDLERS[256]` | Message dispatch table |
| `0x80049948` | `VOICE_OPCODE_LENGTHS[0x60]` | **Opcode length table for 0xA0–0xFF** ("0 for end of track and branches") |
| `0x80049AA8` | `VOICE_OPCODES[0x60]` | **Opcode handler table for 0xA0–0xFF** |
| `0x80049C28` | `DELTA_TIME_TABLE[11]` | Note-length table (the `note % 11` / `note / 11` scheme from S1's example) |
| `0x8004A60C` | `EMPTY_ADPCM[32]` | Silence used by `0xF2` |

Two runtime structs are documented completely (S2) and are the best available description of an AKAO player:

- **`AkaoPlayer`** (instance at `0x8009A104`): `stereo_mode`, voice bitsets, `tempo` at `+0x18` as **Q16
  fixed-point**, `tempo_slope`, `time_counter` ("0x10000 = 1 tick"), overlay/alternate/noise/reverb/pitch-LFO voice
  bitsets, reverb type/depth (+ Q16 slope), `tempo_slide_length`, `song_id`, `condition`/`condition_ack`,
  `noise_clock`, `field_54` (altered by `0xF3`), and then the four tempo/position words:
  **`beats_per_measure` at `+0x56`, `beat` at `+0x58`, `ticks_per_beat` at `+0x5a`, `tick` at `+0x5c`,
  `measure` at `+0x5e`.**
- **`AkaoPlayerTrack`** (instances at `0x80096608 + N*0x108`): `addr`, `loop_addrs[4]`, `drum_addr`,
  `vibrato/tremolo/pan_lfo` pointers, overlay/alternate voice numbers, `master_volume`, `pitch_of_note`,
  pitch-bend amplitude, `voice_effect_flags`, volume + slope, `delta_time_counter`, `gate_time_counter`,
  `instrument`, slots, `pan`, `octave`, pitch-slide fields, `previous_note_number`, `portamento_speed`,
  `legato_flags`, the full vibrato/tremolo/pan-LFO block (`delay`, `delay_counter`, `rate`, `rate_counter`,
  `form`, `max_amplitude`, `depth`, slide counters/slopes), `noise_on_off_delay_counter`,
  `pitchmod_on_off_delay_counter`, `loop_layer`, `loop_counts[4]`, `previous_delta_time`, `forced_delta_time`,
  `overlay_balance`, `transpose`, `tuning`, `note`, `pitch_slide_amount`, LFO amplitudes and an embedded
  `AkaoSpuVoiceAttr spu_attr`.

**This `AkaoPlayer` layout is not FF7 trivia: PSF-SPU-Player's AKAO monitor discovers exactly these fields while
FF8 plays (§5.5). That is hard evidence that FF8's driver kept the same player-state layout.** It is the closest
thing to a public "FF8 voice-priority / tempo model" that exists: the wiki documents FF7's `active_voices`,
`key_on_voices`, `keyed_voices`, `key_off_voices`, `saved_active_voices` bitsets (S2), which is the allocation
bookkeeping any voice-priority algorithm would consult. FF8's own algorithm is still unmeasured.

### 3.5 FF7 instrument/sample bank formats

- `INSTRx.ALL` (S3): two 32-bit numbers at the start — first "somehow related to SPU memory offset", second "offset
  of last ADPCM frame"; sample data from `0x20`; all of `INSTR.ALL` DMA'd to SPU at `0x0202`.
- `INSTRx.DAT` (S3): the instrument index record, and the one record format the FF7 wiki gives in full:

```
struct InstrumentIndex {
  uint32_t attack_offset;   // SPU address of attack part
  uint32_t loop_offset;     // SPU address of loop part
  uint8_t  attack_rate;     // 0x00-0x7F
  uint8_t  decay_rate;      // 0x00-0x0F
  uint8_t  sustain_level;   // 0x00-0x0F
  uint8_t  sustain_rate;    // 0x00-0x7F
  uint8_t  release_rate;    // 0x00-0x1F
  uint8_t  attack_mode;     // 0x05 exponential, else linear
  uint8_t  sustain_mode;    // 0x01 lin up, 0x05 exp up, 0x07 exp down, else lin down
  uint8_t  release_mode;    // 0x07 exponential decrease, else linear
  uint32_t pitch[12];       // predefined pitch set per note
};
```

  Note the shape: **16 bytes of header-ish data + a per-instrument "pitch[12]" set**, with the ADSR split into
  individual rate/mode bytes rather than packed PSX ADSR words. VGMTrans's FF7 path still models this as
  0x40-byte art records with "Base Pitch (C…#…B)" words (S6 `AkaoInstr.cpp`, `VERSION_1_0` branch) — identical
  0x40 size, which is why the two agree.
- The FF7 wiki also documents the **DMA/SPU-address coordinate frame**: INSTR.ALL is copied to SPU RAM as one
  chunk, so instrument offsets are SPU addresses, not file offsets ("subtract 0x0ff0" to translate INSTR.ALL).
  This is the same class of confusion that bit us with the FF8 `0x800` assumption (§6.1): *AKAO bank offsets are
  addresses in the consumer's address space, not file offsets.*

### 3.6 Independent FF7 implementation (second opinion)

ValleyBell's `AKAO2MID.bas` (S15) is a standalone FF7 AKAO→MIDI converter. It is cited by VGMTrans issue #300
as the only implementation that recovers note **velocity** data that VGMTrans does not. Its value here is as a
second, independent reading of FF7 opcode behaviour — when our FF8 derivation disagrees with VGMTrans it is worth
checking which one ValleyBell's code resembles.

### 3.7 What the FF7 baseline does *not* give us

1. It is VERSION_1_0. FF8 is VERSION_3_1: different header size, different track-bit offset, different pointer bias,
   different sample/instrument record sizes, and an `0xFE`-prefixed sub-opcode space that does not exist in FF7.
2. It documents FF7's **opcode numbers**, not FF8's. The FF8 command set is a superset/re-map; the only
   machine-readable map is VGMTrans's 3.1 branch (§8), which is itself visibly incomplete (many
   `EVENT_UNIMPLEMENTED`).
3. It says nothing about FF8's **voice-priority/allocation policy**, which was never documented for any AKAO game.
4. Its addresses are `SCUS_941.63` addresses; FF8's driver is at different addresses in the FF8 psflib.

---

## 4. PSF1 container and PSFLib layering — the authoritative facts

From the PSF specification v1.4 (S9), which is the format author's own document:

- File structure: `"PSF"`, version byte (`0x01` = PlayStation), reserved-size `R`, compressed-program length `N`,
  CRC-32 of the compressed program, reserved area, zlib program, then optional `[TAG]` text. **Program section for
  PSF1 = "PS-X EXE consumer-format executable file, including header."** Uncompressed size "must not exceed
  2,033,664 bytes."
- PS-X EXE header fields: `0x000 "PS-X EXE"`, `0x010` initial PC, `0x018` text start address, `0x01C` text size,
  `0x030` initial SP, `0x04C` region marker. "Text section should be a multiple of 2048 bytes."
- **Where execution starts.** This is the rule the team asked about, and it is precise (S9, MiniPSF section):

  > "Check for the presence of a `_lib` tag. If present: RECURSIVELY load the EXE data from the given library file …
  > Make the `_lib` EXE the current one. **We will use the initial PC/SP from the `_lib` EXE.** Superimpose the
  > originally loaded PSF EXE on top of the current EXE using its text start address and text size."

  So: **the base psflib EXE's PC/SP are used; the per-song PSF's own PC/SP are ignored when a `_lib` is present.**
  For FF8 that means playback begins at the FF8 psflib's PC (`0x80011534` by our measurement, §6.2), not at any
  address in the per-song overlay.
- Overlay rules: "_libN" for N≥2 are superimposed without changing PC/SP; "EXEs must always be contiguous … grow
  the target EXE start/end points as necessary and fill the unused space with zeroes." Region comments: "Region
  information in all `_lib` EXE headers should be ignored; only the original EXE's region information should be
  considered."
- Emulation surface for PSF1: R3000, interrupts/syscalls, 2 MB RAM mirrored through 8 MB, 1 KB scratchpad, SPU,
  DMA channel 4, root counters 0/1/2, VBlank IRQ, "all kernel functions"; **no** GPU/CDROM/GTE, no other DMA
  channels (S9 "PSF1 Emulation Notes").
- Tags: `_lib*`, `_refresh`, `volume`, `length`, `fade`; unknown variables are legal; variables beginning `_` are
  reserved for the player (S9 "Tag Format").

Implementation cross-check (S7, VGMTrans `PSFLoader.cpp`): it implements exactly the spec — recursive
`load_with_libs`, `overlay(img, addr, ...)` where for PSF1 `addr = getExe<u32>(0x18)` (text start) and the overlay
offset is `dataOffsetForVersion(version)` (0x800 for PSF1); the result is handed to the scanner as one
`VirtFile`. That is why **VGMTrans must be given a PSF *with its psflib next to it*** for FF8; if the `_lib` cannot
be opened the loader throws and asks the user for a folder (S7, `tryOpenLib`). See §7.5.

---

## 5. How PSF players detect the AKAO driver generation — `AKAO_EARLY` vs `AKAO_LATE`

This is the question "what does driver type 2 mean". The answer is concrete and readable in PSF-SPU-Player's
AKAO monitor (S13). The identifiers the task asked us to search for (`PSF1_MUSIC_DRIVER_AKAO_LATE`,
`psf1_music_header_state`, `Psf1AkaoPlaybackState`, `driver_type`) live in that player: the enum is declared in
`source/include/psf2_provider_imported.h` and the state struct is:

```c
enum { PSF1_MUSIC_DRIVER_NONE = 0, PSF1_MUSIC_DRIVER_AKAO_EARLY = 1,
       PSF1_MUSIC_DRIVER_AKAO_LATE = 2, PSF1_MUSIC_DRIVER_SONY_SEQ = 3 };
typedef struct Psf1AkaoPlaybackState {
  uint32_t tempo; uint16_t beats_per_measure, ticks_per_beat, current_beat, current_tick,
           measure, beat_denominator; uint8_t detected, early_format, driver_type;
} Psf1AkaoPlaybackState;
```

### 5.1 The scan (S13, `audacious_akao_scan_sequences`, lines 679–846)

It walks the whole 2 MB emulated PSX RAM looking for `"AKAO"`. For each hit it reads `size = u16@+6`, bounds-checks
`8 ≤ size ≤ 0x10000`, and computes `sequence_end = offset + size + 0x10`. It then forms **two competing
hypotheses from the same header**:

- **EARLY (FF7-style)**: track bitmask at **`+0x10`**; must be non-zero, high byte zero, popcount ≤ 24. First track
  pointer at `+0x14`; **track start = (offset+0x14) + 2 + relative** (the +2 bias).
- **LATE (3.x-style)**: track bitmask at **`+0x20`**; for the first set channel `c`, pointer field at
  `offset+0x40+c*2`, **track start = field + relative** (no bias); pointer-table end =
  `offset+0x40+(last_channel+1)*2`.

Then it looks for the tempo in each candidate's first track: **EARLY via opcode `0xE8` + u16**; **LATE via
`0xFE 0x00` + u16**. Only sequences with a found tempo are recorded. Note the deliberate leniency: a single header
can satisfy the early *bitmask* test by accident (Balamb Garden's `+0x10` is `0x0000007F` [M]), so the
disambiguation that actually decides the generation is the tempo opcode discovery in the track body — i.e. **FF8 is
classified LATE because its first track contains `FE 00`, not `E8`.**

### 5.2 The "initial state" parse (S13, `audacious_akao_initial_state_from_track`, lines 560–655)

From the first 128 bytes of the first track it requires all three of:

| | EARLY | LATE |
|---|---|---|
| tempo | `0xE8` + u16 (non-zero) | `0xFE 0x00` + u16 (non-zero) |
| time signature | `0xFD`, `timebase`, `beats`; timebase 12–192 dividing 192, beats 1–16 | `0xFE 0x15`, `timebase`, `beats` (same validation) |
| measure | `0xFE`, u8 | `0xFE 0x16`, u8 |

and it requires the three finds to be within ±64 bytes of each other (a sanity constraint on a single track
prologue). It then fills the state: `ticks_per_beat`, `beats_per_measure`, `measure`, `beat_denominator =
192/ticks_per_beat`, `early_format`, and `driver_type = EARLY ? 1 : 2`. Multiple tracks' candidate states must
agree (`audacious_akao_merge_initial_state`); a disagreement marks `initial_state_conflict` and the whole
inference is dropped rather than guessed.

So the full meaning of the readout:

- **driver type 1 (EARLY)** = FF7-family AKAO: mask `0x10`, pointer bias +2, tempo `E8`, meter `FD`, measure `FE`.
- **driver type 2 (LATE)** = 3.x-family AKAO: mask `0x20`, no pointer bias, tempo `FE 00`, meter `FE 15`,
  measure `FE 16`.
- **driver type 3 (SONY_SEQ)** = a genuine Sony `SEQ`/`VAB` driver found by the same monitor, with a completely
  different tempo model (`60000000/tempo` µs). Also `psf1_music_header_state_supported()` accepts only these three.

The player reports `driverType=2` for FF8 (observed by the other track) and that is exactly what this code
implies. `BEATS/ticks/measure` in the UI come from this state, not from the (unparsed) sequence bytes.

### 5.3 The same distinction, stated independently

VGMTrans encodes the identical split in `AkaoSeq::parseHeader` / `parseTrackPointers` (S6):
version ≥ 3.0 ⇒ track bits at `+0x20`, header `0x40`, track pointer table at `0x40`, `base = p` (no +2); versions
< 3.0 ⇒ track bits at `+0x10`, header `0x14` or `0x20`, `base = p + 2`. The wiki (S1) states the +2 rule as a
property of "early versions". Three independent implementations agree, which is as close to a primary fact as
this format gets.

### 5.4 The tempo divisor question — where `214.998204082` and `218.453333333` come from

The task asked for the file that computes these two constants. They are in the **player**, not the emulator, in
`source/app/psf2_spu2_player.c` (S13, public GitHub URL in the inventory):

```c
static double psf1_tempo_bpm(uint32_t sequence_tempo, int early_format, int driver_type) {
    const double divisor = early_format ? 214.998204082 : 218.453333333;
    if (driver_type == PSF1_MUSIC_DRIVER_SONY_SEQ)
        return sequence_tempo != 0u ? 60000000.0 / (double)sequence_tempo : 0.0;
    return (double)sequence_tempo / divisor;
}
```

That is the whole computation: **BPM = raw_tempo / 214.998204082 for the FF7-family (early) driver and
raw_tempo / 218.453333333 for the late driver**, and a third branch for Sony SEQ. The two constants are not magic:
they are VGMTrans's `getTempoInBPM` (S6) with `PPQN = 0x30`, `SPU clock 33868800`, `/8`:

```
BPM = 60 / (48 * (65536/tempo) * (freq / (33868800/8)))
freq = 0x43D1 (17361) -> BPM = tempo / 214.9982   (FF7)
freq = 0x44E8 (17640) -> BPM = tempo / 218.4533   (all other AKAO versions)
```

and the FF7 wiki states the same 214.998204 approximation and warns it differs from other AKAO games (S1, `0xE8`
row). **Consequence for us: FF8's tempo is the "late" constant, so `BPM = tempo/218.453333333` — the same formula
as FF9/SaGa/Chrono Cross — and the FF7 formula in `docs/10` must not be carried into FF8.** (The wiki's strict
formula text for FF7 uses `0x44E8`; the code of both independent implementations and the wiki's own numeric
result make `0x43D1` the correct FF7 constant. Flag this as a documentation defect on the wiki, not a
disagreement about behaviour.)

### 5.5 The beat/tick/measure counter discovery — and why it proves FF8's player struct

To display position while a song plays, the monitor does not parse the sequence: it searches RAM for the *runtime
counter block*. From `audacious_akao_find_counter` (S13, lines 848–936):

- A `tempo_address` is any even address whose u16 value is one of the tempo words the scan has already seen
  (`audacious_akao_tempo_format`).
- For each, `base = tempo_address + distance`, `distance ∈ [0x10, 0x100]` step 2, and
  `audacious_akao_counter_fields_valid(base)` requires:

  | field | address | constraint |
  |---|---|---|
  | `beats_per_measure` | `base-2` | 1–16 |
  | `current_beat` | `base` | `< beats_per_measure` |
  | `ticks_per_beat` | `base+2` | 12–192 |
  | `current_tick` | `base+4` | `< ticks_per_beat` |
  | `measure` | `base+6` | — |

- Scoring prefers `distance = 0x3C`, plus a bonus if `beats_per_measure == 4` and `ticks_per_beat == 0x30`, and
  rejects blocks that fall inside a sequence range or were previously rejected by the consistency check.

Compare that with FF7's documented `AkaoPlayer` (S2, §3.4): `beats_per_measure +0x56`, `beat +0x58`,
`ticks_per_beat +0x5a`, `tick +0x5c`, `measure +0x5e`, i.e. **`base = player+0x58` and exactly the same
`base-2/base/base+2/base+4/base+6` pattern, with the tempo Q16 word at `player+0x18` ⇒ `distance = 0x40`.**
The heuristic was written for FF7 and keys on `distance≈0x3C`, `bpm=4`, `ticks=48`; it finds the block on FF8 too.
Therefore **FF8's driver keeps the FF7 `AkaoPlayer` field order**: FF8 is not merely "AKAO-like", it is the same
player state machine with a different sequence/bank encoding. That is the strongest single external-data point in
this document for the "FF8 is FF7's driver with extensions" hypothesis — but note what it does *not* prove: it is a
layout compatibility claim, not a code-identity claim.

---

## 6. FF8-specific findings

### 6.1 Fixture structure — what the FF8 PSF set actually is [M]

Established from `FF8PSF/` (read-only inspection; the byte-level track owns re-deriving this):

- Every `.psf` carries `psfby=Neill Corlett`, `year=1999`, `game=Final Fantasy 8`, **no `album=` tag**,
  `_lib=ff8.psflib` (this last detail matters for VGMTrans, §7.2).
- `ff8.psflib` decompresses to a **PS-X EXE with text at `0x80010000`, text size `0x190800`**, i.e. the full
  1.6 MB FF8 main program text, PC `0x80011534`, SP `0x801FFFF0`.
- Each per-song `.psf` decompresses to **`0x70800` bytes of text at VMA `0x80100000`** (462 848 bytes), which is
  superimposed over the upper half of the base text exactly as S9 prescribes. So the per-song overlay *replaces*
  the region `0x80100000–0x80170800` of the base image.
- The overlay's own PS-X EXE header repeats PC `0x80011534` (harmless: per S9 the lib's PC is what is used).

The load-bearing correction to the team's working note: **the two base sample collections are at VMA
`0x800C0000` and `0x800D0000`, not `0x800C0800`/`0x800D0800`.** The `AKAO` magic appears exactly twice in the base
text, at those two addresses. Precisely: `0x800C0800` is *inside* collection A's articulation table (art record
index 0x7C of 256, at `0x800C0040 + 0x7C*0x10`), and `0x800D0800` is 0x5C0 bytes into collection B's sample data
(B's 32 art records end at `0x800D0240`). That is why the earlier working note mis-located the headers.
Collections (our measurement):

| Collection | VMA | `+0x04` id | `+0x10` SPU dest | `+0x14` sample-section size | `+0x18` startArt | `+0x1C` nArts |
|---|---|---|---|---|---|---|
| base A | `0x800C0000` | 0 | `0x3100` | `0x6F80` | 0 | **256** |
| base B | `0x800D0000` | 5 | `0xB000` | `0x1FF40` | 32 | 32 |
| per-song (Balamb Garden) | `0x80100BA8` | 0x1D | `0x2B000` | `0x3F700` | 64 | 64 |

and the sequence (Balamb Garden) sits at **`0x80100014`** — 0x14 bytes into the overlay, after a small
song-descriptor blob — with `id=0x1B`, `length=0xB90`, `reverb_type=4`, `+0x14 = 0x1D` (the associated sample-set
id, matching the per-song collection's id), track bitmask `0x03FFFFFF` = **26 tracks**, instrument-set pointer
`0xA10` at `+0x30` (⇒ `0x80100A54`) and drum pointer 0. Track pointers at `+0x40` are u16 **offsets from the
pointer entry itself with no +2 bias**, consistent with §5.3. Instrument set at `0x80100A54`: 16-entry pointer
table `[0, 0x68, 0x98, 0xC0, 0xD8, 0x100, 0x118, 0xFFFF, …]` (programs 0–6), instruments at
`instrSet+0x20+ptr`, and 8-byte region records in exactly VGMTrans's 3.x layout:
`[artID, keyLow, keyHigh, attackRate, sustainRate, sustainMode, releaseRate, volume]`. Program 0's first regions:
`20 00 2A 00 7F 03 0B 7F` = art 0x20, keys 0–42, AR 0, SR 0x7F, SM 3, RR 0x0B, vol 0x7F; then art 0x21 keys
43–47, art 0x22 keys 48–52, … each preceded by an 8-zero-word terminator only at the end.

**The three sample collections plus art-id ranges explain the multi-collection problem VGMTrans documents
(S8 #526):** art ids 0–255 exist in base A, 32–63 again in base B, 64–127 in the per-song collection. A program's
regions may reference any of them, so a correct reader must union the collections and let the higher
`starting_art_id` win for overlapping ids (`AkaoColl::mapSampleCollections`, S6).

### 6.2 How playback gets going [M + UNVERIFIED]

The psflib's entry point `0x80011534` disassembles as a **stock Psy-Q C runtime startup**, not a hand-written
stub: it clears a BSS range (`0x8005F0F0`…`0x8008E958`), loads SP from a table, then `jal 0x80047184` (the C
`main`). The sequence, banks and per-song data are already in the image because the overlay overwrote
`0x80100000+`.

What is **not** publicly documented, and not yet measured by us, is the exact mechanism by which the driver reaches
`AkaoPostMessage(0x10)` from that stock startup — i.e. whether Neill Corlett's rip tool patched the FF7/FF8 EXE
somewhere below `0x80100000`, or whether the overlay itself contains the patched entry path. The PSF spec (S9)
says nothing about this; it only says "the program is responsible for initializing the SPU, loading samples, setting
up interrupts, etc. — anything a real program must do." **Flag: [UNVERIFIED]; a driver-track trace question, not an
external one.** What *is* external and relevant is that the working reference player starts at the lib PC and the
result plays correctly (S12), so the mechanism is self-contained in the provided image.

### 6.3 The FF7↔FF8 instrument/ADSR model, as far as external code documents it

- The 3.1 **articulation** (sample-collection) record is **0x10 bytes**, not the 0x40 of VERSION_1_0/1.1/3.0, and
  VGMTrans's 3.1/3.2 parser reads it as
  `sampleOffset u32, loopPoint u32, fineTune s16, unityKey u16, ADSR1 u16, ADSR2 u16` (S6 `AkaoInstr.cpp`,
  `parseSampleInfo`, `version() >= VERSION_3_1` branch). Note `loopPoint` is stored **relative to the collection's
  sample section** in the file (`readWord(+4) - readWord(+0)`) — consistent with our fixture dump where record 0 has
  `sampleOffset 0, loopPoint 0x20`.
- The 3.x **instrument set** region record is 8 bytes and is parsed as
  `artID, keyLow, keyHigh, attackRate, sustainRate, sustainMode, releaseRate, volume` with a terminator word==0
  (S6). Confirmed byte-for-byte against FF8 (§6.1), so **this part of VGMTrans's FF8 model is right even though it
  is running the 3.2 branch** — the record sizes are identical for 3.1 and 3.2 in its source.
- **The ADSR merge** (Lead's driver evidence, cross-checked against S6): VGMTrans's `AkaoColl::loadMain` (S6
  `AkaoFormat.cpp`) combines the region bytes into the art's PSX ADSR words:

  ```cpp
  adsr1 &= ~0x7F00; adsr1 |= (rgn->attackRate & 0x7F) << 8;
  adsr2 &= ~0xFFDF; adsr2 |= (rgn->sustainRate & 0x7F) << 6;
  adsr2 |= (rgn->sustainMode & 0x07) << 13; adsr2 |= (rgn->releaseRate & 0x1F);
  // TODO: confirm the actual logic. This is simply a guess.
  ```

  with the comment `// TODO: confirm the actual logic. This is simply a guess.` VGMTrans PR #526 describes the same
  feature as "Combines instrument region ADSR with articulation data ADSR … This fixes a lot of tracks with
  broken-sounding instruments" (S8). **The FF8 driver's own code at `0x8001B4F4`–`0x8001B6xx` (melody) and
  `0x8001B820+` (drums) implements the same merge** — `ADSR1 = (art.ADSR1 & 0x80FF) | (region.attackRate << 8)`,
  `ADSR2 base = art.ADSR2 & 0x201F`, then OR `region.sustainRate << 6`, sustain mode byte 3/5/7 → `0x4000/0x8000/0xC000`
  (bits 14–15), release rate ORed into bits 0–4 later in the function (Lead's disassembly of the FF8 psflib base
  text; addresses are FF8 VMA, not FF7). So the merge is **real and measured**, VGMTrans guessed the same thing,
  and the exact masks are now known from the driver. Do not cite VGMTrans as the authority for it — cite the driver
  and note the agreement.
- **`art+8` is not a fine-tune in cents.** VGMTrans converts it to cents and re-expresses it as coarse/fine semitone
  offsets (`freq_multiplier = 1 + raw/32768` for non-negative raw, `u16/65536` for negative; S6). The FF8 pitch
  routine at `0x8001B690` loads `lh 8(art)` as a **multiplier** used with the semitone pitch table at `0x800517F4`
  and the unity key `lh 0xA(art)` — so the raw field is a playback-rate/pitch ratio (e.g. `-21874` as u16 =
  0.666…), not tuning cents. VGMTrans's field *name* (`fineTune`) is misleading; its maths happens to preserve the
  ratio. Any FF8 tuning model must use the ratio directly (Lead's driver evidence, supported by VGMTrans's
  `freq_multiplier` formulas and the FF7 wiki's `0xD8` "not a log-based parameter like cents" remark, S1).

### 6.4 FF8's place in the AKAO version history (external claim)

VGMTrans's version table (S6, `AkaoFormatVersion.h`) is the only enumerated AKAO version list in public code, and it
places **Final Fantasy 8 at `VERSION_3_1`** together with Chocobo Dungeon 2, Chocobo Racing, SaGa Frontier 2 and
Racing Lagoon, with the comment "Sample attribute data layout has changed". It places **FF9 at `VERSION_3_2`** with
Legend of Mana, Front Mission 3, Chrono Cross, Vagrant Story, FM3 and FF Origins-FF2, commented "Slight breaking
changes on opcode mapping". Provenance caveat already recorded in `docs/02` §2.12: these version numbers and names
are **VGMTrans's own taxonomy**, not Square's. What is externally *attested* is only the shape of the evolution:
header sizes 0x14/0x20/0x40, the `0xFC` meta event appearing at 1.1/1.2, sample-attribute layout changing at 3.0
and 3.1, opcode remaps at 3.2 (all per S6). **No primary Square source exists for any of it**, and no public
document states what specifically changed in the *sequence* encoding at 3.1 beyond "sample attribute data layout".

### 6.5 FF8 community reverse engineering — status

| Project | What it does | Relevance to FF8 PSX AKAO |
|---|---|---|
| **OpenVIII** (`MaKiPL/OpenVIII-monogame`, S17) | Open-source FF8 engine reimplementation | **None for PSX AKAO.** `Core/AV/Music/Music.cs` plays the **PC** soundtrack from `.sgt/.ogg/.wav/.mp3` via DirectMusic/NAudio; `Core/AV/Sound/Sound.cs` reads the **PC** `Sound/audio.fmt`. `MusicService` field-music calls are `NotImplemented` stubs. It contains no AKAO parser and no PSX driver code. Valuable as a confirmation that the PC and PSX music systems are unrelated |
| **Ifrit** | FF8 enemy/stat editor (mentioned in Qhimm thread S20) | No sound/bank support |
| **Deling** | FF8 field editor | Fields only; the field `.DAT` has a "Sounds/AKAOs" section (S16) but Deling does not decode it |
| **Hyne** | FF8 save editor | No relation to sound |
| **PuPu** | FF8 battle/GF tool | No sound support |
| **PSXPrev** | PSX file scanner (models/textures/animations) | No AKAO/audio scanner at all (<https://github.com/rickomax/psxprev>) |
| **FF8 Rinoa's Toolset** (`MaKiPL/FF8-Rinoa-s-Toolset`) | FF8 all-in-one modding toolkit | GitHub tree contains no sound/AKAO/music/sf2 code paths |
| **FF8 "Roses and Wine"** etc. | PC music replacements (sgt/ogg) | PC only |
| **FF8 PC soundfont** (S18) | `ff8.dls` → SF2 conversion | PC DLS instrument set, not PSX ADSR/art records |
| **PSF-SPU-Player** (S12/S13) | Plays FF8 PSF and reports AKAO state | The only working AKAO "reader" for FF8, and it is a *runtime oracle*, not a format document |

### 6.6 Nobody has published FF8 sequence opcodes or voice priority — negative result

Searches performed (all returned only the sources already listed, or nothing relevant): "FF8 AKAO opcodes",
"Final Fantasy VIII sound driver reverse engineering", "FF8 PSX music format", `site:forums.qhimm.com FF8 AKAO`,
"FF8 voice priority PSX sound driver", and the FF7-wiki/FFRTT wiki page lists (S4: the only AKAO pages are FF7's).
The FF7 wiki has no FF8 counterpart; the Qhimm FF8 wiki pages are `FF8/PlaystationMedia`, `FF8/Field/Script/*`,
`FF8/Variables` — media layout and field scripting only; the two long FF8 reverse-engineering forum threads found
(S20 and the "FF7/FF8 Midi audio" thread S19) contain no sound-driver work.

**Conclusion, stated for the plan: there is no public FF8 opcode table, no public FF8 bank/articulation
documentation, and no public description of FF8's voice-priority algorithm. The team's own driver reading is the
only source that will exist.** Every FF8 claim in the plan must be either measured from the driver or marked
[UNVERIFIED]. Where the FF8 opcode number matches an FF7 number and the surrounding code shape matches, FF7
semantics are the prior to test; where they differ, the driver decides.

### 6.7 FF8 PC port music (recorded so it is not confused with the goal)

FF8 PC (1999) ships `ff8.dls` (a DLS instrument set) and `.sgt`/DirectMusic files; the community converted
`ff8.dls` to SF2 (S18). OpenVIII's code confirms `.sgt`, `ogg`, `wav`, `mp3` and a `Music/dmusic` directory (S17).
The 2013/2019 releases add OGG. None of this is the PSX AKAO path: the PC port uses MIDI/DLS-style synthesis, the
PSX release uses the AKAO driver and PSX ADPCM banks. **Do not model FF8 from `ff8.dls`; it is a different
instrument mapping.** The only relationship worth noting is that the music *compositions* and the track numbering
are the same, and FF8 PSX ISO root file ids 30–127 are the AKAO songs (S16), which line up with the 90-song PSF set.

---

## 7. VGMTrans: what it gets right about FF8, and exactly why it looks broken

### 7.1 It does overlay the psflib correctly (S7)

`PSFLoader` implements the S9 algorithm: recursive `_lib` load, then `overlay()` of the per-song EXE at its text
start address; the scanner sees one combined image (via `VirtFile`). So the *layering* is not the bug.

### 7.2 Version detection cannot work for FF8 — it keys on the PSF `album` tag

`AkaoScanner::determineVersionFromTag` (S6) maps

```cpp
if (album == "Chocobo Dungeon 2" || album == "Final Fantasy 8" || album == "Final Fantasy VIII"
    || album == "Chocobo Racing" || album == "SaGa Frontier 2" || album == "Racing Lagoon")
  return AkaoPs1Version::VERSION_3_1;
```

and it reads **`file->tag.album`**. FF8's PSF set has `game=Final Fantasy 8` and **no `album=` tag** at all
(§6.1). VGMTrans's `PSFFile::tagFromPSFFile` (S6 `components/PSFFile.cpp`) builds the tag struct from the PSF tags
without synthesising an album, and `PSFMetadataHints` (S7) registers hints only for GSF and NDS PSF — there is no
PSF1-AKAO hint. Therefore **for FF8 every tag-based lookup returns `UNKNOWN`.**

### 7.3 The byte-level fallback can never return 3.0 or 3.1

```cpp
AkaoPs1Version AkaoSeq::guessVersion(...) {          // S6 AkaoSeq.cpp:70-77
  if (readWord(offset + 0x2C) == 0) return VERSION_3_2;
  else if (readWord(offset + 0x1C) == 0) return VERSION_2;
  else return VERSION_1_1;
}
```

There is **no branch that yields VERSION_3_0 or VERSION_3_1**. So an FF8 sequence (whose `+0x2C` is 0) is parsed as
**VERSION_3_2, i.e. FF9's event map**. `AkaoSampColl::guessVersion` likewise can only return 1_1/2/3_0/3_2 (S6).

Consequence, precisely bounded:

- **Header/geometry parse is fine.** 3_2 and 3_1 share track-bits offset `0x20`, header `0x40`, track-table base,
  and the 8-byte region / 0x10-byte art sizes. Our replication of VGMTrans's predicates on the correctly layered
  Balamb Garden image shows **all four AKAO signatures present and all predicates passing**
  (`isPossibleAkaoSampColl` true for all three collections; `isPossibleAkaoSeq` true; `guessVersion` 0x32 for all;
  header parse gives id 0x1B, 26 tracks, instr ptr → `0x80100A54`).
- **Event semantics are not fine.** The 3_2 map differs from the 3_0/3_1 map in the `0xFE` sub-opcode space and in
  `0xE4–0xE6` (§8.3). Any FF8 stream that uses those bytes will desync/decode as the wrong event.

**So: VGMTrans is not "unable to parse FF8 sample collections"; it is able to parse the *geometry* while using the
wrong *sequence vocabulary*, and it cannot label the version.** The team's observed `isPossibleAkaoSampColl` failure
was not reproduced here. The two plausible causes, to check if it recurs: (a) VGMTrans was pointed at a `.psf`
without `ff8.psflib` in the same folder — the loader then throws, asks the user for a folder, and may fall back to
the per-song program only (in which case only the per-song collection, id 0x1D, is present); or (b) the scan ran on
the **`.minipsf` rip set** (`FF8PSF/FF8 *.minipsf`), whose files are a *different* rip with different sizes and
possibly a different `_lib` name. Mark as [UNVERIFIED] pending a reproduction.

### 7.4 The FF7-only hard-coded loader

`AkaoScanner::scan` ends with a block guarded by `if (file->size() >= 0x1A8000)` that hard-codes FF7's
`INSTR.ALL`/`INSTR.DAT` offsets `(0xe0000, 0x156000)` and the OWA collection `(0x158000, 0x196000)`, with the
comment `// Hard-coded loader for Final Fantasy 7 PSF` and a commented-out OWA half (S6). The layered FF8 image is
`0x190800` bytes (base text only; the song overlay falls inside it) — under the `0x1A8000` threshold — so the FF7
path does not run for FF8 (correct), but it also means the FF7 path is not a template for FF8. The generic path is
the one FF8 uses.

### 7.5 Multi-collection support arrived late, and PR #526 names FF8

S8 #526 ("Akao Format improvements") is explicit:

> "Adds support for creating collections that use more than one sample collection (Vagrant Story, FF8, others?) …
> a sequence may utilize a second common sample collection for which no id is provided. Final Fantasy VIII and
> Vagrant Story are examples of games that do this. … PSF sets sometimes exclude the aforementioned sample id
> association byte or the id byte of the sample collection itself. This is because removing all unread bytes is an
> optional feature of the PSF creation software, and these bytes are never actually read by the sound driver during
> playback."

and `AkaoMatcher.cpp` (S6) contains the FF8-specific special case:

> "It is possible that no instrument regions reference any articulations in the associated sample collection (FF8 106,
> for ex). In this case, the sequence still references the sample collection via 'Key-split' program changes where an
> articulation is specified rather than an instrument. Therefore, always include the associated sample collection."

This is directly relevant to the FF8 model: **the sequence's `+0x14` sample-set id (`0x1D` in Balamb Garden) is a
*hint*, and a correct reader must still union the base collections** (§6.1). It also confirms the driver has a
key-split program-change opcode (`PROGCHANGE_KEY_SPLIT_V2` in VGMTrans's 3.x sub-event map, `0xFE 0x14`, §8.3)
whose operand is an articulation id rather than an instrument — an FF8-visible behaviour to verify in our decoder.

### 7.6 Other known-limitation issues worth knowing before trusting output

- **#126** "AKAO PSF missing most instruments (but multisampled instruments present)": single-sample instruments
  dropped (reported on Chrono Cross; same class of matching bug).
- **#124** samples hard-coded to 44100 Hz in the art path (affects pitch of every rip); **#125** loop points
  unreliable; **#434** SF2 export does not carry per-region dynamic ADSR; **#300** no note velocity from AKAO
  (ValleyBell's AKAO2MID does extract it — S15); **#195** FF9 SF2 export fails; **#98** multi-instrument-set
  Vagrant Story strings missing.

None of these are FF8-specific, but all of them are reasons not to treat VGMTrans's FF8 output as ground truth for
the instrument/sample layer.

---

## 8. Version 3.1 → 3.2 evolution: the evidence we actually have

### 8.1 Geometry (S6, and consistent with S1/S13)

| | < VERSION_2 (1.0/1.1/1.2) | VERSION_2 | VERSION_3_0 / 3_1 / 3_2 |
|---|---|---|---|
| Sequence header size | `0x14` | `0x20` | **`0x40`** |
| Track bitmask offset | `0x10` | `0x10` | **`0x20`** |
| Track pointer table offset | `0x14` | `0x20` | **`0x40`** |
| Track pointer bias | +2 | +2 | **0** |
| Instrument-set pointer | not in header (`custom_instrument_addresses`) | not in header | `+0x30`, relative to itself |
| Drum-set pointer | not in header | not in header | `+0x34`, relative to itself |
| Sample-collection header | FF7: `INSTR.ALL`/`INSTR.DAT` split | `0x40` | **`0x40`** |
| Art record size | `0x40` (FF7) / `0x40` (1.1) | `0x40` | **`0x10` for 3.1/3.2**, `0x40` for 3.0 |
| Drum region record | 5 bytes (< V2), 6 bytes (V2) | 6 | **8** |
| Instrument region record | 8 | 8 | **8**, terminator = zero word |
| Tempo constant | `0x43D1` (V1_0 only), else `0x44E8` | `0x44E8` | `0x44E8` |

The 3.0→3.1 change in VGMTrans is **only** `kAkaoArtSize = (version >= VERSION_3_1) ? 0x10 : 0x40` (S6
`parseSampleInfo`) plus the `guessVersion` art-record check (`readByte(art+0x0B) != 0` ⇒ 3_0). So per public code,
**3.1's difference from 3.0 is the articulation record shrink to 0x10 bytes** — which is exactly what the FF8
fixtures show. No public source documents any other 3.1 change.

### 8.2 Sequence-level differences 3.0/3.1 → 3.2 (S6 `AkaoSeq.cpp`, `LoadEventMap`)

The 3_0/3_1 branch (`else if (version() == VERSION_3_0 || version() == VERSION_3_1)`) and the 3_2 branch build the
same map for `0xA0–0xFF` (notes `0xF0–0xFD` are "note with duration"; `0xFE` = extra opcodes; everything else
`UNIMPLEMENTED`) but differ in the **`0xFE` sub-opcode table** and in **`0xE4–0xE6`**:

| sub-op | 3.0 / 3.1 (FF8) | 3.2 (FF9 etc.) |
|---|---|---|
| `FE 00` | TEMPO | TEMPO |
| `FE 01` | TEMPO_FADE | TEMPO_FADE |
| `FE 02` / `03` | REVERB_DEPTH / _FADE | same |
| `FE 04` / `05` | DRUM_ON_V2 / DRUM_OFF | same |
| `FE 06` / `07` | UNCONDITIONAL_JUMP / CPU_CONDITIONAL_JUMP | same |
| `FE 08` / `09` | LOOP_BRANCH / LOOP_BREAK | same |
| `FE 0A` | PROGCHANGE_NO_ATTACK | same |
| `FE 0B` / `0C` / `0D` | UNIMPLEMENTED (comments say former/other-game meanings) | UNIMPLEMENTED (with per-game notes) |
| `FE 0E` / `0F` | **`FC_0E` / `FC_0F`** (unidentified) | **`PATTERN` / `END_PATTERN`** |
| `FE 10` / `11` | ALLOC_RESERVED_VOICES / FREE_RESERVED_VOICES | same |
| `FE 12` | VOLUME_FADE | same |
| `FE 13` | UNIMPLEMENTED | `FE_13_CHRONO_CROSS` |
| `FE 14` | **PROGCHANGE_KEY_SPLIT_V2** | same |
| `FE 15` / `16` | TIME_SIGNATURE / MEASURE | same |
| `FE 17` / `18` | `FC_17` / `FC_18` | same (comments: "omitted since Chrono Cross") |
| `FE 19` | EXPRESSION_FADE_PER_NOTE | same |
| `FE 1A` / `1B` / `1C` | `FE_1A` / `FE_1B` / `FE_1C` ("omitted since SaGa Frontier 2") | same |
| `FE 1D` / `1E` | USE_RESERVED_VOICES / USE_NO_RESERVED_VOICES | same |

and at the top level, `0xE0` is `EVENT_E0` in both, but `0xE1`/`0xE2` are `UNIMPLEMENTED` in 3.0/3.1 and are
`EVENT_E1`/`EVENT_E2` in 3.2, and **`0xE4`/`0xE5`/`0xE6` are `UNIMPLEMENTED` in 3.0/3.1 but
`VIBRATO_RATE_FADE` / `TREMOLO_RATE_FADE` / `PAN_LFO_RATE_FADE` in 3.2**. (S6, verbatim map entries.)

This is the concrete, code-level content of the "slight breaking changes on opcode mapping" comment on 3.2 (S6
`AkaoFormatVersion.h`). It also **bounds our risk**: FF8's `0xF0–0xFD` note-with-duration encoding, `0xFE`-space
shape, `0xA0–0xEF` layout, loop/jump/pattern family and voice-allocation family are all inherited from the same
skeleton as FF7 with the `0xFE` prefix; the parts that changed at 3.2 are small and enumerable — which is good news
for an FF8 decoder.

### 8.3 What changed at 3.1 — the honest sum

Documented externally:
1. Sample-attribute ("articulation") record layout: 0x40 → **0x10** bytes (S6 code; FF8 fixtures agree [M]).
2. Header size already 0x40 at 3.0, unchanged at 3.1 (S6).
3. Nothing else is documented. No public statement distinguishes 3.1's *sequence* bytes from 3.0's.

Not documented anywhere: whether FF8's *sequence* adds/removes events relative to 3.0 (Another Mind) or 3.2, the
meaning of `FC_0E`/`FC_0F`/`FC_17`/`FC_18`, the reserved-voice semantics ("Possible having different implementation
before Chocobo Racing" — S6's own note on `FE 10/11/1D/1E`), and the meaning of the `E0`–`E2` events.

---

## 9. Carries over from FF7 / differs in FF8 / unverified

The table the team asked for. "Carries over" means *external evidence supports reuse*; "differs" means external
evidence contradicts reuse; "unverified" means nobody has documented it and we must measure.

| Area | Carries over from FF7 | Differs in FF8 | Unverified / must measure |
|---|---|---|---|
| Container | PSF1 = PS-X EXE; `_lib` chain; lib PC/SP used; overlay at text start (S9) | FF8's psflib is the **full 1.6 MB game text**; overlay is 0x70800 at `0x80100000` [M] | How the stock C-runtime entry reaches `AkaoPostMessage(0x10)` (§6.2) |
| Driver identity | AKAO is Square's own; driver generation split early/late is real (S13, S6, S1) | FF8 is **late** (type 2): mask `0x20`, no pointer bias, `FE 00/15/16` (S13 + [M]) | Whether FF8's driver is *literally* FF7's code extended vs. a rewrite with the same layout |
| Player state | `AkaoPlayer` layout incl. `tempo` Q16 at `+0x18`, `beats_per_measure/beat/ticks_per_beat/tick/measure` at `0x56/58/5a/5c/5e` (S2) | — | Confirmed only indirectly: PSF-SPU-Player's FF7-shaped counter heuristic finds the same block on FF8 (S13 §5.5) |
| Tempo | `E8`+u16 and `E9` slide exist in FF7 (S1) | FF8 uses `FE 00` (+`FE 01` fade); **BPM = tempo/218.4533**, not FF7's 214.9982 (S6, S13) | Exact tick/CPU-clock relationship in FF8 (should be same RCnt2 tick) |
| Meter/measure | `FD`/`FE` (S1) | `FE 15`/`FE 16` (S13, S6) | Operand widths of `FE 15` (S13 reads a u16 then a overlapping u16 — suspicious; S6 doesn't give widths) |
| Notes/timing | keyed off 2 ticks before next note; `A2` overwrite; `DC` fix length; `0`⇒256/257 rules (S1) | note-with-duration opcodes `0xF0–0xFD` exist only ≥3.0 (S6) | FF8's exact note-length table (`DELTA_TIME_TABLE[11]` in FF7 at `0x80049C28`) — locate FF8's copy |
| Loops/jumps | `C8/C9/CA`, `EE/EF`, `F0/F1`, 4-deep nesting (S1, S2) | 3.x adds `FE 08/09` LOOP_BRANCH/BREAK and `FE 06/07` jumps; `FE 0E/0F` are FC_0E/FC_0F in 3.1 but PATTERN/END_PATTERN in 3.2 (S6) | FF8's use of `FE 0E/0F` (probably pattern) |
| Program change | `A1`, `F2` no-attack (S1) | 3.x `FE 0A` no-attack, `FE 14` key-split-by-articulation (S6) — the latter is the FF8 matching special case (S8) | FF8's operand encoding for `FE 14` |
| Instrument/bank | 8-byte region records, art→sample+ADSR indirection (S6) | Art records are **0x10** not 0x40; **region ADSR bytes are OR-merged into the art's PSX ADSR** (driver at `0x8001B4F4`/`0x8001B820`, agreeing with S6) | Whether decay rate/sustain level from the art are ever overridden (per driver masks: no); drum-region art-id→key mapping details |
| Pitch/tuning | `art+8` is a **rate multiplier**, `art+0xA` unity key (S6 maths; S1's 0xD8 "not cents") | FF8 route at `0x8001B690` + pitch table `0x800517F4` | Exact interpolation of the multiplier into the note pitch; whether the 12-word base-pitch table of FF7 exists in FF8 |
| ADSR | ADSR1/ADSR2 are standard PSX voice regs (S2 `AkaoSpuVoiceAttr`, S5) | region bytes fill AR/SR/SM/RR; art supplies DR/SL and defaults (driver + S6) | Whether `0xB0`-style opcodes modify the same fields at runtime (yes in FF7; check FF8) |
| Volume/pan | FF7 uses two 256-entry tables + `A3` master factor (S5, S2) | — | Whether FF8 uses the same tables; locate equivalents and compare (cheap, high-value test) |
| LFO | 16 signed wave tables; depth bit7 range switch ~±50 vs ~±700 cents (S1, S5) | — | Whether FF8's LFO tables are byte-identical; FF8's per-driver depth scaling |
| Voice allocation | FF7 keeps 5 voice bitsets and overlay/alternate/noise/reverb/pitch-LFO bitsets (S2) | FF8 keeps the same player layout (§5.5) | **FF8's actual priority/stealing algorithm — undocumented everywhere** |
| Sequence version | FF7 = VERSION_1_0 (S6 taxonomy) | FF8 = VERSION_3_1 by taxonomy; VGMTrans cannot detect it and uses the 3_2 map (§7) | FF8's real opcode list; the `FC_*` and `E0–E2` meanings |
| Sample collections | 0x40 header, art array then sample data (S3, S6) | FF8 has **three** collections (256+32+per-song 64 arts) with overlapping art ids; sample data begins immediately after the art table, **not** at a 0x800 boundary [M] | Which collection wins for each art id at runtime; the `+0x14` hint's true role |
| PC port | — | PC FF8 is DLS/`.sgt`/OGG, not AKAO (S17, S18) | Nothing needed; recorded to prevent confusion |

---

## 10. What the team must measure itself (not available externally)

1. **FF8's opcode table.** No public source. Derive from `VOICE_OPCODES`-equivalent tables in the FF8 image
   (FF7's equivalents are at `0x80049948`/`0x80049AA8` per S2 — find FF8's), then confirm each handler by trace.
2. **FF8's voice-priority/stealing algorithm.** Undocumented; FF7's bitsets (S2) are the model, not the answer.
3. **The `FC_0E/FC_0F/FC_17/FC_18`, `E0/E1/E2`, `FE 0B/0C/0D` semantics** — VGMTrans itself has them as
   `UNIMPLEMENTED` (S6); the only way is the FF8 driver plus the PSF oracle.
4. **FF8's LFO tables and volume/pan tables** — compare against the FF7 dumps in S5; a byte comparison is cheap and
   decides reuse for a whole feature area.
5. **How playback starts** (§6.2): trace the psflib entry to the driver's `0x10` message.
6. **The exact ADSR merge masks** — already measured by the Lead (`0x80FF`, `0x201F`, sustain mode 3/5/7 →
   `0x4000/0x8000/0xC000`); re-derive independently before encoding them into the plan.
7. **Tempo**: confirm `BPM = tempo/218.453333333` against the PSF oracle on a few FF8 songs (the reference player
   reports its own BPM from the same state, so a mismatch is visible immediately).

---

## 11. Local artifacts saved this round

Under `scratch/ff8/web/` (not fixtures, safe to commit as research notes if desired):

`vgmtrans_AkaoSeq.cpp`, `vgmtrans_AkaoSeq.h`, `vgmtrans_AkaoInstr.cpp`, `vgmtrans_AkaoInstr_old.cpp` (2021 commit,
predicate-identical), `vgmtrans_AkaoInstr.h`, `vgmtrans_AkaoScanner_old.cpp`, `vgmtrans_AkaoFormat.cpp`,
`vgmtrans_AkaoFormat.h`, `vgmtrans_AkaoMatcher.cpp`, `vgmtrans_PSFFile.cpp`, `vgmtrans_PSFLoader.h`,
`vgmtrans_tree.json`, `openviii_Music.cs`, `openviii_Sound.cs`, `openviii_Entry.cs`, `openviii_MusicService.cs`,
`openviii_tree.json`, `valleybell_AKAO2MID.bas`, `psfspu_provider_strings.txt`,
`ff7flatwiki_tree.json`, `runa_tree.json`, `audacious_psf_dir.json`.

Key facts re-verified from the local read-only checkout `C:\AI_Work\PSF-SPU-Player` (never modified):
`source/src/providers/psf2_provider_audacious.cc` = the AKAO monitor (lines 560–936);
`source/app/psf2_spu2_player.c` (lines 8612–8634) = the tempo divisor; `source/include/psf2_provider_imported.h` =
the state struct.

---

## 12. Trust summary — what to cite where

- **Cite as authoritative**: PSF v1.4 spec (S9) for container/layering/PC rules; FF7 wiki Code_Map (S2) and
  opcode table (S1) for the FF7 model; VGMTrans source (S6) for *what a public implementation assumes* (not for
  truth about FF8); the FF8 driver's own code for FF8 semantics.
- **Cite as corroboration**: PSF-SPU-Player's AKAO monitor (S13) for early/late detection and the player-state
  layout; the tempo constants agree three ways (S1, S6, S13).
- **Cite only as evidence of what exists, not as truth**: VGMTrans issue/PR commentary (S8), FF8 community tooling
  (S17/S19/S21), FF8 wiki media page (S16).
- **Do not cite as FF8 documentation**: anything labelled `Final Fantasy VIII` in VGMTrans's version table without
  also saying it is VGMTrans's taxonomy (docs/02 §2.12 already establishes this; repeat it in any user-facing plan).
- **Everything FF8-specific that appears here without an external URL is ours** and is tagged [M] or [UNVERIFIED].
  It should be treated as a hypothesis to re-measure, not a fact to build on.

---

## 13. Verification pass — 2026-10-17 (network restored)

Purpose: (a) re-check every citation in §2 against the live source and re-find the quoted text; (b) resolve, or
narrow, the one measurement conflict left open by docs/63 §63.8.2 and docs/65 U-23 (tick calibration 240 vs
250 Hz). Research only — no product code touched, nothing committed.

Caveat on method: the checks below are URL-level plus verbatim-string checks against today's live pages. They
confirm that the sources resolve and still say what §3–§11 quote them as saying; they cannot detect a silent
content edit made at some unarchived revision. Where a page is bot-blocked, the alternative route used is named.

### 13.1 Citation re-check — results

All 23 URLs in §2 were re-fetched on 2026-10-17. **21 resolve and all quoted facts are still present; 1 source is
unavailable and 2 need a different access route.** No quoted fact in §3–§11 had to be corrected.

| Source | 2026-10-17 access | Quoted string re-found |
|---|---|---|
| S1 AKAO sequence (flat-wiki) | 200 | yes — `214.998204` |
| S2 Code_Map (flat-wiki) | 200 | yes — `_AkaoTimerCallback` |
| S3 INSTRx.ALL / INSTRx.DAT | page HTML **403** (Cloudflare); **MediaWiki API 200** | yes — API returns the same wikitext |
| S4 AKAO frames / FFRTT | fandom page 403 to bots (API 200); `wiki.ffrtt.ru` 200 | yes |
| S5 opcode pages 0xa8aa / 0xb4b5 / 0xfd | 200 / 200 / 200 | yes |
| S6 VGMTrans Akao sources (`master`) | 200 | yes — `Final Fantasy 8`, `kAkaoArtSize`, `simply a guess`, `FF8 106` |
| S7 VGMTrans PSF loader | 200 | yes |
| S8 VGMTrans PR #526 / issues #126 #124 #125 #98 #434 #300 | 200 | yes — PR #526 body contains "Final Fantasy VIII" |
| S9 PSF spec v1.4 (raw text) | 200 | yes — `initial PC/SP from the _lib EXE` |
| S10 `psflib`, S11 `psfpoint` | 200 | yes (repos live) |
| S12 PSF-SPU-Player repo | 200 | yes |
| S13 player/provider sources (raw) | 200 | yes — `PSF1_MUSIC_DRIVER_AKAO_LATE`, `PSF1_MUSIC_DRIVER_AKAO_LATE = 2`, `214.998204082` |
| S14 Audacious psf tree | 200 | yes |
| S15 ValleyBell `AKAO2MID.bas` | 200 | yes — `AKAO` |
| S16 FF8/PlaystationMedia | page 403 to bots; **API 200** | yes — `AKAO files (music)` |
| S17 OpenVIII `Music.cs` | 200 | yes — `.sgt` |
| S18 musical-artifacts FF8 soundfont | **403 direct and via the reader bridge — UNAVAILABLE** | **no**; §6.5/§6.7's `ff8.dls` claim is now snippet-only and must be re-checked before use (trust downgraded in §2) |
| S19 Qhimm "FF7/FF8 Midi audio" | 403 to a plain HTTP client; **fetched successfully through the reader bridge**, content unchanged | yes (anecdote only) |
| S20 Qhimm "[FF8] Engine reverse engineering" | 200 | yes |
| S21 r/FinalFantasy sound-chip thread | 200 | yes |

New sources added by this pass (numbering continues from S22):

| # | Source | URL | Covers | Trust |
|---|---|---|---|---|
| S23 | psx-spx — Timers | <https://psx-spx.consoledev.net/timers/> (raw: <https://raw.githubusercontent.com/psx-spx/psx-spx.github.io/stable/docs/timers.md>) | PS1 root counters: register map, MODE bits, timer-2 prescaler | High — hardware reference maintained by the community |
| S24 | psx-spx — Kernel (BIOS) | <https://psx-spx.consoledev.net/kernelbios/> (raw: <https://raw.githubusercontent.com/psx-spx/psx-spx.github.io/stable/docs/kernelbios.md>) | BIOS B(02h) `init_timer`, kernel event classes/specs/modes, `ChangeClearRCnt` | High |

Quotes used below:

> S23: "timer 2, mapped at `0x1f801120` and always running from the system clock, but with an optional prescaler to
> divide it by 8." — and the MODE bit table: "9 PSCL (Timer 2) Prescaler (0=Divide by 1, 1=Divide by 8)".

> S24, event classes: "F2000002h Root counter 2 (one-eighth of system clock) (hardware timer)"; event specs:
> "0002h interrupted"; event modes: "1000h Execute callback function, and stay busy (do NOT mark event as ready)".

> S24, B(02h) `init_timer(t,reload,flags)`: "When t=0..2, resets the old timer mode by setting
> [1F801104h+t*16]=0000h, applies the reload value by [1F801108h+t*16]=reload, computes the new mode:
> if flags.bit4=0 then mode=0048h else mode=0049h / if flags.bit0=0 then mode=mode OR 100h / if flags.bit12=1 then
> mode=mode OR 10h — and applies it by setting [1F801104h+t*16]=mode."

### 13.2 U-23 — the 240-vs-250 question: the hardware-timer half is CLOSED at 240.000 Hz

U-23 as it stood (docs/65 §9.2 and Appendix C; docs/63 §63.8.2): 908 Choir Chant's adjacent 192-tick notes are
2.71 s apart in the reference player's trace (70.85 ticks/s) while the `tempo = 18569` 240-model predicts 2.8235 s
(68.0 ticks/s) — a +4.17 % discrepancy, exactly 25/24, with two candidates: (1) the driver's tick clock is ~250 Hz;
(2) the reference player's scheduling is fast.

**Finding 1 [M] — the driver programs a 240.000 Hz timer, from the FF8 image itself.** In the psflib base text:

| VMA | What it does |
|---|---|
| `0x80014C98`–`0x80014CA8` | `SetRCnt(RCntCNT2, 17640, RCntMdINTR)`: `lui $a0,0xF200; ori $a0,$a0,2` = spec **`0xF2000002`**; `addiu $a1,$zero,0x44E8` = reload **17640**; `addiu $a2,$zero,0x1000` = flags; `jal 0x800473C4` |
| `0x80014CB4` | `StartRCnt(RCntCNT2)` (`jal 0x80047498`) |
| `0x80014CD0`–`0x80014CEC` | `OpenEvent(0xF2000002, 2, 0x1000, 0x8001AD60)` (`jal 0x80047204`, handler in `a3`), then `EnableEvent` (`jal 0x80047244`); the returned event id is kept at `0x8005169C` |
| `0x800473C4` | the SDK `SetRCnt` wrapper. It loads the root-counter base pointer from `0x8005E960` = **`0x1F801100`** and the interrupt-control base from `0x8005E95C` = **`0x1F801070`** (both verified in the image data), then does exactly what S24's B(02h) describes: `[base+n*16+4]=0` (MODE reset), `[base+n*16+8]=17640` (TARGET), then writes the new MODE. For timer 2 it builds **0x248** = REPT(0x40) \| ZRET(0x08) \| **PSCL = /8 (0x200)**, and because flags bit12 (`RCntMdINTR`) is set it ORs 0x10 (CMP IRQ) → **hardware MODE = 0x0258** |
| `0x8001AD60` | the timer event handler: `GetRCnt(0xF2000002)` on entry (`jal 0x80047460`; the wrapper reads COUNT at **`0x1F801120`**), the tick work, then a second `GetRCnt` at `0x8001B160`, `delta = now − entry`, and **`addiu $t0,$t0,0x44E8` at `0x8001B180`** — the wrap correction using the same 17640 as the period |

That is the complete timer setup: reload 17640, prescaler /8, target-edge interrupt, repeated, event class
`F2000002` ("Root counter 2") — and the handler measures elapsed time in RCnt2 counts with a 17640 wrap.

**Finding 2 — the arithmetic.** PSX system clock 33,868,800 Hz (S23 timer 2 = system clock, PSCL=/8):
33,868,800 / 8 = **4,233,600 Hz**; 4,233,600 / 17,640 = **240.000 Hz exactly**. The sequencer time base is that
count rate, so `tickRate = 240 × tempo / 65536` (= `tempo / 273.0667` ticks/s) and
`BPM = tickRate × 60/48 = tempo × 300/65536 = tempo / 218.4533333`.

**Finding 3 — three independent descriptions of the same clock agree.** S24's B(02h) mode formula is exactly the
construction in the FF8 wrapper (0x48/0x49, then 0x100, then 0x10; timer 2 adds the 0x200 prescaler); S24's event
class table calls `F2000002h` "Root counter 2 (one-eighth of system clock)"; and S13's emulation code (below) uses
the same /8 divisor.

**Finding 4 — the reference player's own counter model is also 240.000 Hz for this configuration.** S13,
`psx_hw.cc` `psx_hw_runcounters()`: `root_cnts[i].count += (768/8) * psx_counter_scale;` when
`mode & RC_DIV8` (0x200) — i.e. +96 counts per 44,100 Hz slice; 96 × 44,100 = 4,233,600, the same clock.

**Finding 5 — 250 Hz is not representable by this counter with a 16-bit target.** 4,233,600 / 250 = 16,934.4
(non-integer; /1 clock would need 135,475.2 > 0xFFFF). The nearest programmable values are 16,934 (250.006 Hz) and
16,935 (249.985 Hz); neither is present anywhere in the driver — the base text has exactly two `0x44E8` constants
(the `SetRCnt` reload at `0x80014CA0` and the wrap correction at `0x8001B180`) and no timer setup around 0x4226.

**Verdict (model question): CLOSED — the driver's tick clock is 240.000 Hz, not ~250 Hz.** Keep
`BPM = tempo/218.4533333` and `tickRate = tempo × 240/65536` in the replayer, and cite S23/S24 next to the driver
addresses. The "250 Hz driver clock" hypothesis can be struck from docs/63 §63.8.2 and docs/65 U-23.

### 13.3 What external evidence does *not* settle: where the +4.17 % lives

If the timer is exactly 240 Hz and the driver adds `tempo` to a 16-bit accumulator once per interrupt, 908's
192-tick notes must be 2.8235 s, and the trace says 2.71 s. So the discrepancy must live either in the driver's
*tick conversion* (below the timer) or in the reference player's timebase. I read the complete timing path of the
reference player to look for a 25/24 (4.166 %) factor. It contains none:

- `psf2_provider_audacious.cc`, main render loop (~2810–2845): **one** `audacious_run_cpu_for_output_sample(core)`
  and **one** `SPUasync(384, audacious_audio_update)` per output sample.
- `audacious_run_cpu_for_output_sample` (~2644–2690): `tempo_accumulator += tempo_percent; while (accumulator >= 100)
  { psx_hw_slice(); … }`, with `g_tempo_percent = 100` by default (line 145) and the trace tool never overriding it
  → exactly one `psx_hw_slice()` per output sample.
- `psx_hw.cc:946` `psx_hw_slice()`: `psx_hw_runcounters(); if (!WAI) mips_execute(768/CLOCK_DIV);`.
- `psx_hw.cc:2023` `psx_hw_runcounters()`: RCnt2 gets `(768/8)=96` counts per slice on the PSCL path, compares
  against target, `psx_irq_set(1 << (4+2))` = IRQ6, `count %= target` because ZRET is set.
- `psx_hw.cc:204`: `#define CLOCK_DIV (8) // 33 MHz / this = what we run the R3000 at to keep the CPU usage not
  insane` — **the CPU is emulated 8× slow; the counters are not.** This is the only non-real-time ratio in the path,
  and it changes CPU time per emulated second, not the counter rate.
- `psx_hw.cc:1210–1285`: the HLE IRQ handler delivers the emulated-kernel counter event
  (`CounterEvent[i][1].fhandler`) when `irq_data & (1 << (i+4))`, and clears the IRQ afterwards.
- `peops/spu.cc` `SPUasync`: `ttemp += cycles; dosampies = ttemp/384;` — called with 384, it yields exactly one
  audio frame per call, so audio frames and slices stay 1:1.
- `psf_spu_trace.c`: renders in `kFramesPerBlock = 4096` blocks at `TRACE_SAMPLE_RATE 44100` and records
  `sample_pos`; no tempo/refresh override anywhere.

So the public timing path is exact 1:1 between slices, counter counts and audio samples, and has no 25/24 factor.
That rules out the two explanations that would have been easiest: a fast counter step, or an audio-vs-emulation
ratio. What remains, in order of plausibility:

1. **The driver's tick conversion itself (new, and directly testable).** The 240.000 Hz figure is the *interrupt*
   rate; the trace measures *musical ticks*. If the driver's accumulator applies a 25/24 factor to `tempo` (or
   divides the period by 25/24), the music is genuinely 4.17 % faster than `tempo/218.4533` while the timer stays
   at 240 Hz. The discriminating number: measured counts per tick = 4,233,600 / 70.85 = **59,754.5**; the
   240-model predicts 17,640 × 65,536 / 18,569 = **62,259.3**; the ratio is exactly 25/24. If the driver's counter
   shows ~59,754 counts/tick the factor is in the driver's conversion; if it shows ~62,259 the trace's time base is
   compressed. Both measurement points are known (`0x8001AD60` handler, tick accumulator around `0x8001B160`).
2. **Event-delivery jitter vs the driver's RCnt delta arithmetic** (`0x8001B160`–`0x8001B188`). A missed IRQ at a
   counter wrap makes the driver add 0x44E8 and *lose* time (slower), so this bias is the wrong direction to explain
   a fast oracle. [UNVERIFIED]
3. **Trace-side instrumented timebase**: the render loop sets the logger position to `render_start_sample +
   iterations` while `core->sample_pos` advances by delivered audio frames; these coincide only if every
   `SPUasync(384, …)` yields exactly one frame (the SPU code implies it does). Worth one line of instrumentation in
   the calibration gate. [UNVERIFIED]

**Verdict (U-23 itself): not closed by external evidence, but split into a closed half and an open half.**
Closed: the driver/timer clock is 240.000 Hz; the 250 Hz clock hypothesis is refuted. Open: whether the +4.17 %
is the driver's own tempo conversion (25/24) or the oracle's timebase. The replayer should keep the 240 model for
display/authoring (it matches the file intent and the `length` tags), and treat absolute agreement with the
reference player as an open cross-check. This is a sharpening of docs/63's two-candidate list, not a retraction.

### 13.4 PSF `length` tag provenance — [UNVERIFIED], and why it matters to the argument

- `FF8PSF/info.txt` says only: `"Final Fantasy 8" PSF set - ripped by Neill Corlett, minipsf repack by CathSith2`.
  It does not say how `length`/`fade` were determined — every value in the set is a whole number of seconds.
- No public documentation of the method was found. The PSF spec (S9) defines *what* `length`/`fade` mean but not
  how a ripper should measure them; the Wikipedia PSF article (<https://en.wikipedia.org/wiki/Portable_Sound_Format>)
  establishes only that Neill Corlett wrote the format and wrote Highly Experimental, the reference player.
- Therefore the census's 0.19 % median tag agreement with the 240 model is **corroboration, not proof**: if the
  lengths were computed from tick counts with a 240-family law, or measured in a 240-consistent player, they are not
  independent of the model. What the tags *do* establish is negative evidence: the FF8 PSF set was not authored on a
  250-based clock, or every tag would be ~4 % shorter than it is.
- For a true hardware reference, a real console or a second, independently written emulator with real RCnt timing is
  needed; the tags and the reference player cannot settle the last 4 % between them.

### 13.5 Resulting instructions for the plan (record only — nothing in docs/65 was edited here)

1. Keep the 240 model for decode/display/authoring: `BPM = tempo/218.4533333`, `tickRate = tempo*240/65536`; cite
   S23/S24 plus the FF8 driver addresses (`0x80014CA0` SetRCnt, `0x800473C4` mode builder, `0x8001AD60` handler,
   `0x8001B180` wrap) wherever the timer is described.
2. Re-word U-23 in docs/65 §9.2: the hardware timer is closed at 240.000 Hz; the open item is the 25/24 between the
   driver's tick conversion and the reference player's timebase. Resolver: in the Phase-0 gate, log RCnt2 COUNT
   (`0x1F801120`) and the driver's tick counter against `sample_pos`, and read counts/tick — ~59,754 means the
   driver has the 25/24 factor, ~62,259 means the trace time base is compressed.
3. Do not import the reference player's absolute rate into the replayer; use it for relative checks only
   (voice activity, opcode effects, loop structure) until the gate passes.
4. If a 250-family calibration constant is ever proposed, it has no external, hardware or driver-side support
   (§13.2 finding 5) — reject it unless the Phase-0 measurement above demands it.

