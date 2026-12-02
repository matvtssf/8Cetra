# 231 — The owner's IT laws, and the one change rolled back

**2026-12-01, after the owner listened to N64 → IT and Twilight Princess.** Three statements, quoted because they are
the specification; then what was rolled back and why, and what the next round must implement.

## 231.1 The laws, verbatim

> "trying to convert N64 stuff to IT is a lesson in frustration, notes are not cutting correctly now (we should be
> using the short volume envelope style if you must use note offs everywhere.. if notes have no release in their ADSR
> why wouldn't we use "^^^"'s or "SCx"..?"

> "Also it looks like you're trying to set channel volume states using regular note velocity numbers. If you're trying
> to set master volume you should be using hte Mxy command. note velocity volume columns do change volume for the note
> playing or the note velocity, but it DOES NOT remember the starting state when a new note is played (at that point it
> plays the default volume of the instrument, which then scales from the default volume set in the sample)"

> "and Zelda Twilight Princess shop samples are STILL wrong when converted to IT. It also corrupts within 8Cetra's
> playback."

## 231.2 What the note-end law must be

The writer's end policy is now (`it_write.cpp`, the note-off pass):

| case | spelling |
|---|---|
| the SOURCE stated an instant cut (only an `.it` import can) | `^^^` / SCx at the exact tick |
| the envelope FADES TO SILENCE while the key is down | the per-length "short" copy (its own envelope ends the note) |
| the envelope's release segment is **0 or 1 IT ticks** | `^^^` / SCx — the source's key-off was instant, so a `===` would only run a one-tick ramp |
| a real release exists | `===` on the rounded row |

The rollback: an earlier attempt in this round implemented the third row from the SIMULATED release in seconds
(`instrumentReleaseSeconds_`), which mis-classified the all-zero "no information" register (where the writer's
long-standing rule is `===` + the fadeout backstop). The correct quantity is the length of the release segment **the
module's envelope actually carries** — `release node tick − sustain node tick` — recorded beside the envelope when it
is built, with `-1` for "no information", "frozen register" and "fade-while-held" (none of which is a cut). That
version was written, but its pin work was incomplete when the round ended, so the whole attempt was reverted and the
tree left green with the previous law.

## 231.3 What the level lane must be

A `0xA3 Volume` / `0xA8 Expression` / `0xA9 fade` is TRACK state, and IT's volume column is NOT state: it sets the
note on that row and forgets it. So those lanes must be written as **`Mxx` (set channel volume, 0..64, persistent)**,
and the volume column must stay reserved for a note's own velocity. The attempt in this round replaced the
volume-cell writer with a queued `Mxx` pass (placed after the notes so a persistent value wins its row), which is the
right shape; its pins were half-updated when the round ended, so it too was reverted.

## 231.4 Twilight Princess samples: what was rolled back

The GC/Wii hub projection briefly emitted one hub region PER VELOCITY LAYER (docs/230 §230.4). That put several
regions over the SAME key range — and 8Cetra's own GC/Wii engine selects a region by KEY only, so the layered
instrument became several overlapping regions in the engine. **That is the only change in this round that could reach
in-app playback, and it is rolled back**: the projection emits the first layer again, with its velocity window
carried as the field's neutral full range.

What stays: the hub's `velocityLow/High` field, its JSON, the SF2 `velRange` zone generator and their pins
(`testVelocityLayersSurviveAsZones`), so the layered path can be re-enabled once the engine's overlapping-range
selection is measured.

**Still unmeasured, and the next suspects for "samples are still wrong":** the IT module's sample DATA for the
per-region articulations the bake now publishes (each key region gets its own articulation and its own wave — the
module's 20 samples), and whether the bake's per-region wave/pitch is the one the region's `baseKey` and `pitchRatio`
call for. The key MAP is verified (keys 0-44 → sample 16, 45-115 → sample 17 for program 190); the bytes and rates
of those samples were not measured against the source waves.

## 231.5 Verification of this round

| what | how | result |
|---|---|---|
| rollback builds | `devbuild -Target akseq_core,akseq-qt,it_write,export_fidelity` | exit 0, zero warnings |
| IT writer | `it_write` | 693 checks, 0 failures |
| gate | `export_fidelity` | 0 failures |
| hub/MIDI/SF2 | `hub_export` | 105 checks, 0 failures |
