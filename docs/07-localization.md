# 07 — Localization Plan (English and Japanese)

Localization is a Phase 1 requirement (decision D3), not a later pass. This document is the plan
for it. It exists because in this particular product localization is **not cosmetic** — it collides
with the format layer and with text input in ways that are expensive to retrofit.

Requirement IDs `L-1`…`L-13` are defined in [01-scope-and-requirements.md](01-scope-and-requirements.md) §1.7.
Architecture notes are in [03-architecture.md](03-architecture.md) §3.7.

## 7.1 The two hard edges

Most of localization is mechanical. Two parts of this project are not, and they are the reason this
document exists.

**Edge 1 — the format/encoding bridge.** PSF tag text is encoded in the *default system code page*,
not UTF-8 (§2.5). Japanese PSF tags are historically Shift-JIS/CP932. So the app must decode bytes
to Unicode on the way in and encode back on the way out, correctly, or it will corrupt exactly the
files a Japanese user cares most about.

**Edge 2 — text input.** Editing song titles and comments requires a real IME (§3.7). IME handling
on desktop is where UI toolkits differ most, and it is the first measured criterion when the
toolkit decision is made at M8 (`OQ-1`). Everything else in this plan is toolkit-independent.

## 7.2 Locales and fallback policy

| Item | Policy |
|---|---|
| Shipping locales | `en` and `ja`, both complete |
| Detection | Host locale on first run |
| Override | User-visible setting, persisted |
| Fallback | Missing key in `ja` **fails the build and the catalog-coverage test** — never a silent English fallback (NFR-6, L-1) |
| Partial translations | Not permitted in a release build. In development, a missing key renders as a visibly marked placeholder (`⟦key⟧`) so it cannot be mistaken for finished UI |
| Documentation | This dossier is English-only. Translating it is a separate, later decision |

Making the fallback *loud* is deliberate: a silent English fallback in a Japanese build is
invisible in testing and ships.

## 7.3 Catalog design

**Storage is toolkit-neutral (L-12).** The source of truth is a neutral catalog; a generator emits
whatever format the chosen toolkit wants. Decision D6 defers the toolkit, so translations must not
be encoded in a toolkit-specific format — otherwise choosing Flutter over JUCE (or the reverse)
would invalidate the translator's work.

| Rule | Rationale |
|---|---|
| Keys are stable hierarchical identifiers (`transport.play`, `pianoroll.zoom.in`, `error.psf.crc_mismatch`) | Never key off English text; revising an English string must not orphan a translation |
| Keys are sorted and the file is stable-diffed | Translators and reviewers need clean diffs |
| No sentence concatenation in code | Word order differs between English and Japanese. Every message is a whole sentence with placeholders |
| Placeholders are named, not positional (`{count}`, `{fileName}`) | Positional placeholders silently break when translators reorder clauses |
| Plurals come from CLDR rules, never hand-rolled | Japanese has no plural distinction, so `n == 1` branching is wrong by construction. English "1 file / 2 files" and Japanese "1ファイル / 2ファイル" must both work |
| Each key carries a context note | "Play" as a transport verb and "Play" as a noun are different words in Japanese. Without context a translator must guess |
| Keys in tight UI spots carry a length note | Prevents a correct translation that clips the layout |
| Error messages are separate from error **codes** | See §7.4 |

## 7.4 Error codes versus localized messages

Every failure path — malformed container, CRC mismatch, unsupported version, unknown opcode,
unmappable character — returns **a stable code plus a localized message** (L-9).

This matters more than it looks. [04-verification-and-testing.md](04-verification-and-testing.md) §4.8 requires every
rejection path to return a structured error; tests and golden files must assert on the *code*, or
they become locale-dependent and start failing when a translation is improved. A test that asserts
on a translated sentence is a test that breaks for the wrong reason.

So: `error.psf.crc_mismatch` is the code; the sentence is presentation.

## 7.5 Fonts and typography

| Concern | Plan |
|---|---|
| CJK coverage | Latin faces have **no** CJK glyphs. Japanese needs an explicitly chosen face (Noto Sans JP, Source Han Sans, or M PLUS family) plus a declared fallback chain |
| Payload size | A full CJK face is large per weight. Bundle a **subset** covering the app's own strings plus the expected character ranges; do not assume a full font is affordable |
| System fallback | Windows (Yu Gothic UI, Meiryo, MS Gothic) and macOS (Hiragino Sans) differ in metrics and rendering. Acceptable as a *fallback*, but the primary face should be bundled for consistent layout |
| Italic | Many Japanese faces have **no true italic**. Faux-slant looks broken to native readers — express emphasis with weight or colour instead |
| Bold | Use a real bold face, or a well-implemented synthetic bold. Never assume bold exists |
| Mixed strings | Strings mixing Latin (e.g. track names, "FF7") with kana/kanji need a deliberate decision about which face supplies the Latin glyphs, or baseline and x-height will visibly disagree |
| Line height | CJK glyphs are roughly 1em square against ~0.5em Latin width, so vertical rhythm differs. Line heights must be verified per locale, not inherited from the Latin default |

## 7.6 Layout, wrapping, and truncation

- **Line breaking:** Japanese line-breaking is not whitespace-based. Breaks are permitted between
  most characters, but *kinsoku* rules forbid certain characters starting or ending a line — closing
  brackets and punctuation (`。`, `、`, `」`) must not begin a line; opening brackets (`「`, `（`) must
  not end one. This must be verified in the rendering layer, not assumed.
- **Character count is a misleading metric.** Japanese is usually *fewer characters* but *wider and
  taller* per glyph. Any label sized by English character count is a candidate for clipping.
- **Truncation policy must be explicit and localized:** truncate, shrink, or wrap — chosen per
  widget class, not per string. Use the single-character ellipsis `…`, and never truncate a
  multi-codepoint grapheme.
- **Minimum window size** is verified in Japanese as well as English.
- **Icons with labels** are the highest-risk widgets: the icon is fixed, so the label absorbs all
  the difference.

## 7.7 Text input and IME

This is the M8 selection criterion in practice, so the test procedure is defined now.

**What must work:**
- Composition (pre-edit) text is displayed distinctly from committed text.
- The candidate window appears **near the caret**, not at a fixed or default position.
- Commit inserts text at the caret; `Esc` cancels composition without inserting anything.
- Composition state is never written into the document until committed.
- **Keyboard shortcuts do not fire during composition** (L-13). This is the classic and most damaging
  bug: typing a Japanese word whose romanisation passes through `p` must not trigger *Play*. The
  input layer must consume keys while composition is active.

**Procedure (recorded at M8):** type a Japanese title including kana→kanji conversion, a
punctuation-heavy string, and a string containing a letter that collides with a shortcut; verify
composition, candidate placement, commit, cancel, and that no transport shortcut fired. Record the
result per candidate toolkit.

## 7.8 The format ↔ encoding bridge

The part unique to this project. See §2.5 for the format facts and §3.3 for the document model.

| Stage | Requirement |
|---|---|
| Read | Tag bytes are decoded from the correct code page to Unicode. There is no BOM and no reliable in-file marker, so detection needs a policy — not a guess |
| Detection | **Check the `utf8=1` tag first** — all 90 FF7 fixtures carry it and are UTF-8, so the common case is signalled rather than guessed (02-formats §2.5). Otherwise validate strictly as UTF-8, then fall back to CP932/Shift-JIS. Record the detected or chosen code page on the document, so the decision is visible and reversible in the UI |
| Display | Decoded Unicode goes to the UI. If decoding cannot produce a sensible result, show an explicit, visible indication — never mojibake presented as text (L-7) |
| Preserve | The **raw tag bytes** are kept in the source blob (§3.3). An unedited Japanese tag is re-emitted byte-for-byte, not round-tripped through Unicode and back (L-8) |
| Write | Only an actually-edited tag is re-encoded. The target code page is selectable, defaulting to whatever was read |
| Unmappable characters | If the user types a character the target code page cannot represent, that is an **explicit, localized error or an explicit substitution policy — never silent loss** |
| Filenames in tags | `_lib` values may contain Japanese characters. They are tag *values* in the tag code page, but they resolve to files on a Unicode (UTF-16) filesystem. Both directions must be handled correctly; this is easy to get wrong and hard to notice |

## 7.9 What is deliberately not localized

| Not localized | Why |
|---|---|
| Musical time (bars, beats, ticks) | Standard notation; locale-independent by design (L-6) |
| Note letter names (C, C♯, D…) | Every DAW uses letter names, and Japanese musicians read them. Solfège (ドレミ) and Iroha (ハニホ) conventions exist but would *reduce* usability for anyone who has used a DAW. Stated as a decision, not an oversight |
| Opcode and register names, hex values | Technical identifiers (L-10). They must match the dossier and any bug report verbatim |
| File paths and `_lib` values | Data, not UI text |
| Log output | Machine-readable; correlates with test fixtures |

## 7.10 Testing strategy

| Test | Catches | Requirement |
|---|---|---|
| Catalog coverage | A key present in `en` but missing in `ja` | NFR-6, L-1 |
| Placeholder parity | A translation dropping or renaming `{count}` | §7.3 |
| **Pseudo-locale pass** | Hardcoded literals and layouts that only survive English. A generated locale expands strings ~35% and brackets them | L-11 |
| Layout golden screenshots | Clipping, overlap, truncation — in both locales at minimum window size | L-3 |
| Untranslated-literal lint | A user-visible string literal in UI code | L-1 |
| Error-code assertions | Tests that would break when a translation improves | L-9 |
| Japanese-tag round-trip | Corrupted tag bytes on export | L-8 |
| IME interaction (manual, recorded) | Shortcut firing during composition; candidate placement | L-4, L-13 |

The pseudo-locale test is the highest-leverage item here: it finds untranslated strings and fragile
layouts *before* any Japanese translation exists, which means layout problems are found by an
automated test rather than by a Japanese speaker using the app.

## 7.11 Process

- Catalogs are diff-friendly and mergeable, since translations may be revised by the user or a
  translator over a long project.
- Context notes and length notes live next to the key, in the neutral source catalog.
- Screenshots of the relevant screen accompany keys whose meaning depends on position — this is the
  cheapest way to make translation reliably correct.
- Translation is done **after** the pseudo-locale pass, so translators work against layouts that
  already fit (NFR-6, L-11).

## 7.12 Open questions

| # | Question | Blocks |
|---|---|---|
| `OQ-5` | Bundle a subsetted Japanese face, or rely on system-font fallback? Size versus consistency | M9 |
| `OQ-8` | Which code page should be the **default on export** when the source was detected as UTF-8 but the user edits a tag — preserve UTF-8, or prefer CP932 for interoperability with Japanese players? | M7 |
| `OQ-9` | Should tag text be shown with a visible code-page indicator in the UI, or is that noise for most users? | M8 |

---

## 7.11 Status

**Implemented.** This plan's rules are enforced by code and by a gate, not by intention.

| Plan item | Where it lives now |
|---|---|
| Source of truth is a toolkit-neutral catalog (L-12) | `locales/en.txt`, `locales/ja.txt` — plain `key = value`, with `#.` translator context notes |
| Keys are stable identifiers, sorted, clean-diffed (7.3) | `tools/locgen` refuses to emit when the key sets disagree, when a key is duplicated, or when placeholder braces do not balance |
| Missing key in `ja` fails rather than falling back (7.2, L-1) | `tests/loc_catalog.cpp` — key parity, placeholder parity, no empty values, sort order, and the generated table matching the catalogs. 371 assertions, fixture-free |
| No silent placeholder loss | An unresolved `{name}` is left VISIBLE in the output, never deleted: an empty gap hides a bug |
| Plurals from CLDR-style rules, never hand-rolled (7.3) | `trPlural()` selects `key.one` when the count is 1 and otherwise `key`; the code never branches on count, so it cannot be wrong about a language's rules. Japanese's single form is a catalog where `.one` and the base key are identical |
| Named placeholders, never positional | `tr(key, {{"count", n}})`; `tr()` substitutes by scanning, so a value containing braces cannot be re-substituted |
| Keys in tight UI spots carry a length note | `#.` notes on `transport.loop.*` and the error strings |
| CJK faces are chosen, not guessed (7.5) | The app selects a Japanese face in the `ja` locale rather than relying on GDI font linking, whose fallback differs between Yu Gothic, Meiryo and MS Gothic |

**What the catalog gate caught on its first run.** The English singular forms spelled out
"1 note" and "1 channel" while the Japanese ones used `{count}`. A caller satisfying English would
therefore have left a literal `{count}` on screen in Japanese. The rule that fixes it is the general
one: both languages must take the same substitution set, and a singular differs in wording, not in
which values it needs.

**Still to do.** The window title, the song-list heading, the transport's readouts, the pane header and
the action buttons are wired. The transient status messages are in the catalog but not yet all routed
through it; they are mechanical and are being moved as those code paths are next touched.

**A CATALOG EDIT NEEDS TWO BUILD PASSES, AND THE FIRST ONE LOOKS FINE.** Learned by shipping the defect
in 2026-10-11's driver-row round: `locgen` is an `add_custom_command` whose OUTPUT is
`loc_catalog_generated.h`, and ninja decides what is stale BEFORE it runs the generator. The generator
therefore rewrites the header while the compile of `loc.cpp` — which is what holds the table — has
already been planned as up to date, so `ninja -C build-ui akseq-qt` reports success with the OLD table
linked in. The row rendered as `[driver.current]`, the raw key in brackets, and nothing in the build said
a word. The second `ninja` run sees the new mtime and rebuilds `loc.cpp` (52 targets on the run that
caught it).

The rule that follows: **after editing `locales/*.txt`, build twice before believing anything on
screen**, and prefer a full `ninja -C build-ui` over a single target. `tests/loc_catalog` fails on the
stale table too, but only once it has been RELINKED, which is the same trap — docs/33 already records its
sibling ("a stale generated header will fail `loc_catalog` after a catalogue edit unless the test is
relinked"). The cheap check that would have caught it on the first pass is `--ui-strings`: it prints
`[UNRESOLVED: shows the key]` for a key the linked table cannot answer. That is why the keys belonging to
a new pane belong in its list — `driver.current`/`driver.change`/`newsong.driver`/`driver.dialog.title`
were added to it in the same round that made the mistake, taking it from 45 to 49 keys in both locales.

**The locale and the tag code page are now PERSISTED** (docs/07 §7.2 asks for the override to be
user-visible and persisted, and only the first half existed). `akseq::config` reads and writes a text
settings file - text so the user can read and repair it - in `%APPDATA%\AkaoSequencer\settings.txt`, with
a fallback beside the executable for a portable install or a confined environment. A malformed line is a
diagnostic rather than a failure, so one bad character cannot reset everything, and values are clamped so
a hand-edited file cannot produce a window the user cannot reach. Verified by restarting: the language,
the code page, the window geometry and the remembered song all came back.

**Edge 1 (the format/encoding bridge, 7.1) is DONE, and the reading half of it turned out to be more
interesting than expected.**

Writing is safe *by construction*: `psf::Psf::tagSection` holds the tag section as raw bytes and
`psf::serialize` writes it back verbatim, so an export cannot re-encode a tag even by accident. That is
stronger than a correct round-trip, and the edit tools now assert it rather than leaving it as an
argument (`verifyTagSection` in `psfinfo --set-meter` and `--set-tempo`).

Reading is where the work was. The Win32 shell's `app/main.cpp` converted every tag with `CP_UTF8`,
so any tag not in UTF-8 became mojibake. `akseq::text` now decides *which* encoding applies — the
spec's rule, `utf8=1` means UTF-8 and anything else means the system code page — validates UTF-8
strictly, and converts through a host-supplied seam, because core must stay portable.
`tests/encoding.cpp` asserts 41 things about that, most of them rejections: overlong forms, CESU-8
surrogates, truncated sequences, code points past U+10FFFF.

**Measured first, and it changed the framing: all 90 files in the FF7 fixture set have ZERO bytes
>= 0x80 in their tags.** So this was not a fix for the user's current data. It is insurance for files
they might obtain later — and the demonstration of that came from a file built to exercise it.

**The finding worth keeping.** A Shift-JIS `テスト` rendered as `ƒeƒXƒg`, because on a Western Windows
`CP_ACP` is CP1252, not CP932. The code was behaving exactly as the spec says and the result was still
unreadable — which means a Western user opening Japanese PSF files gets mojibake with no way out. The
code page is therefore a user-visible setting (`F3` cycles system -> Shift-JIS -> UTF-8), which is what
this document already asked for when it said the locale override must be persisted and visible. One
keystroke turns `ƒeƒXƒg` into `テスト`.

That is the shape of the remaining localization work: the spec is not enough on its own, because the
spec's default is the *producing* machine's code page and the file travels.

**Edge 2 (IME text input, 7.1) is not started**, and remains the reason OQ-1 is unresolved: editing
song titles needs a real IME, and IME handling is the first measured criterion for the toolkit decision.