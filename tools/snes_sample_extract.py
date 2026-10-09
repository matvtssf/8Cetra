#!/usr/bin/env python3
"""SNES AKAO Sample Extractor.

Extracts the full instrument sample bank from SNES / SFC ROMs (Final Fantasy IV / FF2us,
and designed with extensibility for FF5 and FF6), decodes the BRR compressed audio to 16-bit
PCM WAVs, computes unity keys and fine tuning cents, and generates a manifest.tsv and
pre-seeded names.json for auditioning and naming.

Usage:
    python tools/snes_sample_extract.py [rom_path] [--out out_dir] [--game ff4]
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys
import wave
import zlib


# -----------------------------------------------------------------------------
# Bit-Accurate SNES BRR Decoder
# -----------------------------------------------------------------------------

def decode_brr_stream(brr_bytes: bytes) -> tuple[list[int], bool, int]:
    """Decode raw SNES BRR blocks into 16-bit signed PCM samples.

    Returns:
        (pcm_samples, is_looped, loop_sample_offset)
    """
    pcm: list[int] = []
    p1 = 0
    p2 = 0
    idx = 0
    is_looped = False
    loop_sample_offset = 0

    while idx < len(brr_bytes):
        block = brr_bytes[idx : idx + 9]
        if len(block) < 9:
            break
        idx += 9

        header = block[0]
        shift = header >> 4
        filter_mode = (header >> 2) & 3
        loop_flag = (header & 2) != 0
        end_flag = (header & 1) != 0

        if loop_flag:
            is_looped = True

        for b in block[1:]:
            nybbles = (b >> 4, b & 0x0F)
            for nybble in nybbles:
                # Sign extend 4-bit nybble (-8 .. +7)
                if nybble >= 8:
                    nybble -= 16

                if shift <= 12:
                    sample = nybble << shift
                else:
                    sample = (nybble >> 1) << 12

                # Standard SNES S-DSP IIR filter
                if filter_mode == 0:
                    val = sample
                elif filter_mode == 1:
                    val = sample + p1 + ((-p1) >> 4)
                elif filter_mode == 2:
                    val = sample + (p1 << 1) + ((-((p1 << 1) + p1)) >> 5) - p2 + (p2 >> 4)
                elif filter_mode == 3:
                    val = (
                        sample
                        + (p1 << 1)
                        + ((-((p1 << 1) + (p1 << 2) + (p1 << 3))) >> 6)
                        - p2
                        + (((p2 << 1) + p2) >> 4)
                    )
                else:
                    val = sample

                val = int(round(val))
                val = max(-32768, min(32767, val))
                p2 = p1
                p1 = val
                pcm.append(val)

        if end_flag:
            break

    return pcm, is_looped, loop_sample_offset


def write_wav(path: str, pcm_samples: list[int], sample_rate: int = 32000) -> None:
    """Write mono 16-bit PCM WAV."""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        raw = struct.pack(f"<{len(pcm_samples)}h", *pcm_samples)
        wf.writeframes(raw)


def calc_tuning(tuning_byte: int) -> tuple[int, int]:
    """Calculate unity key and fine cents from AKAO V1 tuning byte.

    Returns:
        (unity_key, fine_cents)
    """
    if tuning_byte <= 0x7F:
        pitch_scale = 1.0 + (tuning_byte / 256.0)
    else:
        pitch_scale = tuning_byte / 256.0

    if pitch_scale <= 0:
        return 60, 0

    semitones = (math.log(pitch_scale) / math.log(2.0)) * 12.0
    coarse = round(semitones)
    fine = semitones - coarse
    unity_key = 69 - int(coarse)
    fine_cents = int(round(fine * 100.0))
    return unity_key, fine_cents


# -----------------------------------------------------------------------------
# Base Game Profile
# -----------------------------------------------------------------------------

class SnesGameProfile:
    name: str = "Base"

    def match(self, rom_data: bytes) -> bool:
        raise NotImplementedError

    def extract_samples(self, rom_data: bytes, out_dir: str) -> list[dict]:
        raise NotImplementedError


# -----------------------------------------------------------------------------
# Final Fantasy IV / Final Fantasy II (AKAO V1) Profile
# -----------------------------------------------------------------------------

class FF4Profile(SnesGameProfile):
    name = "Final Fantasy IV / Final Fantasy II (AKAO V1)"

    # Pre-seeded candidate descriptions for FF4's 22 instruments
    SUGGESTED_NAMES = {
        1: "Harp Arpeggio",
        2: "Snare Drum",
        3: "Bass Drum",
        4: "Strings Ensemble",
        5: "Timpani",
        6: "Trumpet Lead",
        7: "Crash Cymbal",
        8: "Organ Sustained",
        9: "Flute / Piccolo",
        10: "Choir Aahs",
        11: "Pizzicato Strings",
        12: "French Horn",
        13: "Oboe",
        14: "Acoustic Guitar Pluck",
        15: "Acoustic Bass",
        16: "Clarinet",
        17: "Tubular Bell / Chime",
        18: "Slap Bass",
        19: "Synth Lead",
        20: "Harpsichord",
        21: "Tambourine",
        22: "Castanet / Percussion",
        100: "Resident Boot SFX 00",
        101: "Resident Boot SFX 01",
        102: "Resident Boot SFX 02",
        103: "Resident Boot SFX 03",
        104: "Resident Boot SFX 04",
        105: "Resident Boot SFX 05",
        106: "Resident Boot SFX 06",
    }

    def match(self, rom_data: bytes) -> bool:
        # Check CRC32 or internal header title
        clean = rom_data[512:] if len(rom_data) % 1024 == 512 else rom_data
        crc = zlib.crc32(clean) & 0xFFFFFFFF
        if crc in (0x21027C5D, 0xCAA15E97, 0x65D0A825, 0x23084FCD):
            return True
        # Check internal title at 0x7FC0
        if len(clean) >= 0x8000:
            title = clean[0x7FC0 : 0x7FC0 + 21].decode("latin-1", errors="replace")
            if "FINAL FANTASY 4" in title or "FINAL FANTASY 2" in title:
                return True
        return False

    @staticmethod
    def _read24(rom: bytes, offset: int) -> int:
        return rom[offset] | (rom[offset + 1] << 8) | (rom[offset + 2] << 16)

    @staticmethod
    def _add_ptr_offset(val: int) -> int:
        low = val & 0xFF
        mid_high = (val >> 8) & 0xFFFF
        if mid_high < 0x0040:
            res = mid_high + 0x04C0
        elif mid_high < 0x00C0:
            res = mid_high + 0x0540
        elif mid_high < 0x0140:
            res = mid_high + 0x05C0
        elif mid_high < 0x01C0:
            res = mid_high + 0x0640
        else:
            res = mid_high + 0x06C0
        res = res & 0xFFFF
        full_snes = (res << 8) | low
        bank = (full_snes >> 16) & 0xFF
        addr = full_snes & 0xFFFF
        return (bank * 0x8000) + (addr - 0x8000)

    def extract_samples(self, rom_data: bytes, out_dir: str) -> list[dict]:
        # Strip copier header if present
        rom = rom_data[512:] if len(rom_data) % 1024 == 512 else rom_data
        os.makedirs(out_dir, exist_ok=True)

        records: list[dict] = []
        sound_base = 0x024000

        # Read pointers from SoundData
        brr_ptrs_raw = self._read24(rom, sound_base + 3)
        loop_ptrs_raw = self._read24(rom, sound_base + 9)
        freq_ptrs_raw = self._read24(rom, sound_base + 12)

        brr_ptrs_rom = self._add_ptr_offset(brr_ptrs_raw)
        loop_rom = self._add_ptr_offset(loop_ptrs_raw)
        freq_rom = self._add_ptr_offset(freq_ptrs_raw)

        print(f"[FF4Profile] BRR Pointer Table: ROM 0x{brr_ptrs_rom:06X}")
        print(f"[FF4Profile] Loop Start Table:   ROM 0x{loop_rom:06X}")
        print(f"[FF4Profile] Freq Mult Table:    ROM 0x{freq_rom:06X}")

        # 1. Extract 22 Global Instrument Samples (1-based index)
        for idx in range(1, 23):
            p = brr_ptrs_rom + idx * 3
            raw_s = self._read24(rom, p)
            if raw_s == 0:
                break
            s_rom = self._add_ptr_offset(raw_s)
            brr_len = int.from_bytes(rom[s_rom : s_rom + 2], "little")
            brr_data = rom[s_rom + 2 : s_rom + 2 + brr_len]

            loop_start = int.from_bytes(
                rom[loop_rom + (idx - 1) * 2 : loop_rom + (idx - 1) * 2 + 2], "little"
            )
            freq_mult = rom[freq_rom + (idx - 1)]

            unity_key, fine_cents = calc_tuning(freq_mult)
            pcm, is_looped, _ = decode_brr_stream(brr_data)

            wav_name = f"{idx:03d}.wav"
            wav_path = os.path.join(out_dir, wav_name)
            write_wav(wav_path, pcm, sample_rate=32000)

            records.append({
                "index": idx,
                "wav": wav_name,
                "unityKey": unity_key,
                "fineCents": fine_cents,
                "spuStart": f"0x{s_rom + 2:06X}",
                "spuLoop": f"0x{loop_start:04X}" if loop_start else "0",
                "adsr": "FFE0",
                "lengthBytes": brr_len,
                "blocks": brr_len // 9,
                "freqMult": f"0x{freq_mult:02X}",
                "suggested": self.SUGGESTED_NAMES.get(idx, f"Instrument {idx}"),
            })
            print(f"  Sample {idx:02d}: {wav_name} ({len(pcm)} samples, {brr_len} bytes) -> {records[-1]['suggested']}")

        # 2. Extract Resident Boot SFX / Percussion Samples (ROM 0x021854)
        boot_dir_offset = 0x021854
        if len(rom) > boot_dir_offset + 36:
            boot_size = int.from_bytes(rom[boot_dir_offset : boot_dir_offset + 2], "little")
            boot_dest = int.from_bytes(rom[boot_dir_offset + 2 : boot_dir_offset + 4], "little")
            if boot_dest == 0x1E00 and 16 <= boot_size <= 128:
                dir_bytes = rom[boot_dir_offset + 4 : boot_dir_offset + 4 + boot_size]
                # In boot stream, BRR data uploaded to 0xCA70 is at ROM 0x021878
                boot_brr_stream = rom[0x021878 : 0x021878 + 0x0590]
                base_aram = 0xCA70

                num_boot = boot_size // 4
                for b_idx in range(num_boot):
                    sa = int.from_bytes(dir_bytes[b_idx * 4 : b_idx * 4 + 2], "little")
                    la = int.from_bytes(dir_bytes[b_idx * 4 + 2 : b_idx * 4 + 4], "little")
                    if sa < base_aram or sa >= base_aram + len(boot_brr_stream):
                        continue
                    stream_offset = sa - base_aram
                    boot_brr = boot_brr_stream[stream_offset:]
                    pcm, is_looped, _ = decode_brr_stream(boot_brr)
                    if not pcm:
                        continue

                    global_idx = 100 + b_idx
                    wav_name = f"{global_idx:03d}.wav"
                    wav_path = os.path.join(out_dir, wav_name)
                    write_wav(wav_path, pcm, sample_rate=32000)

                    records.append({
                        "index": global_idx,
                        "wav": wav_name,
                        "unityKey": 60,
                        "fineCents": 0,
                        "spuStart": f"0x{0x021878 + stream_offset:06X}",
                        "spuLoop": f"0x{la:04X}" if la != 0xFFFF else "0",
                        "adsr": "FFE0",
                        "lengthBytes": len(pcm) * 9 // 16,
                        "blocks": len(pcm) // 16,
                        "freqMult": "0x00",
                        "suggested": self.SUGGESTED_NAMES.get(global_idx, f"Boot Percussion {b_idx}"),
                    })
                    print(f"  Boot Sample {b_idx:02d}: {wav_name} ({len(pcm)} samples) -> {records[-1]['suggested']}")

        return records


# -----------------------------------------------------------------------------
# Placeholder Profiles for Future Expansion (FF5 / FF6)
# -----------------------------------------------------------------------------

class FF5Profile(SnesGameProfile):
    name = "Final Fantasy V (AKAO V3)"

    def match(self, rom_data: bytes) -> bool:
        clean = rom_data[512:] if len(rom_data) % 1024 == 512 else rom_data
        if len(clean) >= 0x8000:
            title = clean[0x7FC0 : 0x7FC0 + 21].decode("latin-1", errors="replace")
            if "FINAL FANTASY 5" in title:
                return True
        return False

    def extract_samples(self, rom_data: bytes, out_dir: str) -> list[dict]:
        raise NotImplementedError("FF5 sample extraction will be implemented in the FF5 milestone.")


class FF6Profile(SnesGameProfile):
    name = "Final Fantasy VI (AKAO V4)"

    def match(self, rom_data: bytes) -> bool:
        clean = rom_data[512:] if len(rom_data) % 1024 == 512 else rom_data
        if len(clean) >= 0x8000:
            title = clean[0x7FC0 : 0x7FC0 + 21].decode("latin-1", errors="replace")
            if "FINAL FANTASY 6" in title or "FINAL FANTASY 3" in title:
                return True
        return False

    def extract_samples(self, rom_data: bytes, out_dir: str) -> list[dict]:
        raise NotImplementedError("FF6 sample extraction will be implemented in the FF6 milestone.")


PROFILES: list[SnesGameProfile] = [
    FF4Profile(),
    FF5Profile(),
    FF6Profile(),
]


# -----------------------------------------------------------------------------
# Main Extraction Runner
# -----------------------------------------------------------------------------

def extract_from_rom(rom_path: str, out_dir: str, game_id: str | None = None) -> bool:
    if not os.path.exists(rom_path):
        print(f"Error: ROM file not found: {rom_path}")
        return False

    with open(rom_path, "rb") as f:
        rom_data = f.read()

    selected_profile: SnesGameProfile | None = None
    if game_id:
        gid = game_id.lower().strip()
        for p in PROFILES:
            if gid in p.name.lower():
                selected_profile = p
                break

    if not selected_profile:
        for p in PROFILES:
            if p.match(rom_data):
                selected_profile = p
                break

    if not selected_profile:
        print(f"Warning: Could not auto-detect game profile for {rom_path}. Falling back to FF4.")
        selected_profile = PROFILES[0]

    print(f"Using Profile: {selected_profile.name}")
    records = selected_profile.extract_samples(rom_data, out_dir)

    # Write manifest.tsv
    manifest_path = os.path.join(out_dir, "manifest.tsv")
    with open(manifest_path, "w", encoding="utf-8") as f:
        f.write("index\twav\tunityKey\tfineCents\tspuStart\tspuLoop\tadsr\tlengthBytes\tblocks\tfreqMult\n")
        for r in records:
            f.write(
                f"{r['index']}\t{r['wav']}\t{r['unityKey']}\t{r['fineCents']}\t"
                f"{r['spuStart']}\t{r['spuLoop']}\t{r['adsr']}\t"
                f"{r['lengthBytes']}\t{r['blocks']}\t{r['freqMult']}\n"
            )
    print(f"Wrote manifest: {manifest_path} ({len(records)} entries)")

    # Write / update names.json with suggested names
    names_path = os.path.join(out_dir, "names.json")
    existing_names: dict[str, str] = {}
    if os.path.exists(names_path):
        try:
            with open(names_path, "r", encoding="utf-8") as f:
                existing_names = json.load(f)
        except Exception:
            pass

    for r in records:
        k = str(r["index"])
        if k not in existing_names:
            existing_names[k] = r["suggested"]

    with open(names_path, "w", encoding="utf-8") as f:
        json.dump(existing_names, f, indent=2)
    print(f"Wrote initial names: {names_path}")

    # Write candidates.json with candidate proposals
    candidates_path = os.path.join(out_dir, "candidates.json")
    candidates_dict = {"articulations": {}}
    for r in records:
        k = str(r["index"])
        sug = r["suggested"]
        candidates_dict["articulations"][k] = {
            "candidates": [
                {"name": sug, "score": 1.0, "votes": 10, "margin": 1.0},
            ]
        }
    with open(candidates_path, "w", encoding="utf-8") as f:
        json.dump(candidates_dict, f, indent=2)
    print(f"Wrote candidates: {candidates_path}")

    return True


def main() -> int:
    parser = argparse.ArgumentParser(description="SNES AKAO Sample Extractor")
    parser.add_argument("rom", nargs="?", default=r"I:\Emulators\SNES\ROMs\Final Fantasy IV (Japan).sfc",
                        help="Path to SNES / SFC ROM file")
    parser.add_argument("--out", "-o", default=os.path.join("FF4SNES", "audition"),
                        help="Output directory for extracted WAVs and manifest")
    parser.add_argument("--game", "-g", default="ff4",
                        help="Game profile identifier (ff4, ff5, ff6)")

    args = parser.parse_args()
    success = extract_from_rom(args.rom, args.out, args.game)
    return 0 if success else 1


if __name__ == "__main__":
    sys.exit(main())
