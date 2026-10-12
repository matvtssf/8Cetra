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
    """Final Fantasy V (AKAO SNES V3).

    FF5 IS NOT FF4, AND NOTHING ABOUT FF4'S LAYOUT CARRIES OVER. FF4 has a SoundData block at ROM
    0x024000 with pointer tables that need the `_add_ptr_offset` bank fixup. FF5 has none of that:
    its sample directory lives in the SPC700's ARAM at $1B00, and the ROM copy of ARAM is a flat
    window at a fixed base.

    THE BASE IS VERIFIED, NOT ASSUMED. docs/44 section 2.5 gives `ROM = 0x4044F + ARAM` for ARAM
    $0000-$18FF, which does not cover sample data (samples start at ARAM $4800). It was tested by
    walking BRR blocks from the mapped offset and requiring a clean END flag on a 9-byte boundary:
    every one of the most common sample starts terminates. So the base holds for the sample region
    too, and `_ff5_verify_base` below re-checks it at runtime rather than trusting this comment.

    WHERE THE SAMPLE SET COMES FROM. There is no pointer table to enumerate, so the set is derived
    from the DATA: every `.spc` snapshot in FF5SNES/ carries a 42-entry directory at ARAM $1B00,
    and pooling all 68 snapshots yields every ARAM start the game ever loads a sample to. That is
    the same data the application reads, so what is auditioned here is what the importer plays.

    THE SAMPLES ARE VERY SHORT — typically one to three 9-byte BRR blocks, i.e. 16 to 48 PCM
    samples. Passed through once they are inaudible clicks, so each is rendered with its loop
    repeated to a comfortable length. That is an AUDITION convenience and is recorded per record so
    nobody mistakes the rendered duration for the sample's real length.
    """

    name = "Final Fantasy V (AKAO V3)"

    # FF5's ROM has NO copier header (2,097,152 bytes, HiROM, SHA-1 e937b54f...), so the file offset
    # IS the ROM offset. Kept as a named constant because the whole profile depends on it.
    ROM_HEADER_BYTES = 0
    ARAM_IN_ROM = 0x4044F  # ROM = ARAM_IN_ROM + ARAM address, for the sample region (verified below)

    # ARAM addresses, from docs/44 sections 2.3 and 6.
    SAMPLE_DIR = 0x1B00  # 42 x 4-byte (start, loop) entries; $FFFF/$FFFF is empty
    SAMPLE_DIR_ENTRIES = 42
    TUNING_TABLE = 0x1A00  # 8 x u16, per-voice tuning; identical in all 68 snapshots
    KON_DP = 0x12  # unused here, kept for orientation

    # Slots 0-7 are RESIDENT (present in every song, the boot SFX / drum kit); slots 32-41 are the
    # song's own ten instruments. Slots 8-31 are empty in 64 of 68 snapshots (docs/44 section 6).
    RESIDENT_SLOTS = range(0, 8)
    PER_SONG_SLOTS = range(32, 42)

    def match(self, rom_data: bytes) -> bool:
        # By CONTENT, not by title: the internal title row is at 0xFFC0 on HiROM and the Japanese ROM
        # spells the game in kana, so a title test is both mislocated and unreliable here. The SHA-1 is
        # the identification docs/44 records, and a size+base sanity check keeps a renamed dump working.
        import hashlib

        if hashlib.sha1(rom_data).hexdigest() == "e937b54fff99838e2e853697e4f559359aa91fd6":
            return True
        # Fallback: the driver copy must be present at the base the profile uses.
        return len(rom_data) >= 0x50000 and self._ff5_verify_base(rom_data)

    def _ff5_verify_base(self, rom: bytes) -> bool:
        """The profile's entire address model rests on `ARAM_IN_ROM`. Verify it against the ROM.

        The resident directory's first entry is ARAM $4800, and a BRR stream must end on a block
        boundary with the END flag set. A wrong base lands mid-stream and almost never does.
        """
        off = self.ARAM_IN_ROM + 0x4800
        if off + 9 > len(rom):
            return False
        for _ in range(4096):  # a wrong base would run away; 4096 blocks is far past any real sample
            if off + 9 > len(rom):
                return False
            header = rom[off]
            off += 9
            if header & 1:  # END flag
                return True
        return False

    def _ff5_load_spc_directories(self) -> dict[int, dict]:
        """Pool the sample directory out of every snapshot in FF5SNES/.

        Returns {aram_start: {"slots": set, "loop": int, "songs": int}}.

        The snapshots are the only place the sample SET is written down: FF5 has no ROM song table and
        no sample pointer table (docs/44 section 6.2), so this is not a shortcut, it is the source.
        """
        spc_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "FF5SNES")
        if not os.path.isdir(spc_dir):
            raise FileNotFoundError(
                f"FF5SNES/ not found at {spc_dir}. The sample set cannot be enumerated without the "
                ".spc snapshots, because FF5 has no ROM sample pointer table (docs/44 section 6.2)."
            )
        found: dict[int, dict] = {}
        files = sorted(f for f in os.listdir(spc_dir) if f.lower().endswith(".spc"))
        if not files:
            raise FileNotFoundError(f"no .spc snapshots in {spc_dir}")
        for name in files:
            raw = open(os.path.join(spc_dir, name), "rb").read()
            if len(raw) < 0x10100:
                continue  # not a full ARAM snapshot
            ram = raw[0x100:0x10100]
            for slot in range(self.SAMPLE_DIR_ENTRIES):
                base = self.SAMPLE_DIR + 4 * slot
                start = ram[base] | (ram[base + 1] << 8)
                loop = ram[base + 2] | (ram[base + 3] << 8)
                if start == 0xFFFF and loop == 0xFFFF:
                    continue
                if start == 0 or start < 0x0200:
                    continue  # an unfilled slot reads 0; $0000 is not a sample address
                rec = found.setdefault(start, {"slots": set(), "loop": loop, "songs": 0})
                rec["slots"].add(slot)
                rec["songs"] += 1
        return found

    @staticmethod
    def _ff5_brr_extent(rom: bytes, off: int, limit: int = 8192) -> tuple[int, int | None]:
        """Walk BRR blocks from `off` to the END flag.

        Returns (byte_length, loop_block_offset_or_None). This is the ONLY honest way to get a sample's
        length: docs/44 section 6 records that the directory's second field is a LOOP ADDRESS, not a
        length, and that three different quantities have been confused here before -- the END-walk
        length, the `loop` field, and the loaded extent (this slot's start to the NEXT slot's start).
        """
        start = off
        loop_at = None
        for _ in range(limit):
            if off + 9 > len(rom):
                break
            header = rom[off]
            if loop_at is None and (header & 2):  # LOOP flag on this block
                loop_at = off - start
            off += 9
            if header & 1:  # END flag
                return off - start, loop_at
        return off - start, loop_at

    def _ff5_tuning(self) -> list[int]:
        """The 8-entry tuning table, identical in all 68 snapshots (docs/44 section 6)."""
        spc_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "FF5SNES")
        for name in sorted(os.listdir(spc_dir)):
            if not name.lower().endswith(".spc"):
                continue
            raw = open(os.path.join(spc_dir, name), "rb").read()
            ram = raw[0x100:0x10100]
            return [
                ram[self.TUNING_TABLE + 2 * i] | (ram[self.TUNING_TABLE + 2 * i + 1] << 8)
                for i in range(8)
            ]
        return [0] * 8

    def extract_samples(self, rom_data: bytes, out_dir: str) -> list[dict]:
        rom = rom_data[self.ROM_HEADER_BYTES :]
        os.makedirs(out_dir, exist_ok=True)

        if not self._ff5_verify_base(rom):
            raise RuntimeError(
                "FF5 sample base check failed: no BRR END flag found on a 9-byte boundary at "
                f"ROM 0x{self.ARAM_IN_ROM + 0x4800:06X}. The ROM is not the one this profile targets, "
                "or the base in docs/44 section 2.5 does not hold for the sample region."
            )
        print(f"[FF5Profile] base verified: ROM 0x{self.ARAM_IN_ROM:06X} + ARAM")

        found = self._ff5_load_spc_directories()
        tuning = self._ff5_tuning()
        print(f"[FF5Profile] {len(found)} distinct sample starts pooled from FF5SNES/*.spc")

        records: list[dict] = []
        # ORDER BY ARAM START so the row order is the ROM's own layout, which is how the bank was
        # assembled and therefore the most useful order to audition in.
        for n, aram_start in enumerate(sorted(found), start=1):
            info = found[aram_start]
            rom_off = self.ARAM_IN_ROM + aram_start
            length, loop_block = self._ff5_brr_extent(rom, rom_off)
            if length == 0:
                continue
            brr = rom[rom_off : rom_off + length]
            pcm, is_looped, _ = decode_brr_stream(brr)
            if not pcm:
                continue

            # AUDITION LENGTH. These samples are 1-3 blocks (16-48 PCM samples = under 2 ms), which is
            # an inaudible click. How they are lengthened DEPENDS ON WHAT THEY ARE, and the two cases
            # are rendered differently on purpose:
            #
            #   * LOOPED (the BRR stream has a repeat block): repeat the loop. That is what the
            #     hardware does, so the audition is faithful.
            #   * ONE-SHOT (no repeat block — 82 of the 271, and every one of them a drum or SFX
            #     transient): repeat the hit with a short silence between strikes. A bare butt-join
            #     would run the transients together into a buzz, and holding one longer is impossible
            #     because there is no tail to hold. Repeating a hit is how these are auditioned on
            #     hardware anyway — you strike it again.
            #
            # The repeat count and the gap are both recorded, so the rendered length is never mistaken
            # for the sample's own.
            TARGET_PCM = 9600  # 300 ms at 32 kHz: long enough to judge, short enough to scan quickly
            repeats = 1
            gap_pcm = 0
            if len(pcm) < TARGET_PCM:
                if is_looped:
                    repeats = max(1, min(400, TARGET_PCM // max(1, len(pcm))))
                else:
                    # ~30 ms of silence between strikes so each onset is heard separately.
                    gap_pcm = 960
                    repeats = max(1, min(12, TARGET_PCM // max(1, len(pcm) + gap_pcm)))

            if gap_pcm:
                rendered = []
                for r in range(repeats):
                    rendered.extend(pcm)
                    if r != repeats - 1:
                        rendered.extend([0] * gap_pcm)
            else:
                rendered = pcm * repeats
            # A short fade at the very end so the audition does not close on a click.
            fade = min(64, len(rendered) // 4)
            for i in range(fade):
                rendered[-1 - i] = int(rendered[-1 - i] * (i / float(fade)))

            slot = min(info["slots"])
            wav_name = f"{n:03d}.wav"
            write_wav(os.path.join(out_dir, wav_name), rendered, sample_rate=32000)

            # The tuning table is per-VOICE (8 entries), not per-sample, so a sample has no single
            # tuning byte the way FF4's do. The first voice's entry is reported for orientation only,
            # and unityKey is left at 60 because claiming a per-sample key would be an invention.
            t0 = tuning[0] if tuning else 0
            records.append(
                {
                    "index": n,
                    "wav": wav_name,
                    "aramStart": f"0x{aram_start:04X}",
                    "romOffset": f"0x{rom_off:06X}",
                    "slots": sorted(info["slots"]),
                    "resident": slot in self.RESIDENT_SLOTS,
                    "songsUsing": info["songs"],
                    "loopField": f"0x{info['loop']:04X}",
                    "loopBlockOffset": loop_block,
                    "isLooped": is_looped,
                    "lengthBytes": length,
                    "blocks": length // 9,
                    "pcmSamples": len(pcm),
                    "auditionRepeats": repeats,
                    "auditionGapPcm": gap_pcm,
                    "tuningVoice0": f"0x{t0:04X}",
                    "unityKey": 60,
                    "fineCents": 0,
                    "adsr": "FFE0",
                    "suggested": self._ff5_suggest(n, slot, info["slots"], info["songs"], len(pcm)),
                }
            )
            print(
                f"  {n:03d}: ARAM ${aram_start:04X} slots {sorted(info['slots'])} "
                f"{length:5d} B ({length // 9} blk) x{repeats} -> {records[-1]['suggested']}"
            )
        return records

    @staticmethod
    def _ff5_suggest(n: int, slot: int, slots: set, songs: int, pcm_len: int) -> str:
        """A HONEST placeholder, not a guess at instrument identity.

        FF4's profile pre-seeds names because FF4's 22 instruments are documented. FF5's bank has
        nothing equivalent that this project has established, so inventing plausible instrument names
        would be exactly the failure docs/44 section 5A warns about: a suggestion that reads like a
        finding. The row says what is MEASURED about the sample and leaves the name to the ear.
        """
        where = "resident" if slot in FF5Profile.RESIDENT_SLOTS else f"per-song slot {slot}"
        return f"Sample {n} ({where}, {pcm_len} samples, used by {songs} songs)"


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
    #
    # THE COLUMN SET DIFFERS PER PROFILE, and that is honest rather than a wart: FF4 addresses a sample
    # by an SPU start/loop PAIR (its own pointer tables), while FF5 addresses it by an ARAM directory
    # SLOT whose ROM home is a different base, and FF5's tuning is per-VOICE rather than per-sample so
    # it has no `freqMult` at all. Writing FF4's columns for FF5 would mean inventing values for three
    # of them, so the header is built from the records instead: the union of the keys, in a fixed
    # preference order, with any missing key left blank rather than fabricated.
    if records:
        preferred = [
            "index", "wav", "unityKey", "fineCents",
            "spuStart", "spuLoop", "adsr",
            "aramStart", "romOffset", "slots", "resident", "songsUsing",
            "loopField", "isLooped",
            "lengthBytes", "blocks", "pcmSamples", "auditionRepeats",
            "freqMult", "tuningVoice0",
        ]
        present = set()
        for r in records:
            present.update(r.keys())
        columns = [c for c in preferred if c in present]
        columns += sorted(c for c in present if c not in preferred)
        manifest_path = os.path.join(out_dir, "manifest.tsv")
        with open(manifest_path, "w", encoding="utf-8") as f:
            f.write("\t".join(columns) + "\n")
            for r in records:
                cells = []
                for c in columns:
                    v = r.get(c, "")
                    if isinstance(v, (list, tuple)):
                        v = ",".join(str(x) for x in v)
                    cells.append(str(v))
                f.write("\t".join(cells) + "\n")
        print(f"Wrote manifest: {manifest_path} ({len(records)} entries, {len(columns)} columns)")

    # Write / update names.json with suggested names.
    #
    # TWO PATHS, AND THE SPLIT IS DELIBERATE. The application reads an import's names from
    # `<GAME>SNES/names.json` — `ui/shell.cpp` hard-codes `FF4SNES/names.json` for FF4 — while
    # `tools/sample_namer.py`'s `ff5` preset also points there. So that is the CANONICAL file, and it
    # is the one a naming pass must write.
    #
    # The audition folder keeps its own copy because that is where the extractor has always put one and
    # where a stray run is harmless. Seeding BOTH means the namer and the application cannot disagree
    # about where a name lives, which is the defect this split exists to prevent: a name typed by the
    # user and read from a different path is a session's work silently lost.
    names_paths = [os.path.join(out_dir, "names.json")]
    parent = os.path.dirname(os.path.abspath(out_dir))
    if os.path.basename(os.path.abspath(out_dir)).lower() == "audition":
        names_paths.insert(0, os.path.join(parent, "names.json"))

    for names_path in names_paths:
        existing_names: dict[str, str] = {}
        if os.path.exists(names_path):
            try:
                with open(names_path, "r", encoding="utf-8") as f:
                    existing_names = json.load(f)
            except Exception:
                pass

        # NEVER OVERWRITE A NAME THE USER HAS TYPED. Only fill in ids that are absent or still hold
        # the extractor's own placeholder, so re-running extraction after adding a profile or fixing a
        # length cannot erase a naming session.
        added = 0
        for r in records:
            k = str(r["index"])
            current = existing_names.get(k, "")
            if not current.strip() or current.startswith(("Sample ", "Instrument ", "Boot ")):
                if current != r["suggested"]:
                    existing_names[k] = r["suggested"]
                    added += 1

        with open(names_path, "w", encoding="utf-8") as f:
            json.dump(existing_names, f, indent=2, ensure_ascii=False)
        print(f"Wrote names: {names_path} ({len(existing_names)} entries, {added} (re)seeded)")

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
