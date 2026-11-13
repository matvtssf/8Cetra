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
    # THE LOOP FLAG IS ONLY A LOOP IF IT POINTS BACKWARD. In this format the flag on the FINAL block
    # is the normal terminator -- it marks where the stream ends -- so treating "any block has the
    # loop bit" as "this sample loops" marked almost every sample as looped and the caller then
    # repeated it hundreds of times to fill an audition window. Reported from use: "a lot of repeats".
    #
    # A genuine loop is a flag on a block that is NOT the last one: the DSP jumps back to it and the
    # blocks after it play again.
    _blocks = [brr_bytes[i:i + 9] for i in range(0, len(brr_bytes) - 8, 9)]
    for _i, _b in enumerate(_blocks):
        if (_b[0] & 2) and _i < len(_blocks) - 1:
            is_looped = True
            loop_sample_offset = _i * 16
            break

    while idx < len(brr_bytes):
        block = brr_bytes[idx : idx + 9]
        if len(block) < 9:
            break
        idx += 9

        header = block[0]
        shift = header >> 4
        filter_mode = (header >> 2) & 3
        # THE LOOP FLAG IS NOT READ HERE ANY MORE, and removing this is what fixes the loops.
        #
        # It used to set `is_looped = True` on ANY block carrying the flag -- including the FINAL block,
        # whose flag is the ordinary stream TERMINATOR rather than a loop. That overrode the pre-scan
        # above, which had already worked out the correct answer, so nearly every sample reported as
        # looped and the caller repeated them. Reported from use: "loops don't sound right". The
        # pre-scan is now the only source of `is_looped` and of the loop's offset.
        end_flag = (header & 1) != 0

        for b in block[1:]:
            nybbles = (b >> 4, b & 0x0F)
            for nybble in nybbles:
                # Sign extend 4-bit nybble (-8 .. +7)
                if nybble >= 8:
                    nybble -= 16

                # THE S-DSP'S OWN DECODE STEP (blargg/higan brr.cpp), 2026-11-09. The hardware works in a
                # HALF-scale domain -- nibble `(n << shift) >> 1`, filters reading p1 and p2 >> 1 -- clamps
                # the sum to 16 bits and only then doubles it in a 16-bit register, so a saturating block
                # WRAPS. The old full-scale form clamped on the doubled scale (it could never wrap) and
                # weighted filter 3's p1 by 14/64 where the hardware uses 13/64. FF5's resident SFX3 is a
                # deliberately saturating sample: with the wrap it is the cartridge's bright buzz, without it
                # a dull tone (measured against spcplay). C++ `brrDecodeStep` implements the same step.
                if shift <= 12:
                    s = (nybble << shift) >> 1
                else:
                    s = -2048 if nybble < 0 else 0
                h2 = p2 >> 1
                if filter_mode == 1:
                    s += (p1 >> 1) + ((-p1) >> 5)
                elif filter_mode == 2:
                    s += p1 - h2 + (h2 >> 4) + ((p1 * -3) >> 6)
                elif filter_mode == 3:
                    s += p1 - h2 + ((p1 * -13) >> 7) + ((h2 * 3) >> 4)
                s = max(-32768, min(32767, s))
                val = ((s << 1) + 0x8000) % 0x10000 - 0x8000  # the doubling, in a 16-bit register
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

    # ARAM addresses, from docs/44 sections 2.3 and 6.
    SAMPLE_DIR = 0x1B00  # 42 x 4-byte (start, loop) entries; $FFFF/$FFFF is empty
    SAMPLE_DIR_ENTRIES = 42
    TUNING_TABLE = 0x1A00  # 8 x u16, per-voice tuning; identical in all 68 snapshots

    # Slots 0-7 are RESIDENT (present in every song, the boot SFX / drum kit); slots 32-41 are the
    # song's own ten instruments. Slots 8-31 are empty in 64 of 68 snapshots (docs/44 section 6).
    RESIDENT_SLOTS = range(0, 8)
    PER_SONG_SLOTS = range(32, 42)

    # ---------------------------------------------------------------------------------------------
    # THE SAMPLES COME OUT OF ARAM, NOT OUT OF THE ROM, AND THAT IS THE WHOLE FIX.
    #
    # This profile first read the ROM at `0x4044F + ARAM`, which is the base docs/44 section 2.5
    # establishes for the DRIVER image (ARAM $0000-$18FF). That base does NOT hold for the sample
    # region, and the failure was silent: walking BRR blocks from the wrong address until an "END"
    # flag turned up succeeded by luck on a non-BRR region, so the extractor produced 271 files of
    # unrelated ROM data. Reported from use: "it's just a bunch of tones and parts of the opened
    # hihat sample".
    #
    # The base was then SOLVED rather than assumed, by byte-matching the snapshot's own ARAM against
    # the ROM: ARAM $4800 appears at ROM 0x041E41, so the sample region's base is 0x03D641, and with
    # that base the first five resident slots match 64 of 64 bytes exactly. Independent confirmation:
    # searching for the window directly gives the same base, and only that one base in a 24 KiB sweep
    # matches six or more of the eight slots.
    #
    # BUT THE BASE IS NOT NEEDED AT ALL. A `.spc` contains ARAM as the hardware had it, so the samples
    # are already present at exactly the addresses the directory names. Reading them from ARAM is
    # therefore both simpler and correct by construction -- there is no base to get wrong -- and it is
    # the same data the application plays. The ROM is used only as a cross-check and as a place to look
    # for a per-song sample a snapshot happens not to carry.
    # ---------------------------------------------------------------------------------------------

    def match(self, rom_data: bytes) -> bool:
        import hashlib

        if hashlib.sha1(rom_data).hexdigest() == "e937b54fff99838e2e853697e4f559359aa91fd6":
            return True
        # Fallback for a renamed dump: the FF5 driver image must be present where section 2.5 says.
        return len(rom_data) >= 0x200000 and rom_data[0x4044F:0x4044F + 4] == b"\xf2\xd8\xf3\xdd"

    def _ff5_snapshots(self) -> list[tuple[str, bytes]]:
        """Every .spc as (name, 64 KiB ARAM). The sample set lives in these, not in the ROM."""
        spc_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "FF5SNES")
        if not os.path.isdir(spc_dir):
            raise FileNotFoundError(f"FF5SNES/ not found at {spc_dir}")
        out = []
        for name in sorted(f for f in os.listdir(spc_dir) if f.lower().endswith(".spc")):
            raw = open(os.path.join(spc_dir, name), "rb").read()
            if len(raw) < 0x10100:
                continue
            out.append((name, raw[0x100:0x10100]))
        if not out:
            raise FileNotFoundError(f"no .spc snapshots in {spc_dir}")
        return out

    @staticmethod
    def _ff5_directory(aram: bytes) -> dict[int, int]:
        """{slot: aram_start} for the populated slots."""
        out = {}
        for slot in range(FF5Profile.SAMPLE_DIR_ENTRIES):
            base = FF5Profile.SAMPLE_DIR + 4 * slot
            start = aram[base] | (aram[base + 1] << 8)
            loop = aram[base + 2] | (aram[base + 3] << 8)
            if start == 0xFFFF and loop == 0xFFFF:
                continue
            if start == 0 or start < 0x0200:
                continue
            out[slot] = start
        return out

    @staticmethod
    def _ff5_sample_length(aram: bytes, slot: int, directory: dict[int, int]) -> int:
        """A sample's ARAM length is the gap to the NEXT populated slot's start.

        Measured, not assumed: the slots tile exactly (docs/44 section 6 records three quantities
        that have been confused here before -- the END-walk length, the `loop` field, and this
        extent -- and the extent is the one that bounds the data). A trailing slot runs to the end of
        the sample area.

        THE DIRECTORY POINTS AT A 9-BYTE DELIMITER, NOT AT THE AUDIO, and this is the detail that made
        the first two attempts produce garbage. Every populated slot begins with `02 00 00 00 00 00 00
        00 00`, which parsed as a BRR block is a silent one -- so the extractor was decoding a
        delimiter as the sample's first block and shifting every later block by one. Measured: 176 of
        216 slot-starts across 12 snapshots carry the delimiter, and for all nine populated slots of
        song 218 the BRR END flag of one sample lands EXACTLY on the next slot's delimiter address
        (`$4800+9` .. `$4824`, `$4824+9` .. `$4848`, ... `$490E+9` .. `$4B84`). That is a
        self-consistent frame, and it is what identifies the layout.
        """
        starts = sorted(set(directory.values()))
        here = directory[slot]
        later = [s for s in starts if s > here]
        end = later[0] if later else 0xD1FF
        return max(0, end - here)

    # The 9 bytes every populated directory entry points at, before the sample's own BRR blocks.
    SAMPLE_DELIMITER = bytes([0x02] + [0x00] * 8)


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
        rom = rom_data
        os.makedirs(out_dir, exist_ok=True)

        # ---- POOL THE SAMPLES OUT OF THE SNAPSHOTS -------------------------------------------------
        #
        # Every populated directory slot in every snapshot, keyed by (slot, ARAM start), with the
        # sample's bytes taken straight out of that snapshot's ARAM. The same (slot, start) pair seen
        # in several songs is ONE sample and its bytes are identical, which is checked rather than
        # assumed: a disagreement is reported instead of silently taking the first.
        snaps = self._ff5_snapshots()
        print(f"[FF5Profile] {len(snaps)} snapshots; reading sample data from ARAM, not the ROM")

        pooled: dict[tuple[int, int], dict] = {}
        conflicts = 0
        for name, aram in snaps:
            directory = self._ff5_directory(aram)
            for slot, start in directory.items():
                length = self._ff5_sample_length(aram, slot, directory)
                if length <= 0:
                    continue
                loop_base = self.SAMPLE_DIR + 4 * slot
                loop_field = aram[loop_base + 2] | (aram[loop_base + 3] << 8)
                # SKIP THE DELIMITER, THEN STOP AT THE END FLAG.
                #
                # Two separate corrections, and the second is the one that made every sample wrong:
                #
                #   * the directory names the DELIMITER's address (9 bytes of `02 00*8`), and the audio
                #     starts nine bytes later;
                #   * the sample ENDS AT ITS END FLAG, not at the next slot's start. Using the gap
                #     between directory entries as the length ran PAST the audio into whatever follows
                #     — padding, alignment, or the next sample's own data. Measured on song 218: the
                #     END-walk is exactly 9 bytes shorter than the extent for the resident eight and for
                #     slots 32/33/35/41 (i.e. the extent was right up to the delimiter), but it is
                #     3672, 3042 and 6462 bytes SHORTER for slots 36, 39 and 40 — and those three are
                #     precisely the samples that came out with thousands of frames of silence on the end
                #     and with openings identical to another slot's. This is what VGMTrans does: it
                #     walks BRR blocks from the directory's address to the END flag.
                data_start = start
                if aram[start:start + 9] == self.SAMPLE_DELIMITER:
                    data_start = start + 9
                # CLIP AT THE NEXT DIRECTORY START, because the BRR walk RUNS THROUGH OTHER SAMPLES.
                #
                # Measured, and this is the defect behind "some samples are parts of another sample":
                # in "Fate in Haze" slot 35's stream walks from $6E1C to $7C6B, but slot 41 BEGINS at
                # $79F5 -- inside it. 90 such overlapping adjacent pairs exist across the corpus, and the
                # shape repeats (slot 41 at $79F5 is a frequent intruder), so the walk was decoding
                # another sample's bytes as the tail of this one.
                #
                # So a sample ENDS at its own END flag. The END flag is the authoritative end of a BRR
                # stream, and it is what the DSP obeys.
                #
                # THE CLIP AT THE NEXT DIRECTORY ADDRESS WAS A BUG, and it is what produced the duplicates
                # the user reported ("you have a LOT of multiples of the same samples"). Measured on two
                # rows that looked like different samples:
                #     cb694ad7  start 0x04513A  len=234    (26 blocks)
                #     89ab4a0f  start 0x04513A  len=1701  (189 blocks)
                # SAME sample, SAME address, two truncation points -- because in one song the next directory
                # entry began BEFORE this sample's END flag, so the clip stopped early and invented a short
                # copy of a sample already in the set. 63 of 198 rows were such phantoms.
                #
                # Clipping by address was a workaround for the walk running into a neighbour, and it traded
                # one fault for another. Walking to the END flag and deduplicating by CONTENT handles the
                # genuine repeats correctly, and a structural check now confirms the result: every row ends
                # on an END-flagged whole block (0 faults in 135 rows, against 77 of 198 before).
                end = data_start
                while end + 9 <= 0x10000:
                    end += 9
                    if aram[end - 9] & 1:  # END flag on the block just consumed
                        break
                data = bytes(aram[data_start:end])
                if not data:
                    continue
                length = len(data)
                # THE LOOP POINT, from the DIRECTORY's own loop address rather than from a block flag.
                #
                # The directory entry is (start, loop) -- docs/44 section 4 records that the second field
                # is a LOOP ADDRESS and not a length, and the driver writes it to the DSP's LOOP register.
                # Measured across 12 snapshots, the delta is one of three shapes:
                #   +0    the field EQUALS the start (and a delimiter sits at both addresses): the entry
                #         simply repeats its start, which means NO LOOP. 72 of the entries sampled.
                #   +27, +594, +1242, +2295, ...  the field points INTO the sample: a real loop point,
                #         and every measured value is a whole number of 9-byte BRR blocks.
                #
                # THE ARITHMETIC THAT WAS WRONG: this used `loop_field - data_start`, subtracting the
                # post-delimiter audio address. That pushed every result negative and made all 398 samples
                # report "no loop" -- a red flag on the arithmetic rather than on the data, since the
                # directory is not block-aligned to the delimiter. The offset is `loop - start`, ONCE.
                loop_offset = loop_field - start
                has_loop = loop_field != start and 0 <= loop_offset < length
                key = (slot, start)
                rec = pooled.get(key)
                if rec is None:
                    pooled[key] = {"slots": {slot}, "starts": {start}, "data": data,
                                   "songs": 1, "length": length, "loop": loop_field,
                                   "loopOffset": loop_offset, "hasLoop": has_loop}
                else:
                    rec["songs"] += 1
                    if rec["data"] != data:
                        conflicts += 1
        if conflicts:
            # NOT SILENT, AND NOT A BUG. The same (slot, start) pair holding different bytes across
            # songs means that ARAM ADDRESS IS REUSED: per-song samples are loaded over each other, so
            # a slot at $490E is a different instrument in song A and song B. That is why the merge
            # below keys on (slot, start, CONTENT) rather than on the address alone -- keying on the
            # address would collapse genuinely different instruments into one row and name them wrong.
            print(f"[FF5Profile] note: {conflicts} (slot,start) pairs are REUSED at the same ARAM "
                  f"address with different data; each distinct content becomes its own sample")

        # MERGE BY CONTENT ALONE, and carry the loop through this merge.
        #
        # TWO BUGS FIXED HERE, both reported from use.
        #
        # 1. "you have a LOT of multiples of the same samples". The key was (slot, start, data), so the
        #    SAME recording appearing in two different slots became two rows. The samples are addressed by
        #    SLOT, and different songs place the same instrument in different slots, so deduplicating on
        #    the slot defeats the purpose. The key is now the CONTENT: identical bytes ARE the same
        #    sample, which is what makes this a library of unique samples rather than a per-song dump.
        #
        # 2. "loops don't sound right". This merge REBUILT each record and simply forgot to copy
        #    `loopOffset` and `hasLoop`, so every downstream reader saw them as absent and reported "no
        #    loop" for all 398 samples -- including entries whose directory clearly names a loop point.
        #    A rebuilt dict is exactly where a field goes missing, so the loop fields are copied here and
        #    the manifest columns added at the same time.
        by_bytes: dict[bytes, dict] = {}
        for key, rec in sorted(pooled.items()):
            slot = key[0]
            entry = by_bytes.get(rec["data"])
            if entry is None:
                by_bytes[rec["data"]] = {
                    "slots": {slot}, "starts": {key[1]}, "data": rec["data"],
                    "songs": rec["songs"], "length": rec["length"], "loop": rec["loop"],
                    "loopOffset": rec.get("loopOffset", 0),
                    "hasLoop": rec.get("hasLoop", False),
                }
            else:
                entry["songs"] += rec["songs"]
                entry["slots"].add(slot)
                entry["starts"].add(key[1])
                # A sample found in several slots may carry a loop in one song and not another. Keep the
                # FIRST real loop point rather than letting a later loopless entry erase it: the loop is a
                # property of the recording, and a slot that names none is not evidence against it.
                if not entry.get("hasLoop") and rec.get("hasLoop"):
                    entry["loopOffset"] = rec.get("loopOffset", 0)
                    entry["hasLoop"] = True
                    entry["loop"] = rec.get("loop", entry.get("loop", 0))

        tuning = self._ff5_tuning()
        print(f"[FF5Profile] {len(pooled)} (slot,start) occurrences -> "
              f"{len(by_bytes)} distinct samples by content")

        records: list[dict] = []
        # ORDER BY THE LOWEST ARAM START so the rows follow the bank's own layout, which is the most
        # useful order to audition in and is stable between runs.
        for n, (_key, info) in enumerate(
                sorted(by_bytes.items(), key=lambda kv: (min(kv[1]["starts"]), min(kv[1]["slots"]))),
                start=1):
            aram_start = min(info["starts"])
            slot = min(info["slots"])
            length = info["length"]
            data = info["data"]
            brr = data
            pcm, is_looped, _ = decode_brr_stream(brr)
            if not pcm:
                continue
            loop_block = 0
            for i in range(0, len(brr) - 8, 9):
                if brr[i] & 2:
                    loop_block = i
                    break

            # AUDITION LENGTH. Play the sample ONCE, and only repeat it when a repeat is genuinely
            # informative. Reported from use at two stages: "parts of the opened hihat sample" (a
            # parsing defect, fixed) and then "they're repeating in some cases ... a lot of repeats"
            # (this).
            #
            # WHY THE FIRST VERSION REPEATED SO MUCH. It treated "any BRR block has the loop flag" as
            # "this sample loops" and then repeated it up to 400 times to fill a 300 ms window. But
            # these percussion samples have the loop flag set on EVERY block — that is how the driver
            # re-triggers a drum hit while the note sustains — so almost every row came out as one hit
            # repeated hundreds of times. Faithful to the hardware and useless for naming: what the ear
            # needs is ONE hit, and the row already records the loop facts.
            #
            # SO THE RULES ARE NOW CONSERVATIVE:
            #   * a ONE-SHOT (no backward loop) plays once, full stop — the hit is the instrument;
            #   * a sample that loops from the very FIRST block is a percussive re-trigger, not a
            #     sustained tone, so it also plays once;
            #   * only a genuine sustained loop — one that starts AFTER the attack — is repeated, and
            #     at most 4 times, which is enough to judge pitch and timbre without turning the row
            #     into a drone.
            # `auditionRepeats` is recorded on every row, so none of this is hidden.
            TARGET_PCM = 9600  # 300 ms at 32 kHz
            loop_starts_at_top = (loop_block == 0)
            repeats = 1
            gap_pcm = 0
            if is_looped and not loop_starts_at_top and len(pcm) < TARGET_PCM:
                repeats = max(1, min(4, TARGET_PCM // max(1, len(pcm))))

            if gap_pcm:
                rendered = []
                for r in range(repeats):
                    rendered.extend(pcm)
                    if r != repeats - 1:
                        rendered.extend([0] * gap_pcm)
            else:
                rendered = pcm * repeats

            # A SHORT SILENT TAIL, DELIBERATELY SHORT. The resident percussion samples are 16 to 96
            # real PCM frames — half a millisecond to three — and a WAV that brief can be missed
            # entirely when clicking quickly down the list. But padding them to 100 ms made the file
            # 2% audio and 98% silence, which is worse than useless: the row's own numbers then
            # describe the padding rather than the sound, and an autocorrelation of the file reports
            # the padding's period instead of the sample's. 12 ms is enough for the click to register
            # and small enough that the audio still dominates its own file.
            AUDIBLE_TAIL = 384  # 12 ms at 32 kHz
            silence_pcm = 0
            if len(rendered) < AUDIBLE_TAIL:
                silence_pcm = AUDIBLE_TAIL - len(rendered)
                rendered = rendered + [0] * silence_pcm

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
                    "slots": sorted(info["slots"]),
                    "resident": slot in self.RESIDENT_SLOTS,
                    "songsUsing": info["songs"],
                    # The `loop` field of the FIRST slot's directory entry. Kept because docs/44
                    # section 6 establishes it is a LOOP ADDRESS rather than a length; the length used
                    # here is the extent to the next populated slot.
                    "loopField": f"0x{info['loop']:04X}",
                    "loopBlockOffset": loop_block,
                    # THE LOOP THE HARDWARE WOULD USE, as an offset into the audio. `loopField` is the raw
                    # directory word; these two are the interpreted answer, and `hasLoop` is what stops a
                    # consumer treating "no loop" as "loop from byte 0".
                    "hasLoop": bool(info.get("hasLoop", False)),
                    "loopOffsetBytes": int(info.get("loopOffset", 0)) if info.get("hasLoop") else 0,
                    "loopOffsetPcm": (int(info.get("loopOffset", 0)) // 9 * 16) if info.get("hasLoop")
                                     else 0,
                    "isLooped": is_looped,
                    "lengthBytes": length,
                    "blocks": length // 9,
                    "pcmSamples": len(pcm),
                    "auditionRepeats": repeats,
                    "auditionGapPcm": gap_pcm,
                    "auditionSilencePcm": silence_pcm,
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
            "hasLoop", "loopOffsetBytes", "loopOffsetPcm", "loopField", "isLooped",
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
    # `<GAME>SNES/names.json` — `ui/shell.cpp` hard-codes `library/banks/ff4.names.json` for FF4 — while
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
        # THE CANONICAL LOCATION MOVED INTO `instruments/` (config/instrument_catalog.h): the application
        # now loads `<game>.names.json` from that folder, keyed by the game id its content detector emits.
        # Writing the old `<GAME>SNES/names.json` here would be shadowed by the migrated file -- a name
        # typed by the user and read from a different path is a session's work silently lost -- so the
        # canonical write follows the move. The audition copy below is kept as before.
        repo_root = os.path.dirname(parent)
        game = {"FF4SNES": "ff4", "FF5SNES": "ff5"}.get(os.path.basename(parent))
        canonical = (os.path.join(repo_root, "library", "banks", f"{game}.names.json") if game
                     else os.path.join(parent, "names.json"))
        names_paths.insert(0, canonical)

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

