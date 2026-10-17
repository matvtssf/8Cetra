# 06 — Lead cross-checks and verified observations

**Report only. Nothing here was fixed or deleted.** Written 2026-10-17 ~02:50. This file is the Lead's
own verification pass: it covers the claims the delegated reports make that I re-read myself, plus areas
I reviewed directly. It deliberately separates **defects**, **security notes**, and **checked and found
sound**, because an audit that only lists defects is not evidence of anything.

Method: static reading of the working tree at commit `093c759` plus in-flight edits; no build, no test
run, no GUI, no emulator (a concurrent session was actively rebuilding `build-ui` throughout, see §4).

---

## 1. Defects found by direct reading

| ID | Severity | File:line | Finding |
|---|---|---|---|
| L-01 | LOW | `core/src/config/settings.cpp:446` | `std::filesystem::exists(path, ec)` ignores `ec`: a permission/IO error is indistinguishable from "no settings file", so the app silently falls back to defaults and the user's saved folder/geometry/zoom are lost for that run. The `ec` is checked nowhere on this path. |
| L-02 | LOW | `core/src/config/settings.cpp:286`, `:395` | `hasModeKey = text.find("timelineFit=")` is a raw substring test. A hand-edited `timelineFit = 1` (spaces around `=`, which the parser itself accepts after trimming) is parsed as true but `hasModeKey` is false, so line 395 can then force `timelineFit = false` whenever `timelinePixelsPerTick > 0`. The same test would false-positive if any comment or other value contains the literal text. |
| L-03 | LOW | `core/src/config/settings.cpp:477-485` | On a write/`good()` failure the `.tmp` file is returned from without being removed. It is overwritten next time, so the leak is one file, but the failure path is the one place a diagnostic file is left behind. |
| L-04 | LOW | `core/src/psf/psf_file.cpp:513` | `end = exes.front().textVma + exes.front().textSize` is 32-bit arithmetic. A PS-X EXE header with `textVma` near `0xFFFFFFFF` wraps the sum; the function then reports "flattened image would be empty" rather than the real header error. No out-of-bounds write results (the per-section check at 533 uses 64-bit math and rejects it). Latent only. |
| L-05 | TRIVIAL | `core/src/psf/psf_file.cpp:580` and `:584` | `out.tags.set("_selfcontained", "1")` is executed twice, three lines apart. Harmless, but it is the signature of a half-applied edit. |
| L-06 | LOW | `core/src/codec/akao/akao_seq.cpp:435-438` | `0xCA LoopAgain` with no preceding `0xC8 LoopStart` sets `cur = loopBegin[0]`, which is 0 — the walk then re-reads the sequence *header* (and whatever precedes the track) as track data until the visited-bitmap stops it. A malformed/unexpected sequence yields a nonsense track instead of a "LoopAgain outside a loop" error. Bounded (no OOB): `visited` is sized to the sequence. |
| L-07 | LOW-MEDIUM (security) | `ui/mcp/akseq_mcp.cpp:1738`, `:1751-1791`, `:1805-1817` | The loopback MCP server sends `Access-Control-Allow-Origin: *` and accepts any `Content-Type`; there is no `Origin`/token/session check. On a machine running `--mcp-port`, a malicious web page can make a **simple** cross-origin `POST` (`text/plain`, which needs no preflight) to `http://127.0.0.1:<port>/mcp` and read the response, then invoke `akseq_load_song` (arbitrary path), `akseq_play/stop/seek`, `akseq_snapshot`, `akseq_track`, etc. No file-write/export tool is exposed, so the impact is state control and local-file probing, not arbitrary write. Suggested direction: reject requests carrying an `Origin` header, or require a per-session token, or drop the wildcard CORS header. |
| L-08 | INFO | `core/src/codec/akao/akao_seq.cpp:456-483` | The decoder comment says the `0xF0` LoopBranch gap is "NOT YET FIXED". The **player** does implement it (`core/src/play/timeline_expand.cpp:159-194`, taken only on the final pass), so playback is not necessarily wrong — but the decoded *model* still follows one branch, so bytes reachable only through `0xF0` are absent from the transcription and an encoder cannot reproduce them from the model. This is a real modelling limitation, not an audible playback bug as written. |

## 2. Security notes (not defects in the product's own threat model)

- **MCP is inert by default** (`start(port <= 0)` returns before WSAStartup), binds `127.0.0.1` only, and
  rejects a non-loopback peer (`akseq_mcp.cpp:1802`). Good.
- Request parsing is bounded: 64 KB of headers, 256 KB of body, a 5 s deadline
  (`akseq_mcp.cpp:1755-1788`). Good.
- The CORS wildcard in L-07 is the one thing I would change: it is the difference between "a local
  debug client can drive the app" (intended) and "a web page can drive the app" (not intended).
- `run-cetra.ps1` / packaging perform process kills and recursive deletes only under named conditions;
  no issue found in a read of the launcher, but `tools/` contains many `patch_*.py` scripts that rewrite
  source files in place — they are dangerous if run unattended. The tools audit (04) covers the list.

## 3. Checked and found sound (to prevent false positives)

- `psf::parse` validates signature, version, sizes against the file length with 64-bit arithmetic, and
  the CRC over the compressed program before decompressing; `inflateAll` bounds output at the PSF spec
  limit and always kills the zlib stream on every exit path. `parseExe` checks the 0x800 header, the
  4-byte magic, and `0x800 + textSize <= exe.size()` before `subspan`.
- `decodeAt` checks the 16-byte header, the `AKAO` signature, the track-bit mask, declared length
  against the image, track count, and the pointer-table extent before each pointer read.
- `decodeTrack` refuses out-of-range starts, bounds every operand read
  (`operandsAt + info.operands <= len`, line 335), bounds branch targets after the event is built
  (line 489), caps events per track, and its `visited` bitmap is sized to the sequence, so a cyclic
  track terminates at a visited address.
- `timeline_expand` implements `0xF0` correctly as "taken only on the final pass", with the jump's
  zero-time shift, and carries the shift across nested loops. The one cost is an O(events) scan for the
  destination per taken branch; not worth changing now.
- Serialization: `preserveOriginalProgram` is only used by `psfinfo` re-emit checks; the one edit path
  (`song_edit.cpp:678`) explicitly sets it false, so an edited song cannot silently re-emit its old
  program.
- `saveSettings` is temp-then-rename, writes clamped values, and checks both the open and the write.

## 4. Concurrent-session hazard observed during this audit

The tree was **not quiet**. Between 02:28 and 02:40 `build-ui` was rebuilt (02:31), a `dist/*.zip` was
produced (02:32), and `git status` grew from 12 to 15 modified source files plus two new tests and two
new docs. That is not a defect; it is a warning for the morning discussion: any cleanup (git add, build
tree deletion, history rewrite, `dist` rotation) must wait for the tree to be quiet, and `docs/25`
already records what a concurrent `git add -A` did once.

Also observed: `docs/README.md` was rewritten by that session during the audit, so its "Phase 0 / 16 of
16 gates" status header is stale and may change again. The inventory report (01) should be read as a
snapshot timestamped 2026-10-17 ~02:45.

## 5. Direct observation that supports the token report

A single `git grep -n '0xF0'` over `core/ ui/ tests/` returned **40 of 40 lines from
`core/include/akseq/codec/snes/ff5_rom_songs_generated.h`** — rows of hex bytes with no semantic value —
and nothing from the player. That is the generated-header hazard in `05-token-and-context-efficiency.md`
happening to this audit in real time: a normal search for a 2-character opcode is drowned by 1.8 MB of
tracked data. Excluding or separating generated headers is not cosmetic.

## 6. Cross-references

- Content inventory: `01-content-inventory.md`
- Core defects (delegated, deeper): `02-core-bugs.md`
- UI/app defects (delegated): `03-ui-app-bugs.md`
- Tests/tools/build defects (delegated): `04-tests-tools-build-bugs.md`
- Token/context economics: `05-token-and-context-efficiency.md`
