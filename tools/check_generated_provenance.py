#!/usr/bin/env python3
"""Check that every tracked generated header still matches its generator (audit 04 B-08).

WHY THIS EXISTS. Eight generated headers are committed because regenerating them needs copyrighted fixtures
the repository must not contain. Nothing detected a generator being edited without regenerating its header,
which is the trap the locale table already had (B-05). This gate records a digest of the GENERATOR SOURCE in
the header itself and fails when the two disagree.

WHAT IT CAN AND CANNOT SEE. It sees "the generator changed but the checked-in header did not" - the common
staleness mistake. It CANNOT see fixture content changing, because the fixtures are not in the repository;
that is why the generated tables carry their own provenance notes about which ROM/snapshots produced them.

WORKFLOW after editing a generator:
    python tools/check_generated_provenance.py --write   # re-stamp the headers
    git add the header(s) and the generator; commit them together.

Exit 0 = every provenance line matches; 1 = stale or missing; 2 = bad usage/IO.
"""
import hashlib
import io
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PREFIX = "// GENERATED-PROVENANCE generator-sha256="

MAPPING = {
    "core/include/akseq/codec/snes/ff5_rom_songs_generated.h":
        ["tools/make_ff5_table.py", "tools/make_ff5_rom_songs.py"],
    "core/include/akseq/codec/snes/ff5_rom_verified_generated.h":
        ["tools/make_ff5_verified.py"],
    "core/include/akseq/codec/snes/ff5_sample_library_generated.h":
        ["tools/make_ff5_sample_library.py"],
    "core/include/akseq/codec/snes/ff5_slot_map_generated.h":
        ["tools/make_ff5_slot_map.py"],
    # THE FF4 CARTRIDGE SAMPLE CONTENT IDS: one (length, FNV-1a 64) key per instrument sample (ids 1..22),
    # so the `.spc` bank builder can recover WHICH cartridge sample each of the driver's `$1F00` records
    # holds - the join that lets an FF4 snapshot row carry the game's own name instead of `Sample NN`.
    "core/include/akseq/codec/snes/ff4_sample_content_ids_generated.h":
        ["tools/make_ff4_sample_content_ids.py"],
    "core/include/akseq/codec/snes/ff6_rom_songs_generated.h":
        ["tools/make_ff6_rom_songs.py"],
    "core/include/akseq/codec/snes/ff6_sample_library_generated.h":
        ["tools/make_ff6_sample_library.py"],
    "core/include/akseq/codec/snes/ff6_slot_map_generated.h":
        ["tools/make_ff6_slot_map.py"],
    # THE FF6 SAMPLE CONTENT IDS (docs/175 WP-B): one (length, FNV-1a 64) key per library row, over the
    # row's own BRR stream, so the `.spc` name join can recover the library ROW each DIR slot loads when
    # the ID666 title is empty or the snapshot is a union capture. Generated from the manifest and the
    # same content cache the manifest was built from, and hard-verified against each row's sha1.
    "core/include/akseq/codec/snes/ff6_sample_content_ids_generated.h":
        ["tools/make_ff6_sample_content_ids.py"],
    "core/include/akseq/codec/snes/ff6_tuning_generated.h":
        ["tools/make_ff6_tuning.py"],
    # THE CT ROM TABLES: one generator emits both headers (the slot map and the titles come from the same
    # snapshot join), so both are stamped with that one source.
    "core/include/akseq/codec/snes/ct_rom_slot_map_generated.h":
        ["tools/make_ct_rom_slot_map.py"],
    "core/include/akseq/codec/snes/ct_rom_song_titles_generated.h":
        ["tools/make_ct_rom_slot_map.py"],
    # THE CT CONTENT JOIN KEYS (docs/124 section 124.6): one identifier per slot-plan row, derived from the
    # US cartridge fixture plus the committed slot map above, so the import path can find the same payload
    # bytes in a regional revision that moved them (the Japan cartridge inside the CT PSX disc).
    "core/include/akseq/codec/snes/ct_rom_sample_fingerprints_generated.h":
        ["tools/make_ct_rom_sample_fingerprints.py"],
    # THE CT ROM ECHO TABLE: per-song EDL/EFB/EVOL/FIR/EON from the canonical snapshots, so the ROM route
    # stops using one corpus default (80 ms) for every song.
    "core/include/akseq/codec/snes/ct_rom_echo_generated.h":
        ["tools/make_ct_rom_echo.py"],
    # THE CT PER-PROGRAM ENVELOPE TABLE: generated from the slot plan above plus the snapshots, so it
    # shares that join's provenance but not its generator.
    "core/include/akseq/codec/snes/ct_rom_slot_adsr_generated.h":
        ["tools/make_ct_slot_adsr.py"],
    # THE CT RESIDENT SFX SAMPLES (docs/131): the nine DIR-slot rows measured from the Chrono Compendium
    # sound-effect oracle (183 .spc captures in the user's I:\Music Work\SPC\CTSoundFX) and cross-checked
    # byte for byte against the cartridge's resident block at ROM 0x0740B6.
    "core/include/akseq/codec/snes/ct_sfx_samples_generated.h":
        ["tools/make_ct_sfx_samples.py"],
    # THE CT SOUND-EFFECT NAMES (docs/130 section 6): the oracle pack's names (Chrono Compendium, compiled
    # by Dirtie, named by JLukas) joined to the effect table at ROM 0x07430B; the cartridge names none.
    "core/include/akseq/codec/snes/ct_sfx_names_generated.h":
        ["tools/make_ct_sfx_names.py"],
    # THE STREAMED-SAMPLE CAPTURE: one generator bakes the Mesen evidence (scratch/stream/INDEX.json plus
    # the per-fixture survey/focus JSON written by tools/capture_streamed_sample.py) and the .spc fixtures
    # into the table the bank builder joins on. Its hard checks are in the generator, not in this gate.
    "core/include/akseq/codec/snes/streamed_samples_generated.h":
        ["tools/make_streamed_sample_table.py"],
    # THE PSX DISC SONG TITLES (codec/psx/psx_song_titles_generated.h): sequence SHA-256 -> the title the
    # CTPSX / FFAPSX PSF fixtures carry, generated from those gitignored fixtures and consumed by the SNTp
    # ISO detector. Only hashes and title text ship; the fixtures do not.
    "core/include/akseq/codec/psx/psx_song_titles_generated.h":
        ["tools/make_psx_song_titles.py"],
}


def generator_digest(generators):
    h = hashlib.sha256()
    for rel in sorted(generators):
        path = os.path.join(REPO, rel)
        h.update(rel.encode("utf-8") + b"\0")
        with open(path, "rb") as f:
            h.update(f.read())
    return h.hexdigest()


def provenance_line(generators):
    return PREFIX + generator_digest(generators) + " generators=" + ",".join(sorted(generators))


def write_headers():
    for header, generators in MAPPING.items():
        path = os.path.join(REPO, header)
        lines = io.open(path, encoding="utf-8").read().split("\n")
        # Replace an existing line anywhere in the banner, else put it on the second line.
        new = provenance_line(generators)
        for i, line in enumerate(lines[:40]):
            if line.startswith(PREFIX):
                lines[i] = new
                break
        else:
            lines.insert(1, new)
        io.open(path, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
        print("stamped", header)


def check_headers():
    failures = 0
    for header, generators in MAPPING.items():
        path = os.path.join(REPO, header)
        lines = io.open(path, encoding="utf-8").read().split("\n")
        found = next((l for l in lines[:40] if l.startswith(PREFIX)), None)
        want = provenance_line(generators)
        if found is None:
            print("FAIL %s: no provenance line; run --write after regenerating" % header)
            failures += 1
        elif found != want:
            print("FAIL %s: generator source changed since the header was stamped" % header)
            print("     header: %s" % found)
            print("     now:    %s" % want)
            print("     regenerate and re-stamp, then commit the generator and header together")
            failures += 1
        else:
            print("ok   %s" % header)
    return failures


def main(argv):
    if len(argv) != 1 or argv[0] not in ("--write", "--check"):
        print("usage: check_generated_provenance.py --check|--write", file=sys.stderr)
        return 2
    if argv[0] == "--write":
        write_headers()
        return 0
    failures = check_headers()
    print("%d stale or unstamped generated header(s)" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
