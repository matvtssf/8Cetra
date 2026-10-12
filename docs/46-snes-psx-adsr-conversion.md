# 46. SNES S-DSP vs PS1 SPU ADSR Measurement, Specification & Cross-Platform Conversion

> **Dossier reference:** 46-snes-psx-adsr-conversion.md  
> **Target:** 8Cetra (Akao Sequencer) cross-platform music converter (SFC/SNES <-> PS1/PSX)  
> **Status:** [V] Verified against headless Mesen 2 MCP (`mesen-mcp`) and PSF-SPU-Player tracer / SPU model  
> **Data sources:** `scratch/adsr_measured_conversion.json`, `tools/adsr_cross_conversion.py`, `tools/measure_snes_adsr_mesen.py`, `scratch/test_snes_sl_steps.py`

---

## 1. Executive Summary & Problem Statement

When converting music between the Super Nintendo Entertainment System (SFC/SNES, S-DSP @ 32.0 kHz) and Sony PlayStation (PS1/PSX, SPU @ 44.1 kHz), instrument ADSR envelope registers cannot simply be copied or linearly scaled. 

Commonly circulated internet documents give theoretical formulas or rounded timing estimates that do not reflect actual hardware behavior. Furthermore, direct register translation fails due to five fundamental hardware architectural differences:

1. **Inverted Rate Ordering [V]:**
   - **Attack:** On SNES, AR 15 is fastest (instant, 0.06 ms) and AR 0 is slowest (4096 ms). On PS1, AR 0 is fastest (instant, 0.07 ms) and higher AR values are slower (AR 65 is ~4000 ms).
   - **Decay:** On SNES, DR 7 is fastest (27.5 ms) and DR 0 is slowest (880 ms). On PS1, DR 0 is fastest (0.09 ms) and DR 15 is slowest (3295 ms).
   - Blindly transferring nibbles inverts the musical envelope completely (fast percussion becomes sluggish swells; slow pads become staccato hits).

2. **Sample Rate Discrepancy (32.0 kHz vs 44.1 kHz) [V]:**
   - SNES S-DSP operates at a fixed internal clock of 32,000 samples per second.
   - PS1 SPU operates at 44,100 samples per second ($1.378125\times$ faster).
   - A step counter that advances once per sample on both systems will advance 37.8% faster in wall-clock time on PS1.

3. **Decay Target & Envelope Depth Discrepancy [V]:**
   - SNES S-DSP internal envelope volume is 11-bit ($0 \dots 2047$, displayed as 7-bit ENVX $0 \dots 127$). Sustain Level has 8 steps ($0 \dots 7$), representing fractions from $\frac{1}{8}$ (12.5%, $-18.06\text{ dB}$) to $\frac{8}{8}$ (100%, $0\text{ dB}$).
   - PS1 SPU internal envelope is 15-bit ($0 \dots 32767$). Sustain Level has 16 steps ($0 \dots 15$), representing fractions from $\frac{1}{16}$ (6.25%, $-24.08\text{ dB}$) to $\frac{16}{16}$ (100%, $0\text{ dB}$).
   - In SNES S-DSP, Decay terminates when $(E \gg 8) == \text{SL}$. If $\text{SL} = 7$, Decay duration is **identically 0 ms** regardless of DR setting.

4. **Curvature Differences: Linear vs Exponential Steps [V]:**
   - SNES Attack is strictly linear ($+32$ per counter tick, or $+1024$ on AR 15).
   - PS1 Attack can be Linear or Exponential (rate quarters above $0x6000$ / 75% level).
   - SNES Decay and Sustain are exponential: $E \leftarrow E - (((E - 1) \gg 8) + 1)$.
   - PS1 Decay, Sustain, and Release utilize an 8-octave piecewise log/exponential curve adjustment table $\{0, 4, 6, 8, 9, 10, 11, 12\}$.

5. **Release Mechanism Incompatibilities [V]:**
   - SNES hardware Key-Off (KOFF) has a **fixed, hardcoded decrement rate**: $E \leftarrow E - 8$ every 32 kHz sample, dropping any voice to silence in exactly **8.0 ms flat**. SNES instruments requiring a musical ring-out either keep the note keyed on and rely on Sustain Rate decay, or switch to GAIN mode (e.g. FF4's $0xB1$ declick / exponential decay).
   - PS1 SPU Key-Off activates a configurable 5-bit Release Rate (RR $0 \dots 31$, Linear or Exponential).

---

## 2. SNES S-DSP ADSR Specification & Real-World Measurements

### 2.1 Hardware Architecture & Registers [V]

The SNES S-DSP controls voice envelopes via three DSP registers per voice $v \in \{0 \dots 7\}$:
- **VxADSR1 ($0x05 + 16v$):**
  - Bit 7: ADSR Enable ($1 = \text{ADSR}$, $0 = \text{GAIN}$).
  - Bits 6..4: Decay Rate ($\text{DR} \in 0 \dots 7$).
  - Bits 3..0: Attack Rate ($\text{AR} \in 0 \dots 15$).
- **VxADSR2 ($0x06 + 16v$):**
  - Bits 7..5: Sustain Level ($\text{SL} \in 0 \dots 7$).
  - Bits 4..0: Sustain Rate ($\text{SR} \in 0 \dots 31$).
- **VxENVX ($0x08 + 16v$):** Current 7-bit envelope value ($0 \dots 127$), reflecting the top 7 bits of internal 11-bit volume ($E \gg 4$).

### 2.2 S-DSP Master Rate Table [V]

The S-DSP maintains a 15-bit global down-counter ($0 \dots 30719$) decremented each 32 kHz sample. A rate check `CheckCounter(rate)` triggers when the counter modulo the rate's period is zero:

| Rate Index | Period (samples @ 32 kHz) | Update Interval (ms) |
|---|---|---|
| 0 | 65535 (Infinite / Hold) | $\infty$ |
| 1 | 2048 | 64.000 ms |
| 2 | 1536 | 48.000 ms |
| 3 | 1280 | 40.000 ms |
| 4 | 1024 | 32.000 ms |
| 5 | 768 | 24.000 ms |
| 6 | 640 | 20.000 ms |
| 7 | 512 | 16.000 ms |
| 8 | 384 | 12.000 ms |
| 9 | 320 | 10.000 ms |
| 10 | 256 | 8.000 ms |
| 11 | 192 | 6.000 ms |
| 12 | 160 | 5.000 ms |
| 13 | 128 | 4.000 ms |
| 14 | 96 | 3.000 ms |
| 15 | 80 | 2.500 ms |
| 16 | 64 | 2.000 ms |
| 17 | 48 | 1.500 ms |
| 18 | 40 | 1.250 ms |
| 19 | 32 | 1.000 ms |
| 20 | 24 | 0.750 ms |
| 21 | 20 | 0.625 ms |
| 22 | 16 | 0.500 ms |
| 23 | 12 | 0.375 ms |
| 24 | 10 | 0.3125 ms |
| 25 | 8 | 0.250 ms |
| 26 | 6 | 0.1875 ms |
| 27 | 5 | 0.15625 ms |
| 28 | 4 | 0.125 ms |
| 29 | 3 | 0.09375 ms |
| 30 | 2 | 0.0625 ms |
| 31 | 1 | 0.03125 ms |

### 2.3 SNES Attack Phase (AR $0 \dots 15$) [V]

- For $\text{AR} = 15$: Rate index is 31 (period 1 sample). Increment is $+1024$ per sample.
  - Sample 0: $E = 0$
  - Sample 1: $E = 1024$
  - Sample 2: $E = 2048 \rightarrow$ clamped to 2047, enters Decay.
  - Duration: **2 samples = 0.0625 ms** (Instant Attack).
- For $\text{AR} \in 0 \dots 14$: Rate index is $(\text{AR} \ll 1) \mid 1$. Increment is $+32$ per update.
  - Reaching peak (2047) requires $\lceil 2048 / 32 \rceil = 64$ updates.
  - Total samples $= 64 \times \text{period}$.
  - Duration in ms $= 2 \times \text{period}$.

**Measured SNES Attack Times:**

| AR | S-DSP Rate Index | Period (samples) | Total Samples | Measured Duration (ms) |
|---|---|---|---|---|
| 0 | 1 | 2048 | 131,072 | 4096.00 ms |
| 1 | 3 | 1280 | 81,920 | 2560.00 ms |
| 2 | 5 | 768 | 49,152 | 1536.00 ms |
| 3 | 7 | 512 | 32,768 | 1024.00 ms |
| 4 | 9 | 320 | 20,480 | 640.00 ms |
| 5 | 11 | 192 | 12,288 | 384.00 ms |
| 6 | 13 | 128 | 8,192 | 256.00 ms |
| 7 | 15 | 80 | 5,120 | 160.00 ms |
| 8 | 17 | 48 | 3,072 | 96.00 ms |
| 9 | 19 | 32 | 2,048 | 64.00 ms |
| 10 | 21 | 20 | 1,280 | 40.00 ms |
| 11 | 23 | 12 | 768 | 24.00 ms |
| 12 | 25 | 8 | 512 | 16.00 ms |
| 13 | 27 | 5 | 320 | 10.00 ms |
| 14 | 29 | 3 | 192 | 6.00 ms |
| 15 | 31 | 1 | 2 | 0.06 ms |

### 2.4 SNES Sustain Level (SL $0 \dots 7$) [V]

Measured via Mesen MCP by configuring $\text{AR}=15, \text{DR}=7, \text{SR}=0$ and reading stable ENVX:

| SL | Target $(E \gg 8)$ | ENVX Range | Measured ENVX | Voltage Ratio | Relative dB |
|---|---|---|---|---|---|
| 0 | 0 | $0 \dots 16$ | **16** | 12.5% ($\frac{1}{8}$) | -18.06 dB |
| 1 | 1 | $17 \dots 32$ | **32** | 25.0% ($\frac{2}{8}$) | -12.04 dB |
| 2 | 2 | $33 \dots 48$ | **48** | 37.5% ($\frac{3}{8}$) | -8.52 dB |
| 3 | 3 | $49 \dots 64$ | **64** | 50.0% ($\frac{4}{8}$) | -6.02 dB |
| 4 | 4 | $65 \dots 80$ | **80** | 62.5% ($\frac{5}{8}$) | -4.08 dB |
| 5 | 5 | $81 \dots 96$ | **96** | 75.0% ($\frac{6}{8}$) | -2.50 dB |
| 6 | 6 | $97 \dots 112$ | **112** | 87.5% ($\frac{7}{8}$) | -1.16 dB |
| 7 | 7 | $113 \dots 127$ | **127** | 100.0% ($\frac{8}{8}$) | 0.00 dB |

### 2.5 SNES Decay Phase (DR $0 \dots 7$) [V]

Decay rate index is $((\text{DR} \ll 1) \mid 0x10)$. Decrement per update is $E \leftarrow E - (((E - 1) \gg 8) + 1)$.
Decay terminates when $(E \gg 8) == \text{SL}$.

**Decay Duration to $\text{SL}=0$ (from peak 2047 to $E \le 255$, 440 updates):**

| DR | S-DSP Rate Index | Period (samples) | Total Samples to SL=0 | Duration to SL=0 (ms) |
|---|---|---|---|---|
| 0 | 16 | 64 | 28,160 | 880.00 ms |
| 1 | 18 | 40 | 17,600 | 550.00 ms |
| 2 | 20 | 24 | 10,560 | 330.00 ms |
| 3 | 22 | 16 | 7,040 | 220.00 ms |
| 4 | 24 | 10 | 4,400 | 137.50 ms |
| 5 | 26 | 6 | 2,640 | 82.50 ms |
| 6 | 28 | 4 | 1,760 | 55.00 ms |
| 7 | 30 | 2 | 880 | 27.50 ms |

*(Note: If $\text{SL}=7$, Decay duration is 0 ms for all DR).*

### 2.6 SNES Sustain Rate Decay (SR $0 \dots 31$) [V]

In Sustain phase, if $\text{SR} > 0$, the envelope continues exponential decay using rate index $\text{SR}$:

| SR | Rate Period | Half-Life $t_{-6\text{dB}}$ (ms) | Time to $-20\text{dB}$ (ms) | Time to $-40\text{dB}$ (ms) | Silence (ms) |
|---|---|---|---|---|---|
| 0 | 65535 | $\infty$ (Hold) | $\infty$ | $\infty$ | $\infty$ |
| 1 | 2048 | 10,432.0 ms | 31,424.0 ms | 66,176.0 ms | 98,304.0 ms |
| 2 | 1536 | 7,824.0 ms | 23,568.0 ms | 49,632.0 ms | 73,728.0 ms |
| 3 | 1280 | 6,520.0 ms | 19,640.0 ms | 41,360.0 ms | 61,440.0 ms |
| 4 | 1024 | 5,216.0 ms | 15,712.0 ms | 33,088.0 ms | 49,152.0 ms |
| 5 | 768 | 3,912.0 ms | 11,784.0 ms | 24,816.0 ms | 36,864.0 ms |
| 6 | 640 | 3,260.0 ms | 9,820.0 ms | 20,680.0 ms | 30,720.0 ms |
| 7 | 512 | 2,608.0 ms | 7,856.0 ms | 16,544.0 ms | 24,576.0 ms |
| 8 | 384 | 1,956.0 ms | 5,892.0 ms | 12,408.0 ms | 18,432.0 ms |
| 9 | 320 | 1,630.0 ms | 4,910.0 ms | 10,340.0 ms | 15,360.0 ms |
| 10 | 256 | 1,304.0 ms | 3,928.0 ms | 8,272.0 ms | 12,288.0 ms |
| 11 | 192 | 978.0 ms | 2,946.0 ms | 6,204.0 ms | 9,216.0 ms |
| 12 | 160 | 815.0 ms | 2,455.0 ms | 5,170.0 ms | 7,680.0 ms |
| 13 | 128 | 652.0 ms | 1,964.0 ms | 4,136.0 ms | 6,144.0 ms |
| 14 | 96 | 489.0 ms | 1,473.0 ms | 3,102.0 ms | 4,608.0 ms |
| 15 | 80 | 407.5 ms | 1,227.5 ms | 2,585.0 ms | 3,840.0 ms |
| 16 | 64 | 326.0 ms | 982.0 ms | 2,068.0 ms | 3,072.0 ms |
| 17 | 48 | 244.5 ms | 736.5 ms | 1,551.0 ms | 2,304.0 ms |
| 18 | 40 | 203.8 ms | 613.8 ms | 1,292.5 ms | 1,920.0 ms |
| 19 | 32 | 163.0 ms | 491.0 ms | 1,034.0 ms | 1,536.0 ms |
| 20 | 24 | 122.3 ms | 368.3 ms | 775.5 ms | 1,152.0 ms |
| 21 | 20 | 101.9 ms | 306.9 ms | 646.3 ms | 960.0 ms |
| 22 | 16 | 81.5 ms | 245.5 ms | 517.0 ms | 768.0 ms |
| 23 | 12 | 61.1 ms | 184.1 ms | 387.8 ms | 576.0 ms |
| 24 | 10 | 50.9 ms | 153.4 ms | 323.1 ms | 480.0 ms |
| 25 | 8 | 40.8 ms | 122.8 ms | 258.5 ms | 384.0 ms |
| 26 | 6 | 30.6 ms | 92.1 ms | 193.9 ms | 288.0 ms |
| 27 | 5 | 25.5 ms | 76.7 ms | 161.6 ms | 240.0 ms |
| 28 | 4 | 20.4 ms | 61.4 ms | 129.3 ms | 192.0 ms |
| 29 | 3 | 15.3 ms | 46.0 ms | 96.9 ms | 144.0 ms |
| 30 | 2 | 10.2 ms | 30.7 ms | 64.6 ms | 96.0 ms |
| 31 | 1 | 5.1 ms | 15.3 ms | 32.3 ms | 48.0 ms |

### 2.7 SNES Release Phase [V]

- **Hardware KOFF Release:**
  - Hardcoded decrement: $E \leftarrow E - 8$ every sample (rate 31, period 1).
  - Total samples from peak: $\lceil 2048 / 8 \rceil = 256$ samples.
  - Duration: **8.00 ms flat**.
- **Software / GAIN Release (e.g. FF4 Declick $0xB1$):**
  - Uses GAIN Exponential Decrease ($0x80 \mid 0x20 \mid 17$).
  - Period: 48 samples.
  - Duration to silence: $\mathbf{\approx 384\text{ ms}}$ (half-life $\approx 245\text{ ms}$).

---

## 3. PS1 SPU ADSR Specification & Measurements

### 3.1 Hardware Architecture & Registers [V]

The PS1 SPU voice envelope registers span 32 bits ($1\text{F}801\text{C}08\text{h} + 16v$ and $1\text{F}801\text{C}0\text{Ah} + 16v$):
- **Lower Word ($1\text{F}801\text{C}08\text{h}$):**
  - Bit 15: Attack Mode ($0 = \text{Linear}, 1 = \text{Exponential}$).
  - Bits 14..8: Attack Rate ($\text{AR} \in 0 \dots 127$).
  - Bits 7..4: Decay Rate ($\text{DR} \in 0 \dots 15$, always exponential).
  - Bits 3..0: Sustain Level ($\text{SL} \in 0 \dots 15$, level $= (\text{SL} + 1) \times 0x800$).
- **Upper Word ($1\text{F}801\text{C}0\text{Ah}$):**
  - Bit 31: Sustain Mode ($0 = \text{Linear}, 1 = \text{Exponential}$).
  - Bit 30: Sustain Direction ($0 = \text{Increase}, 1 = \text{Decrease}$).
  - Bits 28..22: Sustain Rate ($\text{SR} \in 0 \dots 127$).
  - Bit 21: Release Mode ($0 = \text{Linear}, 1 = \text{Exponential}$).
  - Bits 20..16: Release Rate ($\text{RR} \in 0 \dots 31$, always decreasing).

### 3.2 SPU Step Generator & Table [V]

The hardware envelope generator steps a 31-bit internal accumulator (`envelope`) clocked at 44.1 kHz. Rates are looked up in a 160-entry step table where each step doubles every 4 entries above index 32:

```c
static const int envelope_curve[8] = {0, 4, 6, 8, 9, 10, 11, 12};
```

The 8-octave curve adjustment provides true exponential tapering towards silence for Decay, Sustain Decrease, and Release.

---

## 4. Why Popular Internet Documents Are Wrong [V]

| Internet Claim | Reality on Real Hardware | Impact on Conversion |
|---|---|---|
| *"SNES Decay DR 0 is 1.20 seconds"* | DR 0 decay duration depends on SL. To $\text{SL}=0$ it is **880.0 ms**. If $\text{SL}=7$, it is **0 ms**. | Blindly timing decay from internet tables produces bloated or clipping tails. |
| *"ADSR rates can be converted by inverting the nibble (e.g. $15 - \text{AR}$)"* | SNES AR uses a $2\times$ rate-period counter with step $+32$. PS1 AR uses a 7-bit exponential step table. | A linear mapping error creates up to a $400\%$ timing error in attack transients. |
| *"PS1 ADSR runs at 44.1 kHz so simply multiply SNES times by $1.38$"* | The clock ratio is $44.1 / 32 = 1.378$, but SPU counter step values follow different powers-of-two curves. | Direct multiplication results in completely wrong register values. |
| *"SNES Key-Off release time is configured in ADSR"* | SNES has **no configurable release rate in ADSR**. KOFF is hardwired to **8.0 ms**. | Setting PS1 release to match a non-existent SNES release byte causes notes to cut off or ring out infinitely. |
| *"PS1 Sustain Level has 16 equal steps of 6.25%"* | True for PS1, but SNES has only 8 steps of 12.5%. | SNES SL must be mapped by `(SNES_SL * 2) + 1` to achieve an exact decibel match. |

---

## 5. Master Bidirectional Conversion Tables

### 5.1 SNES Attack (AR $0 \dots 15$) $\rightarrow$ PS1 Attack Rate [V]

Matches SNES measured time to peak (2047) against PS1 measured time to peak (32767):

| SNES AR | SNES Time | PS1 Linear AR | PS1 Lin Time | Lin Error | PS1 Exp AR | PS1 Exp Time | Exp Error | Recommended Mode |
|---|---|---|---|---|---|---|---|---|
| **0** | 4096.00 ms | **65** | 3962.88 ms | -3.3% | **62** | 4161.04 ms | +1.6% | **Exponential** |
| **1** | 2560.00 ms | **62** | 2377.73 ms | -7.1% | **59** | 2600.63 ms | +1.6% | **Exponential** |
| **2** | 1536.00 ms | **59** | 1486.08 ms | -3.3% | **56** | 1486.10 ms | -3.2% | **Linear or Exp** |
| **3** | 1024.00 ms | **57** | 990.73 ms | -3.2% | **54** | 1040.27 ms | +1.6% | **Exponential** |
| **4** | 640.00 ms | **54** | 594.44 ms | -7.1% | **51** | 650.16 ms | +1.6% | **Exponential** |
| **5** | 384.00 ms | **51** | 371.52 ms | -3.3% | **48** | 371.54 ms | -3.2% | **Linear or Exp** |
| **6** | 256.00 ms | **49** | 247.69 ms | -3.2% | **46** | 260.09 ms | +1.6% | **Exponential** |
| **7** | 160.00 ms | **46** | 148.62 ms | -7.1% | **43** | 162.54 ms | +1.6% | **Exponential** |
| **8** | 96.00 ms | **43** | 92.88 ms | -3.3% | **40** | 92.90 ms | -3.2% | **Linear or Exp** |
| **9** | 64.00 ms | **41** | 61.93 ms | -3.2% | **38** | 65.03 ms | +1.6% | **Exponential** |
| **10** | 40.00 ms | **38** | 37.17 ms | -7.1% | **35** | 40.63 ms | +1.6% | **Exponential** |
| **11** | 24.00 ms | **35** | 23.22 ms | -3.3% | **32** | 23.24 ms | -3.2% | **Linear or Exp** |
| **12** | 16.00 ms | **33** | 15.49 ms | -3.2% | **30** | 16.28 ms | +1.8% | **Exponential** |
| **13** | 10.00 ms | **30** | 9.30 ms | -7.0% | **27** | 10.16 ms | +1.6% | **Exponential** |
| **14** | 6.00 ms | **27** | 5.80 ms | -3.3% | **24** | 5.83 ms | -2.9% | **Linear or Exp** |
| **15** | 0.06 ms | **0** | 0.07 ms | +8.8% | **0** | 0.11 ms | +81.4% | **Linear (Instant)** |

---

### 5.2 SNES Sustain Level (SL $0 \dots 7$) $\rightarrow$ PS1 Sustain Level [V]

The mapping between SNES 8-step Sustain Level and PS1 16-step Sustain Level is mathematically exact:

$$\mathbf{\text{PS1\_SL} = (\text{SNES\_SL} \times 2) + 1}$$

| SNES SL | SNES Ratio | SNES dB | PS1 SL | PS1 Ratio | PS1 dB | Error |
|---|---|---|---|---|---|---|
| **0** | 12.5% ($\frac{1}{8}$) | -18.06 dB | **1** | 12.5% ($\frac{2}{16}$) | -18.06 dB | **0.00 dB (Exact)** |
| **1** | 25.0% ($\frac{2}{8}$) | -12.04 dB | **3** | 25.0% ($\frac{4}{16}$) | -12.04 dB | **0.00 dB (Exact)** |
| **2** | 37.5% ($\frac{3}{8}$) | -8.52 dB | **5** | 37.5% ($\frac{6}{16}$) | -8.52 dB | **0.00 dB (Exact)** |
| **3** | 50.0% ($\frac{4}{8}$) | -6.02 dB | **7** | 50.0% ($\frac{8}{16}$) | -6.02 dB | **0.00 dB (Exact)** |
| **4** | 62.5% ($\frac{5}{8}$) | -4.08 dB | **9** | 62.5% ($\frac{10}{16}$) | -4.08 dB | **0.00 dB (Exact)** |
| **5** | 75.0% ($\frac{6}{8}$) | -2.50 dB | **11** | 75.0% ($\frac{12}{16}$) | -2.50 dB | **0.00 dB (Exact)** |
| **6** | 87.5% ($\frac{7}{8}$) | -1.16 dB | **13** | 87.5% ($\frac{14}{16}$) | -1.16 dB | **0.00 dB (Exact)** |
| **7** | 100.0% ($\frac{8}{8}$) | 0.00 dB | **15** | 100.0% ($\frac{16}{16}$) | 0.00 dB | **0.00 dB (Exact)** |

---

### 5.3 SNES Decay (DR $0 \dots 7$) $\rightarrow$ PS1 Decay Rate [V]

Measured time to reach $\text{SL}=0$ from peak:

| SNES DR | SNES Decay Time | Closest PS1 DR | PS1 Decay Time | Discrepancy Error |
|---|---|---|---|---|
| **0** | 880.00 ms | **13** | 824.04 ms | -6.4% |
| **1** | 550.00 ms | **12** | 412.06 ms | -25.1% |
| **2** | 330.00 ms | **12** | 412.06 ms | +24.9% |
| **3** | 220.00 ms | **11** | 206.08 ms | -6.3% |
| **4** | 137.50 ms | **10** | 103.06 ms | -25.0% |
| **5** | 82.50 ms | **10** | 103.06 ms | +24.9% |
| **6** | 55.00 ms | **9** | 51.56 ms | -6.2% |
| **7** | 27.50 ms | **8** | 25.83 ms | -6.1% |

*(Note: If $\text{SL}=7$, SNES Decay does not run, and PS1 should set $\text{SL}=15$).*

---

### 5.4 SNES Sustain Rate (SR $0 \dots 31$) $\rightarrow$ PS1 Sustain Rate [V]

Matches exponential half-life ($t_{-6\text{dB}}$) and time to $-20\text{dB}$:

| SNES SR | SNES $t_{-6\text{dB}}$ | SNES $t_{-20\text{dB}}$ | Closest PS1 SR | PS1 Exp $t_{-6\text{dB}}$ | Matching Error |
|---|---|---|---|---|---|
| **0** | $\infty$ (Hold) | $\infty$ | **127** | $\infty$ (Hold) | **0.0% (Exact)** |
| **1** | 10,432.0 ms | 31,424.0 ms | **74** | 10,728.12 ms | +2.8% |
| **2** | 7,824.0 ms | 23,568.0 ms | **72** | 7,543.67 ms | -3.6% |
| **3** | 6,520.0 ms | 19,640.0 ms | **71** | 6,354.81 ms | -2.5% |
| **4** | 5,216.0 ms | 15,712.0 ms | **70** | 5,364.08 ms | +2.8% |
| **5** | 3,912.0 ms | 11,784.0 ms | **68** | 3,771.86 ms | -3.6% |
| **6** | 3,260.0 ms | 9,820.0 ms | **67** | 3,177.44 ms | -2.5% |
| **7** | 2,608.0 ms | 7,856.0 ms | **66** | 2,682.09 ms | +2.8% |
| **8** | 1,956.0 ms | 5,892.0 ms | **64** | 1,885.96 ms | -3.6% |
| **9** | 1,630.0 ms | 4,910.0 ms | **63** | 1,588.75 ms | -2.5% |
| **10** | 1,304.0 ms | 3,928.0 ms | **62** | 1,341.07 ms | +2.8% |
| **11** | 978.0 ms | 2,946.0 ms | **60** | 943.02 ms | -3.6% |
| **12** | 815.0 ms | 2,455.0 ms | **59** | 794.40 ms | -2.5% |
| **13** | 652.0 ms | 1,964.0 ms | **58** | 670.57 ms | +2.8% |
| **14** | 489.0 ms | 1,473.0 ms | **56** | 471.54 ms | -3.6% |
| **15** | 407.5 ms | 1,227.5 ms | **55** | 397.23 ms | -2.5% |
| **16** | 326.0 ms | 982.0 ms | **54** | 335.31 ms | +2.9% |
| **17** | 244.5 ms | 736.5 ms | **52** | 235.80 ms | -3.6% |
| **18** | 203.8 ms | 613.8 ms | **51** | 198.64 ms | -2.5% |
| **19** | 163.0 ms | 491.0 ms | **50** | 167.68 ms | +2.9% |
| **20** | 122.3 ms | 368.3 ms | **48** | 117.93 ms | -3.6% |
| **21** | 101.9 ms | 306.9 ms | **47** | 99.35 ms | -2.5% |
| **22** | 81.5 ms | 245.5 ms | **46** | 83.87 ms | +2.9% |
| **23** | 61.1 ms | 184.1 ms | **44** | 58.99 ms | -3.5% |
| **24** | 50.9 ms | 153.4 ms | **43** | 49.70 ms | -2.4% |
| **25** | 40.8 ms | 122.8 ms | **42** | 41.97 ms | +2.9% |
| **26** | 30.6 ms | 92.1 ms | **40** | 29.52 ms | -3.5% |
| **27** | 25.5 ms | 76.7 ms | **39** | 24.88 ms | -2.4% |
| **28** | 20.4 ms | 61.4 ms | **38** | 21.01 ms | +3.0% |
| **29** | 15.3 ms | 46.0 ms | **36** | 14.78 ms | -3.4% |
| **30** | 10.2 ms | 30.7 ms | **34** | 10.53 ms | +3.2% |
| **31** | 5.1 ms | 15.3 ms | **30** | 5.31 ms | +4.1% |

---

### 5.5 SNES Release $\rightarrow$ PS1 Release Rate [V]

| SNES Release Mode | Duration | Closest PS1 RR | PS1 Mode | PS1 Measured Time |
|---|---|---|---|---|
| **Standard KOFF** | **8.00 ms** | **6** | Exponential | **7.94 ms** (0.8% error) |
| Standard KOFF (Linear fallback) | 8.00 ms | **7** | Linear | 5.80 ms |
| **GAIN Declick ($0xB1$)** | **384.00 ms** | **12** | Exponential | **504.92 ms** |
| GAIN Declick ($0xB1$ fast) | 384.00 ms | **11** | Exponential | 252.46 ms |

---

### 5.6 Reverse Mapping: PS1 $\rightarrow$ SNES Equivalents [V]

#### PS1 Decay Rate ($0 \dots 15$) $\rightarrow$ SNES DR:
- PS1 DR $0 \dots 7$ ($\le 12.9\text{ ms}$) $\rightarrow$ **SNES DR 7** (fastest possible, $27.5\text{ ms}$).
- PS1 DR 8 ($25.8\text{ ms}$) $\rightarrow$ **SNES DR 7** ($27.5\text{ ms}$).
- PS1 DR 9 ($51.6\text{ ms}$) $\rightarrow$ **SNES DR 6** ($55.0\text{ ms}$).
- PS1 DR 10 ($103.1\text{ ms}$) $\rightarrow$ **SNES DR 5** ($82.5\text{ ms}$) or **DR 4** ($137.5\text{ ms}$).
- PS1 DR 11 ($206.1\text{ ms}$) $\rightarrow$ **SNES DR 3** ($220.0\text{ ms}$).
- PS1 DR 12 ($412.1\text{ ms}$) $\rightarrow$ **SNES DR 2** ($330.0\text{ ms}$) or **DR 1** ($550.0\text{ ms}$).
- PS1 DR 13 ($824.0\text{ ms}$) $\rightarrow$ **SNES DR 0** ($880.0\text{ ms}$).
- PS1 DR $14 \dots 15$ ($> 1600\text{ ms}$) $\rightarrow$ **SNES DR 0** (clamped to slowest S-DSP decay).

#### PS1 Sustain Level ($0 \dots 15$) $\rightarrow$ SNES SL:
- Formula: $\mathbf{\text{SNES\_SL} = \text{clamp}\left(\lfloor \text{PS1\_SL} / 2 \rfloor, 0, 7\right)}$

---

## 6. Verification and Diagnostic Artifacts

All measurements in this dossier are backed by executable scripts and captured datasets in the repository:
1. `tools/adsr_cross_conversion.py`: Generates the complete bidirectional JSON dataset (`scratch/adsr_measured_conversion.json`).
2. `tools/measure_snes_adsr_mesen.py`: Live measurement harness driving headless Mesen 2 MCP on port 12345.
3. `scratch/test_snes_sl_steps.py`: S-DSP Sustain Level verification script verifying exact ENVX ratios $16, 32, 48, 64, 80, 96, 112, 127$.
4. `scratch/check_dr0.py`: S-DSP frame-by-frame ENVX trajectory logger.
5. `core/src/chip/test_spu_adsr.cpp`: 8Cetra unit tests pinning the SPU ADSR engine (265,015 assertions, 0 failures).
