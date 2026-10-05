// Akao Sequencer — text encoding (docs/07 §7.1, "the format/encoding bridge").
//
// PSF tag text is NOT UTF-8 by default. The spec says tags are in the *system code page* unless the
// file declares `utf8=1`, and historical PSF files — the ones a Japanese user cares most about — are
// Shift-JIS/CP932. Reading those bytes as UTF-8 produces mojibake, and writing text back without
// re-encoding would corrupt the file.
//
// The two halves are handled in different places, deliberately:
//
//   * WRITING needs no code here at all. `psf::Psf::tagSection` holds the tag section as raw bytes and
//     `psf::serialize` writes it back verbatim, so an export cannot re-encode a tag even by accident.
//     That is the stronger guarantee and it is asserted by the edit tools rather than assumed.
//   * READING is what this file is for.
//
// The conversion itself cannot live in core: core has no platform dependencies and must stay portable
// (docs/03). So core decides WHICH encoding applies and validates UTF-8 itself, and the host supplies
// the code-page conversion through a seam. On Windows the app installs one backed by
// `MultiByteToWideChar(CP_ACP, ...)`, which is exactly what the spec means by the system code page.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace akseq::text {

// Strict UTF-8 validation. Strict matters: the permissive checks accept overlong encodings, UTF-16
// surrogates encoded as UTF-8 (CESU-8) and truncated sequences, and a decoder that accepts those is a
// decoder that will hand a consumer a string it cannot re-encode.
[[nodiscard]] bool isValidUtf8(std::string_view bytes) noexcept;

// Which encoding a tag value is in.
//
// The rule is the spec's, not a guess: `utf8=1` means UTF-8 and anything else means the system code
// page. A heuristic that "looks like UTF-8" would be wrong in both directions — a Shift-JIS pair can
// be a valid UTF-8 sequence by accident, and a UTF-8 file that forgets the flag is a file that is
// already broken by its own spec.
enum class TagEncoding { Utf8, SystemCodePage };

[[nodiscard]] TagEncoding tagEncoding(bool declaresUtf8) noexcept;

// The host's system-code-page decoder: bytes in the system code page to UTF-8. Returns an empty
// string when no decoder is installed or the bytes cannot be converted.
using SystemCodePageDecoder = std::string (*)(std::string_view bytes);

// Install the host decoder. Core has no default: silently assuming UTF-8 is exactly the bug this file
// exists to prevent, so an uninstalled decoder is a visible failure rather than a quiet wrong answer.
void setSystemCodePageDecoder(SystemCodePageDecoder decoder) noexcept;
[[nodiscard]] SystemCodePageDecoder systemCodePageDecoder() noexcept;

// Convert tag bytes to UTF-8 using the rule above.
//
// When the bytes are declared UTF-8 but are not valid UTF-8, they are decoded as the system code page
// instead of being passed through: a file that says `utf8=1` and then contains invalid UTF-8 is
// self-contradictory, and treating its bytes as text in some other encoding is more useful than
// handing the caller a string that cannot be re-encoded.
[[nodiscard]] std::string toUtf8(std::string_view bytes, TagEncoding encoding);

// True when the string is ASCII only, in which case every candidate encoding agrees and no conversion
// is needed. Worth having as its own predicate because it is the case that covers every file in the
// FF7 fixture set: measured, all 90 have zero bytes >= 0x80 in their tags.
[[nodiscard]] bool isAscii(std::string_view bytes) noexcept;

}  // namespace akseq::text
