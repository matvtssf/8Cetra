# SNES AKAO V1 (Final Fantasy IV / Final Fantasy II) Reverse Engineering & Roadmap

**Status: research complete; FF4 (AKAO SNES V1) input and SPC output shipped** — see docs/24 (reference),
docs/87 (SPC output) and docs/90 (convert/sample manifest). The round this document opened is closed.
**Target Systems:** Final Fantasy IV (SFC 1.0/1.1), Final Fantasy II (SNES 1.0/1.1), extensible to FF5 (AKAO V3) and FF6 (AKAO V4).

---

## 1. Architectural Strategy: ROM-First Input

An SPC file captures a snapshot of the SNES SPC700’s 64 KiB Audio RAM (ARAM) for a single song or scene. In FF4, the sound driver dynamically loads only the subset of instrument samples needed for the current piece (e.g. Song 00 *The Prelude* only loads sample ID 1; Song 01 *Red Wings* loads IDs `[1, 6, 11, 16, 10, 7]`). The remaining sample table entries in SPC memory are zeroed or point to `0xFFFF`.

In contrast, the uncompressed ROM stores:
1. The **complete global instrument sample bank** (all 22 instruments, loop points, and frequency multipliers).
2. The **song script pointer table** and **sample manifest table** for all ~70 sequence routines.
3. The **driver binary** and **resident sound effect/percussion bank**.

Therefore, the input driver accepts ROM inputs (`.sfc` / `.smc`) to guarantee access to the full instrument catalog and song database.

---

## 2. ROM Layout & Structures (FF4 Japan & FF2 USA)

Both `Final Fantasy IV (Japan).sfc` and `Final Fantasy II (USA).sfc` (1,048,576 bytes, unheadered LoROM) share the identical audio data layout in **Bank $04**:

### 2.1 Sound Base Address (`SoundData`)
- SNES Address: `$04:C000` $\rightarrow$ **ROM Offset: `0x024000`**

### 2.2 Table Pointers (at ROM `0x024000`)
| Offset | Field | Description | Target ROM Offset |
|---|---|---|---|
| `0x024000` | `SongScriptPtrsOffset` | 24-bit pointer to Song Script Table | `0x03721D` (70 song script pointers) |
| `0x024003` | `BRRSamplePtrsOffset` | 24-bit pointer to BRR Sample Pointer Table | `0x024942` (22 BRR sample pointers) |
| `0x024006` | `SongSamplesOffset` | 24-bit pointer to Song Sample Manifest | `0x02400F` (32 bytes per song) |
| `0x024009` | `SampleLoopStartOffset` | 24-bit pointer to Sample Loop Start Table | `0x0248CF` (16-bit loop offset per sample) |
| `0x02400C` | `SampleFreqMultOffset` | 24-bit pointer to Sample Tuning / Freq Mult | `0x02492B` (1 byte per sample) |

### 2.3 Global Instrument Bank (22 Instruments)
Each sample entry in the pointer table at `0x024942` points to a 2-byte length header followed by raw SNES BRR blocks (9 bytes per block):

| ID | ROM Offset | Length (bytes) | Blocks | Loop Point | Freq Mult | Audition / Suggested Instrument |
|---|---|---|---|---|---|---|
| 01 | `0x02498C` | 6,048 | 672 | 0 | `0x00` | Harp Arpeggio (*The Prelude*) |
| 02 | `0x02612E` | 270 | 30 | 0 | `0x01` | Snare / Hit |
| 03 | `0x02623E` | 774 | 86 | 0 | `0xE3` | Bass Drum |
| 04 | `0x026546` | 9,009 | 1001 | 27 | `0xE3` | Strings / Ensemble |
| 05 | `0x028879` | 2,880 | 320 | 0 | `0x02` | Timpani |
| 06 | `0x0293BB` | 432 | 48 | 252 | `0x01` | Brass / Trumpet Lead |
| 07 | `0x02956D` | 387 | 43 | 0 | `0xE3` | Cymbal / Crash |
| 08 | `0x0296F2` | 7,884 | 876 | 702 | `0xE3` | Organ / Sustained Pad |
| 09 | `0x02B5C0` | 1,512 | 168 | 0 | `0x02` | Flute / Woodwind |
| 10 | `0x02BBAA` | 9,009 | 1001 | 0 | `0xFF` | Choir / Voice Aah |
| 11 | `0x02DEDD` | 5,364 | 596 | 0 | `0x01` | Pizzicato Strings |
| 12 | `0x02F3D3` | 3,942 | 438 | 27 | `0x02` | Horn / French Horn |
| 13 | `0x03033B` | 1,359 | 151 | 0 | `0x00` | Oboe |
| 14 | `0x03088C` | 4,788 | 532 | 396 | `0x00` | Acoustic Guitar / Pluck |
| 15 | `0x031B42` | 4,788 | 532 | 0 | `0x00` | Acoustic Bass |
| 16 | `0x032DF8` | 4,869 | 541 | 369 | `0x00` | Clarinet |
| 17 | `0x0340FF` | 1,971 | 219 | 0 | `0x00` | Tubular Bell / Chime |
| 18 | `0x0348B4` | 2,259 | 251 | 0 | `0x00` | Slap Bass |
| 19 | `0x035189` | 1,134 | 126 | 0 | `0x00` | Synth Lead / Square |
| 20 | `0x0355F9` | 1,863 | 207 | 1350 | `0x00` | Harpsichord |
| 21 | `0x035D42` | 3,942 | 438 | 0 | `0x00` | Tambourine / Shaker |
| 22 | `0x036CAA` | 1,395 | 155 | 0 | `0x00` | Castanet / Percussion |

### 2.4 Resident Boot Percussion & Sound Effect Samples
Resident samples are uploaded during boot initialization (ROM `0x021854`, DIR table size 32 bytes):
- DIR Table: ROM `0x021858` $\rightarrow$ SPC ARAM `0x1E00`
- Sample 00..06: Resident SFX & drum kit components (ARAM `0xCA70` and `0xB300`).

### 2.5 FF4 S-DSP Envelope Architecture: ADSR $\rightarrow$ GAIN Release Switching

Disassembly of the SPC700 driver binary (`ROM 0x020687` $\rightarrow$ ARAM `0x0800`) confirms the exact envelope behavior observed: **FF4 does not use the standard SNES ADSR release curve**. Instead, it keys on in full-sustain ADSR mode and dynamically switches to **GAIN exponential decay** upon release.

#### 1. Note On Initiation (ARAM `0x0C56`–`0x0C6F`)
When a note is triggered, the driver sets up the S-DSP voice registers:
```asm
0x0C56: mov y, a         ; Y = voice DSP register base ($04 + voice*0x10 = SRCN)
0x0C57: mov a, $02C1+x   ; Load sample ID
0x0C5A: call $10E9       ; Write DSP SRCN ($x4)
0x0C5D: inc y            ; Y = $x5 (ADSR1)
0x0C5E: mov a, #$FF      ; Attack Rate = 15 (0 ms instantaneous attack), Decay Rate = 7, ADSR_ON = 1
0x0C60: call $10E9       ; Write DSP ADSR1 ($x5) = 0xFF
0x0C63: inc y            ; Y = $x6 (ADSR2)
0x0C64: mov a, #$E0      ; Sustain Level = 7 (100% full volume), Sustain Rate = 0 (infinite sustain)
0x0C66: call $10E9       ; Write DSP ADSR2 ($x6) = 0xE0
0x0C69: inc y            ; Y = $x7 (GAIN)
0x0C6A: mov a, $02E1+x   ; Load initial GAIN value
0x0C6D: jmp $10E9        ; Write DSP GAIN ($x7)
```
- At ARAM `0x08A6`: Driver writes DSP `0x4C` (KON).
- Because `ADSR1` bit 7 is set (`0xFF`), the hardware plays the note using ADSR with instant attack and infinite 100% sustain level.

#### 2. Note Release & Fade-Out (ARAM `0x0925`–`0x0936` and `0x11F7`–`0x1201`)
When the note duration ends and enters release:
```asm
0x0925: mov a, x         ; Voice channel index
0x0926: xcn a            ; Shift to high nybble
0x0927: lsr a            ; Compute DSP voice offset ($x0)
0x0929: or a, #$07       ; Point to DSP GAIN register ($x7)
0x092A: mov y, a         ; Y = $x7
0x092B: mov a, #$B1      ; Mode = %101 (Exponential Decrease), Rate = 17 (or opcode 0xDD value)
0x092D: call $10E9       ; Write DSP GAIN ($x7) = 0xB1
0x0930: dec y            ; Y = $x6 (ADSR2)
0x0931: dec y            ; Y = $x5 (ADSR1)
0x0932: mov a, #$00      ; ADSR_ON = 0 (disable ADSR!)
0x0934: call $10E9       ; Write DSP ADSR1 ($x5) = 0x00
```
- Writing `0x00` to `ADSR1` clears bit 7, immediately disengaging hardware ADSR and switching the voice into **GAIN mode**.
- Because GAIN was just primed with `%101xxxxx` (exponential decrease), the voice volume smoothly and exponentially decays to silence.
- Once decay finishes or a new note is assigned, DSP `0x5C` (KOFF) cleans up the voice.

#### 3. Implications for FF7 Conversion & Dynamics
- **Why Hardware ADSR Attack Fails for FF4 Swells:**
  In hardware ADSR (both SNES S-DSP and PS1 SPU), the attack curve is triggered solely at Key-On and always starts at amplitude 0. In FF4, notes frequently begin at an existing non-zero level and swell upward, or execute gradual dynamic swells mid-phrase. Attempting to synthesize these dynamics into the SPU sample's ADSR attack would force notes to re-zero and clip.
- **Converting Swells to FF7 Expression Fades (`0xA9`):**
  FF7 AKAO possesses `0xA9 ExpressionFade (length_ticks, target_expression)`, which ramps track expression smoothly across ringing voices from *any* current level. During conversion:
  1. The instrument's SPU ADSR envelope stays clean: instantaneous attack (`Rate=0, Mode=Linear`), maximum sustain level (`SL=15`), infinite sustain (`SR=0`), and exponential release from opcode `0xDD` / `$B1`.
  2. Note fade-ins and GAIN envelope swells (`0xDC` / `0xF2`) are converted into FF7 **Expression Fades (`0xA9`)**, scaling the sounding voice smoothly in real time without forcing re-attack. This renders natively in 8Cetra's Expression & Volume lanes.

---

## 3. Toolchain & Harness Integration

1. **Mesen 2 MCP (`http://127.0.0.1:12345`)**:
   - Location: `F:\InfinityTester\SNES Version\mesen-mcp` (trusted headless build: `bin\win-x64\Release\Mesen.exe`; `DOTNET_ROOT` = `F:\InfinityTester\SNES Version\.dotnet`) & `C:\BPS_Engine\harness\mesen_mcp.py` (a different rig; the current one is `F:\InfinityTester`).
   - Protocol: JSON over TCP.
   - Methods: `load_rom`, `step_frame`, `read_memory` (types: `SpcRam`=21, `SpcDspRegisters`=23).
   - Telemetry: Read APU ports `$2140-$2143` and DSP registers during game playback to verify driver timing, KON/KOFF, and volume envelopes.

2. **PSF SPU MCP App (`C:\AI_Work\PSF-SPU-Player`)**:
   - Location: `C:\AI_Work\PSF-SPU-Player\tools\mcp_server.py`.
   - Engine: Headless `psf_spu_trace.exe` linked against the real SPU emulator core.
   - Capabilities: Voice register timeline, ADSR states, pitch analysis, and audio verification.

3. **VGMTrans Reference Engine**:
   - Source: `scratch/vgmtrans-src/vgmtrans-master` & `C:\SEDIT\vgmtrans_akao_source`.
   - Target: `vgmtrans-cli` built with CMake/Ninja for headless SPC $\rightarrow$ MID + SF2 reference generation.

---

## 4. Multi-Phase Implementation Checklist

### Phase 1: Sample Extraction & Naming Tool
- [ ] **1.1 ROM Sample Extractor (`tools/snes_sample_extract.py`)**
  - [x] Auto-detect FF4 Japan (`0x21027C5D`, `0xCAA15E97`) and FF2 USA (`0x65D0A825`, `0x23084FCD`).
  - [x] Extract all 22 global instrument samples and resident boot samples.
  - [x] Implement bit-accurate BRR decoding (16-bit PCM @ 32,000 Hz, with Gaussian FIR filter / loop unwinding).
  - [x] Emit `manifest.tsv` (index, wav, unityKey, fineCents, loopOffset, romOffset, freqMult).
  - [x] Extensible architecture ready for FF5 (AKAO V3) and FF6 (AKAO V4).
- [ ] **1.2 Tkinter Sample Namer App Update (`tools/sample_namer.py`)**
  - [x] Support `--bank ff4` mode targeting `FF4SNES/names.json`.
  - [x] Enable seamless loop auditioning (`Ctrl+Space`).
  - [x] Persist names to `names.json` on each entry.

### Phase 2: UI "Open" Flow & Modal Selection
- [ ] **2.1 Rename "Folder..." to "Open"**
  - [ ] Update `locales/en.txt` (`action.open = Open...`) and `locales/ja.txt` (`action.open = 開く...`).
  - [ ] Update `SongPanel` button label and object name (`songOpen`).
- [ ] **2.2 Format Picker Dialog (`ui/io_dialogs.cpp` / `ui/shell.cpp`)**
  - [ ] Modal dialog prompting:
    - Option 1: Folder (PSF FF7)
    - Option 2: ROM (SMC/SFC FF2us/FF4j)
  - [ ] When ROM chosen: load song directory and populate Song Tab.

### Phase 3: SNES AKAO V1 Sequence Decoder
- [ ] **3.1 FF4 Bytecode Parser (`core/src/driver/akao_snes_v1.cpp`)**
  - [ ] Decode note opcodes `0x00` - `0xD1` (14 notes $\times$ 15 durations).
  - [ ] Decode control opcodes (`0xD2`-`0xFF`): tempo, volume, pan, loops, octave, program changes.
- [ ] **3.2 Mesen 2 Verification**
  - [ ] Trace APU memory and verify sequence events against live emulator state.

### Phase 4: SNES AKAO V1 $\rightarrow$ FF7 AKAO Converter
- [ ] **4.1 Track & Voice Remapping**
  - [ ] Map 8 SPC channels to 16/24 FF7 tracks.
- [ ] **4.2 Sample Bank & Envelope Conversion**
  - [ ] Transcode BRR to PSX SPU VAG blocks.
  - [ ] Convert tuning / ADSR parameters.
- [ ] **4.3 Sequence Conversion & PSF SPU Player Verification**
  - [ ] Export `.minipsf` and trace using PSF SPU MCP server.
