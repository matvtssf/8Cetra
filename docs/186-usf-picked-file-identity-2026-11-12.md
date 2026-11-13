# 186 — USF picked-file loads name their own song (2026-11-12, second N64 round)

**Status: executed 2026-11-12 (late evening).** The user's report, verbatim:

> "getting this error when loading USFs. why are the USFs relying on the N64 rom to play? That is not how
> things should be done
> `Load failed: NoSequence: the picked USF song '06 Kokiri Forest' names sequence -1, which the companion
> ROM's set does not carry (109 sequence(s))`"

Evidence tags as in docs/README.md. Scratch evidence: `scratch/n64/work/voicegate/`.

---

## 186.1 The `-1`: the song's identity was discarded with the bytes [C,M]

`planSong` resolves a miniUSF's save-state selector FIRST (the OoT `addiu a1,zero,imm` override; MM's
save-state dword), then turns that id into the set's Sequence-blob ordinal and the ROM span, and only THEN
reads the sparse bytes and refuses when they are absent. The user's `06 Kokiri Forest.miniusf` still carries
its selector (measured: the byte pattern `[0x3c, 0x00, 0x05, 0x24]` at file offset 32 = `addiu a1,zero,60` —
sequence id 60), but Kokiri Forest is the ONE song of its 109 whose sequence bytes the sparse rip does not
carry (the existing fixture pin: 108 of 109 extract; the refusal note says "not carried"). So `planSong`
failed at the carry check — and `inspectUsfSong`/`scanUsfFolder` then wrote `sequenceId = -1` and never set
`sequenceTableIndex`, because a failed `Result<SongPlan>` carries no partial value. The picked-file route
(`loadUsfSingleSong`) reads that ordinal to select the song from the companion ROM's set, so it saw `-1`,
and the error message blamed the ROM.

**The fix** is one resolver both halves now share: `resolveSongSelection` owns the selector → sequence id →
blob ordinal → ROM span steps, `planSong` calls it before reading bytes, and the two identity readers call it
again on a missing-bytes refusal so `UsfSongInfo::sequenceId`/`sequenceTableIndex` stay true while
`sequenceExtractable` stays false (the refusal itself is unchanged — nothing is zero-filled). Measured after:

```
oot fixtures: Kokiri Forest still names sequence id 60 (its bytes are absent, its selector is not)
oot fixtures: Kokiri Forest maps to set blob ordinal 60 even though its bytes are absent
oot fixtures: Kokiri Forest stays non-extractable (the sparse bytes really are absent)
```

Consequences, measured through the SHIPPING loader (`akseq::ui::loadN64SetFromPath`):

* **A picked `.miniusf` opens as one song** — and Kokiri Forest now OPENS instead of erroring: its sequence is
  the companion ROM's copy of sequence 60, and the open's note says exactly that ("this song's sequence bytes
  are NOT carried by the USF rip (…); the companion ROM supplies that sequence, so the song plays its ROM
  copy").
* **The folder route lists all 109 songs** (was 108): Kokiri's ordinal is no longer `-1`, so it is no longer
  silently unaddressed; its row is titled from the USF rip like every other row. The folder note names how
  many rows take their sequence bytes from the companion ROM.
* The old misleading message survives only for a genuinely unresolvable case, and now names the USF's own
  reason first.

## 186.2 "Why does a USF rely on the ROM?" — the measured answer

These are **sparse** USFs, and the app treats the ROM as a *sound library*, never as the song's identity:

* A `.miniusf` is a save-state overlay — the user's OoT files are ~260 bytes: a few SR64 chunks (the selector
  immediate, some per-song patches) plus tags. The folder's `.usflib` is the sparse ROM image; the two
  together are the rip.
* Measured on this fixture set: **108 of 109 sequences** are extractable from the sparse data, and a set built
  from the USF alone carries only a PARTIAL Audiobank — the sample/`Audiobank` payloads were not ripped
  (`tests/n64_usf.cpp` pins "bank is honestly absent" for that route). That is why the sample library comes
  from the game's own ROM, not from the USF.
* **No companion ROM**: the app builds the set from the USF's own sparse data and plays it with a NAMED
  degraded bank — it does not refuse for want of a ROM.
* **Companion ROM present**: the ROM supplies the table-aligned AudioTables / soundfont / sample bank; the
  USF supplies each song's identity, its rip title and the rip's order. Nothing about the song is guessed from
  the ROM. This round additionally rescues the one song whose sparse bytes are missing (Kokiri) with the
  provenance named, instead of failing on it.

So the ROM is required for the *sound library* of this particular ripping convention, and optional for
opening. The one place the ROM still supplies song bytes is a song the rip itself left out; the app now says
so per row instead of producing a `-1`.

## 186.3 Files changed

* `core/src/codec/n64/n64_usf.cpp` — new `SongSelection` + `resolveSongSelection` (the selector/table/span
  resolution extracted from `planSong`); `planSong` now consumes it; `scanUsfFolder` and `inspectUsfSong`
  keep the resolved id/ordinal on a missing-bytes refusal.
* `ui/n64_preview.h` — picked-file route: names the USF's own reason when the ordinal cannot be resolved, and
  reports ROM-supplied sequence provenance per row; folder route counts and names the ROM-supplied rows.
* `tests/n64_usf.cpp` — pins Kokiri's id 60 / ordinal 60 / non-extractable / "not carried" note (the four
  checks fail on the old code at sequenceId -1).
* `tests/n64_dispatch.cpp` — drives the SHIPPING loader: a picked `.miniusf` is one song (Title Theme →
  ordinal 30, rip title); Kokiri opens with ordinal 60 and the provenance note; the Zelda64 USF FOLDER lists
  109 rows including Kokiri. Old code refuses both USF opens.

## 186.4 Verification

Fill in after the round's build/test/package (finished by the same commit).

## 186.5 Open (`[?]`)

When a companion ROM is present the current merge law plays the ROM's sequence bytes for every song, so a
rip's per-song save-state patches are not reproduced (the folder note has always said this). Using the USF's
own extracted bytes where the sparse set carries them (108/109) means re-aligning the bank's
sequence-font-list lookup against ROM AudioTables — a measured next step, deliberately not guessed here.
