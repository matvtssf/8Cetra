"""Resolve the 63-vs-67 gap in the corrected census, and test the totals' scope.

Established so far:
  * track_outcomes: OK 324 + LOOPING 104 + FAILED 108 = 536 = 67 songs x 8 tracks
  * scope: spc_files_total 68, excluded 1 (ff6FierceBattle), songs_all_tracks_clean 45,
    songs_with_some_failure 18
  * and 45 + 18 = 63, NOT 67.

So four songs are classified in the track totals but absent from the song totals. This script
finds them and says which reading is right:
  (a) four songs have ALL EIGHT tracks failed, and the author counted those separately, or
  (b) the song totals are simply wrong, or
  (c) something else.
Reported as a measurement, not a guess.
"""
from __future__ import annotations
from pathlib import Path

import json
import os
import sys
from collections import Counter, defaultdict

ROOT = str(Path(__file__).resolve().parents[3])
CENSUS = os.path.join(ROOT, "scratch", "ff5", "census")


def main() -> None:
    c = json.load(open(os.path.join(CENSUS, "census_corrected.json"), encoding="utf-8"))
    fails = c["failures"]
    sc = c["scope"]
    to = c["track_outcomes"]

    per_song_fail = Counter(f["file"] for f in fails)
    all_files = sorted({f["file"] for f in fails})
    print(f"scope says: 68 files total, 1 excluded -> {sc['spc_files_total'] - len(sc['excluded'])} songs")
    print(f"songs_all_tracks_clean  : {sc['songs_all_tracks_clean']}")
    print(f"songs_with_some_failure : {sc['songs_with_some_failure']}")
    print(f"sum                     : {sc['songs_all_tracks_clean'] + sc['songs_with_some_failure']}"
          f"   (songs in the walk: {sc['spc_files_total'] - len(sc['excluded'])})")
    print()
    print(f"track totals: OK {to['OK']} + LOOPING {to['LOOPING']} + FAILED {to['FAILED']} "
          f"= {to['OK'] + to['LOOPING'] + to['FAILED']}")
    print(f"  / 8 = {(to['OK'] + to['LOOPING'] + to['FAILED']) / 8:.1f} songs")
    print()

    print("SONGS WITH AT LEAST ONE FAILED TRACK, and how many of their 8 tracks failed:")
    full = []
    for name, n in sorted(per_song_fail.items(), key=lambda kv: -kv[1]):
        tag = ""
        if n >= 8:
            tag = "   <== ALL 8 TRACKS FAILED"
            full.append(name)
        print(f"  {n:2d}/8  {name}{tag}")
    print()
    print(f"distinct songs with a failure: {len(per_song_fail)}")
    print(f"songs with ALL EIGHT tracks failed: {len(full)}")
    for n in full:
        print(f"  {n}")
    print()
    print("ARITHMETIC TEST OF READING (a):")
    print(f"  clean {sc['songs_all_tracks_clean']} + some-failure {sc['songs_with_some_failure']}"
          f" + all-failed {len(full)} = "
          f"{sc['songs_all_tracks_clean'] + sc['songs_with_some_failure'] + len(full)}")
    print(f"  songs in the walk = {sc['spc_files_total'] - len(sc['excluded'])}")
    if sc['songs_all_tracks_clean'] + sc['songs_with_some_failure'] + len(full) == \
            sc['spc_files_total'] - len(sc['excluded']):
        print("  => READING (a) IS CORRECT: the four songs are the all-eight-failed ones, and the")
        print("     '45 of 63' denominator counts only songs with a MIXED outcome. The number is")
        print("     consistent, but the document must SAY that or '45 of 63' reads as though four")
        print("     songs vanished.")
    else:
        print("  => READING (a) DOES NOT CLOSE THE GAP. The song-level counts are inconsistent")
        print("     with the track-level counts and one of them is wrong.")
    print()
    print("=" * 78)
    print("DOES `occurrences` INCLUDE BYTES FROM FAILED TRACKS?")
    print("=" * 78)
    op = c["opcodes"]
    keys = sorted({k for e in op.values() for k in e})
    print(f"  fields present on the 46 opcode entries: {keys}")
    tot_occ = sum(e.get("occurrences", 0) for e in op.values())
    tot_own = sum(e.get("occurrences_song_owned", 0) for e in op.values())
    tot_shr = sum(e.get("occurrences_shared", 0) for e in op.values())
    print(f"  sum of occurrences               : {tot_occ}")
    print(f"  sum of occurrences_song_owned    : {tot_own}")
    print(f"  sum of occurrences_shared        : {tot_shr}")
    print(f"  song_owned + shared == occurrences: {tot_own + tot_shr == tot_occ}")
    print()
    print("  So the split is OWNED-vs-SHARED (bytes in the track's own stream vs bytes reached")
    print("  through the shared phrase bank), NOT walked-vs-failed. There is no field that")
    print("  separates failed-track bytes.")
    print()
    print("  CONSEQUENCE, stated plainly: **whether the 108 failed tracks' bytes are inside these")
    print("  totals CANNOT be determined from the artefact.** If they are included, every effect")
    print("  count is inflated by whatever the failed walks consumed before dying - and those")
    print("  bytes are exactly the ones we know are being read in the wrong alignment. That is")
    print("  the single most important thing for the author to state, and it is one sentence.")
    print("  The fix that would make it checkable: add `occurrences_walk_clean` alongside")
    print("  `occurrences`, so a reader can see the totals without the failed tracks.")


if __name__ == "__main__":
    main()
