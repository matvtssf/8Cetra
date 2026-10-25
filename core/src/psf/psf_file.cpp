// Akao Sequencer — PSF1 container implementation. See psf_file.h for design notes.

#include "akseq/psf/psf_file.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>

namespace akseq::psf {
namespace {

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

std::uint32_t readLe32(std::span<const std::uint8_t> b, std::size_t off) {
  return static_cast<std::uint32_t>(b[off]) | (static_cast<std::uint32_t>(b[off + 1]) << 8) |
         (static_cast<std::uint32_t>(b[off + 2]) << 16) |
         (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

char lowerAscii(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool nameEquals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (lowerAscii(a[i]) != lowerAscii(b[i])) return false;
  }
  return true;
}

bool startsWith(std::span<const std::uint8_t> b, std::string_view sig) {
  if (b.size() < sig.size()) return false;
  for (std::size_t i = 0; i < sig.size(); ++i) {
    if (b[i] != static_cast<std::uint8_t>(sig[i])) return false;
  }
  return true;
}

std::string hex32(std::uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08X", v);
  return buf;
}

std::string hexSize(std::size_t v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%zu (0x%zX)", v, v);
  return buf;
}

template <class T>
Result<T> failResult(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

Error makeError(Code code, std::string detail, std::uint64_t offset = 0) {
  return Error{code, std::move(detail), offset};
}

// ---------------------------------------------------------------------------
// zlib
// ---------------------------------------------------------------------------

Result<std::vector<std::uint8_t>> inflateAll(std::span<const std::uint8_t> in,
                                             std::size_t maxOutput) {
  std::vector<std::uint8_t> out;
  if (in.empty()) return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};

  z_stream zs{};
  if (inflateInit(&zs) != Z_OK) {
    return failResult<std::vector<std::uint8_t>>(Code::Inflate, "inflateInit failed");
  }

  zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(in.data()));
  zs.avail_in = static_cast<uInt>(in.size());

  constexpr std::size_t kChunk = 64 * 1024;
  for (;;) {
    const std::size_t oldSize = out.size();
    if (oldSize >= maxOutput) {
      inflateEnd(&zs);
      return failResult<std::vector<std::uint8_t>>(
          Code::Inflate, "decompressed program exceeds the PSF spec limit");
    }
    out.resize(oldSize + kChunk);
    zs.next_out = reinterpret_cast<Bytef*>(out.data() + oldSize);
    zs.avail_out = static_cast<uInt>(kChunk);

    const int rc = inflate(&zs, Z_NO_FLUSH);
    const std::size_t produced = kChunk - zs.avail_out;

    if (rc == Z_STREAM_END) {
      out.resize(oldSize + produced);
      inflateEnd(&zs);
      return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
    }
    if (rc != Z_OK) {
      inflateEnd(&zs);
      return failResult<std::vector<std::uint8_t>>(
          Code::Inflate, std::string("zlib error: ") + (zs.msg ? zs.msg : "truncated or corrupt stream"));
    }
    out.resize(oldSize + produced);
  }
}

Result<std::vector<std::uint8_t>> deflateAll(std::span<const std::uint8_t> in, int level) {
  uLongf bound = compressBound(static_cast<uLong>(in.size()));
  std::vector<std::uint8_t> out(bound);
  const int rc = compress2(out.data(), &bound, in.data(), static_cast<uLong>(in.size()), level);
  if (rc != Z_OK) {
    return failResult<std::vector<std::uint8_t>>(Code::Inflate, "compress2 failed");
  }
  out.resize(bound);
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

// ---------------------------------------------------------------------------
// tags
// ---------------------------------------------------------------------------

// PSF spec v1.4 tag rules: lines split on 0x0A; 0x01-0x20 are whitespace; "variable=value";
// consecutive lines repeating a name are joined with a newline.
Tags parseTagText(std::span<const std::uint8_t> text) {
  Tags tags;
  std::size_t i = 0;
  while (i <= text.size()) {
    std::size_t lineEnd = i;
    while (lineEnd < text.size() && text[lineEnd] != 0x0A) ++lineEnd;

    std::size_t b = i, e = lineEnd;
    while (b < e && text[b] <= 0x20) ++b;
    while (e > b && text[e - 1] <= 0x20) --e;

    std::size_t eq = b;
    while (eq < e && text[eq] != '=') ++eq;

    if (eq < e) {
      std::size_t nb = b, ne = eq;
      std::size_t vb = eq + 1, ve = e;
      while (nb < ne && text[nb] <= 0x20) ++nb;
      while (ne > nb && text[ne - 1] <= 0x20) --ne;
      while (vb < ve && text[vb] <= 0x20) ++vb;
      while (ve > vb && text[ve - 1] <= 0x20) --ve;

      std::string name(reinterpret_cast<const char*>(text.data() + nb), ne - nb);
      std::string value(reinterpret_cast<const char*>(text.data() + vb), ve - vb);

      if (!tags.items.empty() && nameEquals(tags.items.back().first, name)) {
        tags.items.back().second += "\n";
        tags.items.back().second += value;
      } else if (!name.empty()) {
        tags.items.emplace_back(std::move(name), std::move(value));
      }
    }

    if (lineEnd >= text.size()) break;
    i = lineEnd + 1;
  }

  for (const auto& [name, value] : tags.items) {
    if (nameEquals(name, "utf8") && value == "1") tags.declaresUtf8 = true;
  }
  return tags;
}

std::string readCString(std::span<const std::uint8_t> b) {
  std::string s;
  for (std::uint8_t c : b) {
    if (c == 0) break;
    s.push_back(static_cast<char>(c));
  }
  return s;
}

// ---- THE PSF2 FILESYSTEM WALK (docs/123 §123.1) ------------------------------------------------
//
// Layout and the root-relative offset rule are spelled out in psf_file.h; eng_psf2.cc's
// `load_file_ex` is the reference implementation this mirrors, and `scratch/ps2/psf2tool.py`
// is the probe that proved a rebuilt container round-trips byte-identically through the oracle.
//
// Bounds enforced here: per-file uncompressed size (kMaxPsf2FileSize), directory nesting
// (kPsf2MaxDirDepth), entry-count arithmetic against the FS size (no 64-bit overflow), no
// path components that could climb or split ('/' '\\' '.' '..'), and a visited set over
// directory offsets so a crafted cycle cannot re-walk the same block.

bool psf2NameOk(std::string_view name) {
  if (name.empty() || name.size() >= 36) return false;
  if (name == "." || name == "..") return false;
  return name.find('/') == std::string_view::npos && name.find('\\') == std::string_view::npos;
}

Result<std::vector<std::pair<std::string, std::vector<std::uint8_t>>>>
parsePsf2Filesystem(std::span<const std::uint8_t> fs) {
  using FileList = std::vector<std::pair<std::string, std::vector<std::uint8_t>>>;
  if (fs.size() < 4) {
    return failResult<FileList>(Code::CorruptHeader,
                                "filesystem is " + hexSize(fs.size()) +
                                    " bytes, shorter than the 4-byte entry count");
  }
  struct Job {
    std::size_t dirOff;
    std::string prefix;
    int depth;
  };
  std::vector<Job> stack;
  stack.push_back(Job{0, std::string{}, 0});
  std::vector<bool> visitedDir(fs.size() / 4 + 1, false);
  FileList out;

  while (!stack.empty()) {
    const Job job = stack.back();
    stack.pop_back();
    if (job.depth > kPsf2MaxDirDepth) {
      return failResult<FileList>(Code::CorruptHeader,
                                  "directory nesting past " + std::to_string(kPsf2MaxDirDepth) +
                                      " levels at offset " + hexSize(job.dirOff),
                                  job.dirOff);
    }
    if (job.dirOff + 4 > fs.size()) {
      return failResult<FileList>(Code::CorruptHeader,
                                  "directory block at " + hexSize(job.dirOff) +
                                      " starts past the end of the filesystem",
                                  job.dirOff);
    }
    const std::size_t visitSlot = job.dirOff / 4;
    if (visitSlot >= visitedDir.size() || visitedDir[visitSlot]) {
      return failResult<FileList>(Code::CorruptHeader,
                                  "directory block at " + hexSize(job.dirOff) +
                                      " is already on the walk (cycle)",
                                  job.dirOff);
    }
    visitedDir[visitSlot] = true;

    const std::uint32_t count = readLe32(fs, job.dirOff);
    const std::uint64_t entriesEnd =
        static_cast<std::uint64_t>(job.dirOff) + 4 + static_cast<std::uint64_t>(count) * 48;
    if (entriesEnd > fs.size()) {
      return failResult<FileList>(Code::CorruptHeader,
                                  "directory at " + hexSize(job.dirOff) + " declares " +
                                      std::to_string(count) +
                                      " entries, which run past the filesystem end",
                                  job.dirOff);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t e = job.dirOff + 4 + static_cast<std::size_t>(i) * 48;
      const std::string name = readCString(fs.subspan(e, 36));
      if (!psf2NameOk(name)) {
        return failResult<FileList>(Code::CorruptHeader,
                                    "filesystem entry name '" + name + "' at " + hexSize(e) +
                                        " is empty or carries a path separator",
                                    e);
      }
      const std::uint32_t offs = readLe32(fs, e + 36);
      const std::uint32_t uncomp = readLe32(fs, e + 40);
      const std::uint32_t bsize = readLe32(fs, e + 44);
      const std::string full = job.prefix + name;
      if (uncomp == 0 && bsize == 0) {
        if (offs >= fs.size()) {
          return failResult<FileList>(Code::CorruptHeader,
                                      "subdirectory '" + full + "' block at " + hexSize(offs) +
                                          " is past the filesystem end",
                                      e);
        }
        stack.push_back(Job{offs, full + "/", job.depth + 1});
        continue;
      }
      if (bsize == 0) {
        return failResult<FileList>(Code::CorruptHeader,
                                    "file '" + full + "' has " + hexSize(uncomp) +
                                        " bytes but a zero block size",
                                    e);
      }
      if (uncomp > kMaxPsf2FileSize) {
        return failResult<FileList>(Code::CorruptHeader,
                                    "file '" + full + "' declares " + hexSize(uncomp) +
                                        ", over the " + hexSize(kMaxPsf2FileSize) + " per-file bound",
                                    e);
      }
      const std::uint64_t blocks =
          (static_cast<std::uint64_t>(uncomp) + bsize - 1) / bsize;
      const std::uint64_t tableBytes = blocks * 4;
      if (offs > fs.size() || tableBytes > fs.size() - offs) {
        return failResult<FileList>(Code::CorruptHeader,
                                    "file '" + full + "' block table at " + hexSize(offs) +
                                        " runs past the filesystem end",
                                    e);
      }
      std::vector<std::uint8_t> data;
      data.reserve(uncomp);
      std::size_t pos = static_cast<std::size_t>(offs) + static_cast<std::size_t>(tableBytes);
      for (std::uint64_t b = 0; b < blocks; ++b) {
        const std::uint32_t usize = readLe32(fs, static_cast<std::size_t>(offs) + b * 4);
        if (usize == 0 || usize > kMaxPsf2FileSize || usize > fs.size() - pos) {
          return failResult<FileList>(Code::CorruptHeader,
                                      "file '" + full + "' block " + std::to_string(b) +
                                          " has compressed size " + hexSize(usize) +
                                          " outside the filesystem",
                                      e);
        }
        auto part = inflateAll(fs.subspan(pos, usize), kMaxPsf2FileSize);
        if (!part.ok()) {
          part.error.detail = "file '" + full + "' block " + std::to_string(b) +
                              ": " + part.error.detail;
          return failResult<FileList>(part.error.code, part.error.detail, e);
        }
        if (data.size() + part.value.size() > uncomp) {
          return failResult<FileList>(Code::CorruptHeader,
                                      "file '" + full + "' inflates past its declared " +
                                          hexSize(uncomp) + " bytes",
                                      e);
        }
        data.insert(data.end(), part.value.begin(), part.value.end());
        pos += usize;
      }
      if (data.size() != uncomp) {
        return failResult<FileList>(Code::CorruptHeader,
                                    "file '" + full + "' inflated to " + hexSize(data.size()) +
                                        " bytes, declared " + hexSize(uncomp),
                                    e);
      }
      out.emplace_back(std::move(full), std::move(data));
    }
  }
  Result<FileList> result;
  result.value = std::move(out);
  return result;
}

}  // namespace

// ---------------------------------------------------------------------------
// public helpers
// ---------------------------------------------------------------------------

std::uint32_t crc32(std::span<const std::uint8_t> data) {
  return static_cast<std::uint32_t>(
      ::crc32(::crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef*>(data.data()),
              static_cast<uInt>(data.size())));
}

std::optional<double> parseTagSeconds(std::string_view value) noexcept {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
  while (!value.empty() &&
         (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) {
    value.remove_suffix(1);
  }
  if (value.empty()) return std::nullopt;

  double total = 0.0;
  std::string_view secondsPart = value;
  if (const std::size_t colon = value.find(':'); colon != std::string_view::npos) {
    // mm:ss - the part before the colon is whole minutes.
    const std::string_view minutesPart = value.substr(0, colon);
    if (minutesPart.empty()) return std::nullopt;
    double minutes = 0.0;
    for (const char c : minutesPart) {
      if (c < '0' || c > '9') return std::nullopt;
      minutes = minutes * 10.0 + static_cast<double>(c - '0');
    }
    total = minutes * 60.0;
    secondsPart = value.substr(colon + 1);
  }
  if (secondsPart.empty()) return std::nullopt;

  // The seconds part must be digits with at most one dot and nothing else. std::stod accepts "1e3"
  // and " 12abc", and a duration tag is not a place to be permissive: a misread length plays a song
  // for the wrong time, or not at all.
  bool seenDot = false;
  std::size_t integerDigits = 0;
  std::size_t fractionalDigits = 0;
  for (const char c : secondsPart) {
    if (c == '.') {
      if (seenDot) return std::nullopt;
      seenDot = true;
    } else if (c >= '0' && c <= '9') {
      if (seenDot) {
        ++fractionalDigits;
      } else {
        ++integerDigits;
      }
    } else {
      return std::nullopt;
    }
  }
  if (integerDigits == 0) return std::nullopt;
  if (seenDot && fractionalDigits == 0) return std::nullopt;

  try {
    total += std::stod(std::string(secondsPart));
  } catch (...) {
    return std::nullopt;
  }
  if (!(total >= 0.0)) return std::nullopt;
  return total;
}

std::optional<std::string> Tags::find(std::string_view name) const {
  for (const auto& [n, v] : items) {
    if (nameEquals(n, name)) return v;
  }
  return std::nullopt;
}

void Tags::set(std::string name, std::string value) {
  for (auto& [n, v] : items) {
    if (nameEquals(n, name)) {
      v = std::move(value);
      return;
    }
  }
  items.emplace_back(std::move(name), std::move(value));
}

// ---------------------------------------------------------------------------
// parsing
// ---------------------------------------------------------------------------

Result<PsxExe> parseExe(std::span<const std::uint8_t> exe) {
  if (exe.size() < 0x800) {
    return failResult<PsxExe>(Code::BadPsxExe,
                              "program is " + hexSize(exe.size()) + ", smaller than a PS-X EXE header (0x800)");
  }
  if (!startsWith(exe, "PS-X EXE")) {
    return failResult<PsxExe>(Code::BadPsxExe, "missing \"PS-X EXE\" signature at offset 0");
  }

  PsxExe out;
  out.initialPc = readLe32(exe, 0x10);
  out.textVma = readLe32(exe, 0x18);
  out.textSize = readLe32(exe, 0x1C);
  out.initialSp = readLe32(exe, 0x30);
  out.region = readCString(exe.subspan(0x4C, 0x800 - 0x4C));

  const std::uint64_t end = static_cast<std::uint64_t>(0x800) + out.textSize;
  if (end > exe.size()) {
    return failResult<PsxExe>(Code::BadPsxExe,
                              "text section (0x800+" + hex32(out.textSize) + ") runs past the program end (" +
                                  hexSize(exe.size()) + ")");
  }
  out.text = exe.subspan(0x800, out.textSize);
  return Result<PsxExe>{std::move(out), Error{}};
}

Result<Psf> parse(std::span<const std::uint8_t> fileBytes) {
  if (fileBytes.size() < kHeaderSize) {
    return failResult<Psf>(Code::TooSmall,
                           "file is " + hexSize(fileBytes.size()) + ", smaller than the 16-byte PSF header");
  }
  if (!startsWith(fileBytes, "PSF")) {
    return failResult<Psf>(Code::BadSignature, "first three bytes are not \"PSF\"");
  }

  const std::uint8_t version = fileBytes[3];
  const bool nds2sf = version == kNds2sfVersion;
  const bool psf2 = version == kPsf2Version;
  if (version != kPsf1Version && !nds2sf && !psf2) {
    return failResult<Psf>(Code::UnsupportedVersion,
                           "version byte is 0x" + std::to_string(version) +
                               "; only PSF1 (0x01, PlayStation), PSF2 (0x02, PS2) and 2SF (0x24, "
                               "Nintendo DS) are "
                               "supported (SSF/GSF/SNSF/NCSF are out of scope)",
                           3);
  }

  const std::uint32_t reservedSize = readLe32(fileBytes, 4);
  const std::uint32_t programSize = readLe32(fileBytes, 8);
  const std::uint32_t storedCrc = readLe32(fileBytes, 12);

  // PSF2 CANNOT HAVE A PROGRAM SECTION: the engine's own loader prints "ERROR: PSF2 can't have a
  // program section" (eng_psf2.cc) and the real corpus has N = 0 in all 92 fixtures + the library.
  if (psf2 && programSize != 0) {
    return failResult<Psf>(Code::UnsupportedVersion,
                           "PSF2 declares a " + hexSize(programSize) +
                               "-byte program section; PSF2 stores its content in the reserved "
                               "area (the filesystem) and must have an empty program",
                           8);
  }
  // THE BOUND IS PER VERSION. A PSF1 program is a PS-X EXE image and the spec's limit is the right
  // ceiling; a 2SF program is a DS ARM7 firmware image whose measured size is up to ~20 MB (the CT DS
  // library), so it takes kMax2sfProgramSize instead. Keeping the PS1 limit for 0x24 would refuse
  // every real DS library. PSF2's program is always empty (checked above); its reserved area — the
  // filesystem — takes kMaxPsf2ReservedSize.
  const std::uint32_t maxProgramSize = nds2sf ? kMax2sfProgramSize : kMaxProgramSize;
  if (programSize > maxProgramSize) {
    return failResult<Psf>(Code::CorruptHeader,
                           "program size " + hexSize(programSize) + " exceeds the " +
                               (nds2sf ? "2SF" : "PSF spec") + " limit " +
                               hexSize(static_cast<std::size_t>(maxProgramSize)),
                           8);
  }
  if (psf2 && reservedSize > kMaxPsf2ReservedSize) {
    return failResult<Psf>(Code::CorruptHeader,
                           "PSF2 reserved area (filesystem) is " + hexSize(reservedSize) +
                               ", over the " + hexSize(kMaxPsf2ReservedSize) + " bound",
                           4);
  }

  const std::uint64_t need = static_cast<std::uint64_t>(kHeaderSize) + reservedSize + programSize;
  if (need > fileBytes.size()) {
    return failResult<Psf>(Code::CorruptHeader,
                           "header describes " + hexSize(static_cast<std::size_t>(need)) +
                               " but the file is " + hexSize(fileBytes.size()),
                           4);
  }

  const auto reserved = fileBytes.subspan(kHeaderSize, reservedSize);
  const auto program = fileBytes.subspan(kHeaderSize + reservedSize, programSize);

  // The CRC covers the *compressed* program bytes — and is only defined when there IS a program
  // (Corlett's rule: mandatory for the program, meaningless for an empty one; a PSF2 always has N=0).
  if (programSize > 0) {
    const std::uint32_t actualCrc = crc32(program);
    if (actualCrc != storedCrc) {
      char buf[128];
      std::snprintf(buf, sizeof(buf),
                    "stored CRC-32 0x%08X, computed 0x%08X over %u compressed bytes", storedCrc,
                    actualCrc, programSize);
      return failResult<Psf>(Code::CrcMismatch, buf, 12);
    }
  }

  Result<Psf> parsed{};
  parsed.value.header = Header{version, reservedSize, programSize, storedCrc};
  parsed.value.reserved.assign(reserved.begin(), reserved.end());
  parsed.value.program.assign(program.begin(), program.end());

  if (programSize > 0) {
    auto inflated = inflateAll(program, maxProgramSize);
    if (!inflated.ok()) {
      inflated.error.detail = "while decompressing the program: " + inflated.error.detail;
      return failResult<Psf>(inflated.error.code, inflated.error.detail, 16 + reservedSize);
    }
    parsed.value.exe = std::move(inflated.value);
  }

  // ---- THE PSF2 FILESYSTEM (version 0x02): the reserved area is the content --------------------
  if (psf2) {
    auto files = parsePsf2Filesystem(reserved);
    if (!files.ok()) {
      files.error.detail = "while walking the PSF2 filesystem: " + files.error.detail;
      return failResult<Psf>(files.error.code, files.error.detail, 16);
    }
    parsed.value.isPsf2 = true;
    parsed.value.psf2Files = std::move(files.value);
  }

  // ---- THE 2SF PROGRAM PREFIX (version 0x24) --------------------------------------------------
  //
  // `u32 loadAddress, u32 dataSize, data[dataSize]`. The size is validated against the decompressed
  // program: a program that claims more payload than it carries is corrupt, and one that carries more
  // than it claims is accepted at its declared size (a later frame of the PSF-family spec could add a
  // trailer, and refusing that would be a false negative on a readable file).
  if (nds2sf) {
    if (parsed.value.exe.size() < kProgramPrefixSize) {
      return failResult<Psf>(Code::CorruptHeader,
                             "2SF program is " + hexSize(parsed.value.exe.size()) +
                                 " bytes, shorter than the 8-byte load-address/data-size prefix",
                             16 + reservedSize);
    }
    const std::span<const std::uint8_t> exeSpan(parsed.value.exe);
    const std::uint32_t loadAddress = readLe32(exeSpan, 0);
    const std::uint32_t dataSize = readLe32(exeSpan, 4);
    if (static_cast<std::uint64_t>(kProgramPrefixSize) + dataSize > parsed.value.exe.size()) {
      return failResult<Psf>(Code::CorruptHeader,
                             "2SF program declares " + hexSize(dataSize) + " payload bytes after its "
                             "8-byte prefix but the decompressed program is " +
                                 hexSize(parsed.value.exe.size()),
                             16 + reservedSize);
    }
    parsed.value.isNds2sf = true;
    parsed.value.psfLoadAddress = loadAddress;
    parsed.value.psfDataSize = dataSize;
  }

  const auto tail = fileBytes.subspan(kHeaderSize + reservedSize + programSize);
  parsed.value.tagSection.assign(tail.begin(), tail.end());
  if (startsWith(tail, "[TAG]")) {
    parsed.value.hasTagSection = true;
    parsed.value.tags = parseTagText(tail.subspan(kTagSignatureSize));
  }

  return parsed;
}

Result<Psf> parseFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    return failResult<Psf>(Code::Io, "cannot open " + akseq::base::pathText(path));
  }
  const std::streamoff size = in.tellg();
  if (size < 0) return failResult<Psf>(Code::Io, "cannot size " + akseq::base::pathText(path));
  in.seekg(0);

  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  if (size > 0 && !in.read(reinterpret_cast<char*>(bytes.data()), size)) {
    return failResult<Psf>(Code::Io, "short read on " + akseq::base::pathText(path));
  }

  auto result = parse(bytes);
  if (!result.ok()) {
    result.error.detail = akseq::base::pathText(path.filename()) + ": " + result.error.detail;
  }
  return result;
}

// ---------------------------------------------------------------------------
// writing
// ---------------------------------------------------------------------------

std::span<const std::uint8_t> Psf::psf2File(std::string_view path) const noexcept {
  if (!isPsf2) return {};
  for (const auto& [name, bytes] : psf2Files) {
    if (name == path) return bytes;
  }
  return {};
}

Result<std::vector<std::uint8_t>> serialize(const Psf& psf, const WriteOptions& options) {
  // PSF1-ONLY ON THE WAY OUT. Writing a 2SF would need the version byte preserved and the original
  // program's `u32 loadAddress, u32 dataSize` prefix re-emitted around the payload; this build reads
  // DS sets and exports them to the PlayStation (FF9) target, so there is no caller and no test for a
  // 2SF writer. Refusing with a code beats writing a file whose version byte and body disagree.
  // A DEFAULT-CONSTRUCTED Psf HAS `header.version == 0`, and callers that BUILD a container (the tests and
  // the tag-override paths) rely on `serialize` stamping PSF1 into it. Version 0 is therefore read as "a
  // PSF1 to be stamped", not as a family to refuse; any explicit other version (0x24 and everything else)
  // is refused by name, because a 2SF body written under a PSF1 byte would be an unplayable file.
  const std::uint8_t version = psf.header.version == 0 ? kPsf1Version : psf.header.version;
  if (version != kPsf1Version) {
    return failResult<std::vector<std::uint8_t>>(
        Code::UnsupportedVersion,
        "writing a PSF-family version " + hex32(version) +
            " container is not implemented; this build writes PSF1 (0x01) only");
  }
  std::vector<std::uint8_t> program;
  const bool mayPreserve = options.preserveOriginalProgram && !psf.program.empty();

  if (mayPreserve) {
    // Copy the stored compressed stream. Re-deflating does not generally reproduce the
    // original bytes, so this is what makes an unmodified file identical to its source.
    program = psf.program;
  } else {
    auto deflated = deflateAll(psf.exe, options.compressionLevel);
    if (!deflated.ok()) return failResult<std::vector<std::uint8_t>>(deflated.error.code, deflated.error.detail);
    program = std::move(deflated.value);
  }

  if (program.size() > kMaxProgramSize) {
    return failResult<std::vector<std::uint8_t>>(
        Code::CorruptHeader, "compressed program " + hexSize(program.size()) + " exceeds the spec limit");
  }

  std::vector<std::uint8_t> out;
  out.reserve(kHeaderSize + psf.reserved.size() + program.size() + psf.tagSection.size());

  out.push_back('P');
  out.push_back('S');
  out.push_back('F');
  out.push_back(version);
  appendLe32(out, static_cast<std::uint32_t>(psf.reserved.size()));
  appendLe32(out, static_cast<std::uint32_t>(program.size()));
  // Always recompute: the checksum is defined over the compressed bytes actually written.
  appendLe32(out, crc32(program));
  out.insert(out.end(), psf.reserved.begin(), psf.reserved.end());
  out.insert(out.end(), program.begin(), program.end());
  out.insert(out.end(), psf.tagSection.begin(), psf.tagSection.end());

  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

// ---------------------------------------------------------------------------
// `_lib` chain
// ---------------------------------------------------------------------------

namespace {

std::vector<std::string> collectLibNames(const Tags& tags) {
  std::vector<std::string> names;
  if (auto lib = tags.find("_lib")) names.push_back(*lib);
  // CORE-14: a numbered library is collected whether or not every earlier number is present. This
  // used to stop at the first gap, so a file carrying `_lib` and `_lib3` (but not `_lib2`) silently
  // lost `_lib3`. The spec's numbered libraries are contiguous by convention, but silently dropping
  // a tag is not a robustness property; `kMaxLibDepth` bounds how many can exist.
  for (int n = 2; n <= kMaxLibDepth; ++n) {
    if (auto name = tags.find("_lib" + std::to_string(n))) names.push_back(*name);
  }
  return names;
}

// Is a `_lib` value a path INSIDE the referencing file's own directory? CORE-10: the tag text was
// joined to the directory unchecked, so `_lib=..\..\..\somefile` read an arbitrary file outside the
// PSF's folder (and fed it to the PS-X EXE parser). psflib applies the same rule: a library reference
// is a sibling name, not an absolute path and not a way out of the directory.
bool libNameStaysInDirectory(const std::string& name) {
  const std::filesystem::path p(name);
  if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
  for (const auto& part : p) {
    if (part == "..") return false;
  }
  return true;
}

// WHERE A `_lib` IS LOOKED FOR WHEN IT IS NOT BESIDE THE SONG (2026-10-20).
//
// The PSF spec says a library is a SIBLING, and that stays the first and normal answer; nothing here
// changes a set that is unpacked correctly. Real sets are commonly unpacked one level deeper, or keep
// their shared library one level up from a `songs/` subfolder (or in a `lib/` inside the song folder), and
// refusing to load those is a dead end for no reason — the user's "why is CTPSX not loading when I load
// its folder?" was a CT set whose `ct.psflib` was not beside its 75 tiny song files.
//
// The search is deliberately narrow and bounded: the same RELATIVE name (a tag like `sub/lib.psflib`
// keeps its subpath) is looked for, in this order,
//   1. the song's own directory (the normal sibling),
//   2. the song's parent directory,
//   3. the song directory's own subdirectories (two levels),
//   4. the song's grandparent directory.
// SIBLING FOLDERS ARE DELIBERATELY NOT SEARCHED: taking a library from a directory beside the song's
// parent is how one set's `ff8.psflib` got attached to an unrelated minipsf (and how the writer test's
// missing-companion check could resolve against the repository's own FF8PSF set). Only ancestors of the
// song, and the song folder's own subfolders, count.
// Only exact relative names are accepted, so this can never read an arbitrary file; a `..` reference is
// still refused before any search. Hidden and build/scratch-style directories are skipped, and a small
// entry budget bounds the walk, so pointing the app at a huge tree cannot stall the load.
constexpr int kLibrarySearchEntryBudget = 4000;

bool heavyLibrarySearchDirectory(const std::filesystem::path& path) {
  const std::string name = akseq::base::pathText(path.filename());
  if (name.empty() || name == "." || name == "..") return true;
  if (name.front() == '.') return true;  // .git, .cache, ...
  return name == "build" || name == "dist" || name == "scratch" || name == "node_modules" ||
         name.rfind("build-", 0) == 0 || name.rfind("cmake-build", 0) == 0;
}

std::filesystem::path searchLibraryBelow(const std::filesystem::path& root,
                                         const std::filesystem::path& relativeName, int levels,
                                         int& budget) {
  std::vector<std::filesystem::path> level{root};
  for (int depth = 0; depth < levels; ++depth) {
    std::vector<std::filesystem::path> next;
    for (const std::filesystem::path& base : level) {
      std::error_code ec;
      std::filesystem::directory_iterator it(base, std::filesystem::directory_options::skip_permission_denied,
                                             ec);
      const std::filesystem::directory_iterator end;
      for (; it != end && !ec; it.increment(ec)) {
        if (--budget <= 0) return {};
        std::error_code dirEc;
        if (!it->is_directory(dirEc)) continue;
        const std::filesystem::path& child = it->path();
        if (heavyLibrarySearchDirectory(child)) continue;
        std::error_code fileEc;
        const std::filesystem::path candidate = child / relativeName;
        if (std::filesystem::is_regular_file(candidate, fileEc)) return candidate;
        next.push_back(child);
      }
    }
    level.swap(next);
    if (level.empty()) break;
  }
  return {};
}

std::filesystem::path findLibraryNear(const std::filesystem::path& songDirectory,
                                      const std::string& relativeName) {
  std::error_code ec;
  const std::filesystem::path relative(relativeName);
  const std::filesystem::path beside = songDirectory / relative;
  if (std::filesystem::is_regular_file(beside, ec)) return beside;

  const std::filesystem::path parent = songDirectory.parent_path();
  int budget = kLibrarySearchEntryBudget;
  // A LIBRARY IS NEVER TAKEN FROM A SIBLING FOLDER. An earlier revision also searched the parent's own
  // subdirectories, and that was wrong twice: it let the writer test's `ff8.psflib` minipsf resolve against
  // the repository's `FF8PSF/ff8.psflib` (a test that checks a missing companion can never pass when a
  // same-named file exists next door), and in real use it can silently attach one set's library to another
  // set's songs. The rule is now: the song's own folder, its ancestors up to two levels, and the song
  // folder's own subfolders — never a directory beside any of the song's ancestors' children.
  if (!parent.empty() && parent != songDirectory) {
    const std::filesystem::path up = parent / relative;
    if (std::filesystem::is_regular_file(up, ec)) return up;
    if (auto found = searchLibraryBelow(songDirectory, relative, 2, budget); !found.empty()) {
      return found;
    }
    const std::filesystem::path grandparent = parent.parent_path();
    if (!grandparent.empty() && grandparent != parent) {
      const std::filesystem::path upTwo = grandparent / relative;
      if (std::filesystem::is_regular_file(upTwo, ec)) return upTwo;
    }
  } else if (auto found = searchLibraryBelow(songDirectory, relative, 2, budget); !found.empty()) {
    return found;
  }
  return {};
}


// The options of the ONE walk both public entry points share. `allowMissingLibraries` is the only
// behavioural difference between strict `loadChain` and tolerant `loadChainAllowMissingLibraries`: every
// other rule (a reference that leaves the directory, depth overflow, a library that exists but is corrupt)
// is enforced in the same place, so the two forms cannot drift apart in what they refuse or in what order
// they emit. See psf_file.h for the tolerance contract and the placement of `self`.
struct ChainWalkOptions {
  bool allowMissingLibraries = false;
  ChainLoadReport* report = nullptr;
};

Result<std::vector<Psf>> loadChainRec(const std::filesystem::path& path, int maxDepth, int depth,
                                      const ChainWalkOptions& options) {
  if (depth > maxDepth) {
    return failResult<std::vector<Psf>>(
        Code::LibDepthExceeded,
        "`_lib` recursion exceeded " + std::to_string(maxDepth) + " levels at " + akseq::base::pathText(path.filename()));
  }

  auto selfResult = parseFile(path);
  if (!selfResult.ok()) return failResult<std::vector<Psf>>(selfResult.error.code, selfResult.error.detail);

  Psf self = std::move(selfResult.value);
  const std::vector<std::string> libNames = collectLibNames(self.tags);
  const std::filesystem::path dir = path.parent_path();

  std::vector<Psf> chain;
  // `self` goes after the chain of the FIRST reference that resolves; any numbered libraries follow it.
  // In the strict form every reference resolves, so this is exactly the documented d, b, a, c order (and
  // for a file carrying only `_lib2`, self still follows lib2's chain, as before). In the tolerant form a
  // missing reference is skipped, and if none resolves `self` is the whole chain -- the individual-PSF
  // fallback: the file's own enclosed data is what plays.
  bool selfPlaced = false;

  for (const std::string& libName : libNames) {
    if (!libNameStaysInDirectory(libName)) {
      return failResult<std::vector<Psf>>(
          Code::CorruptHeader, akseq::base::pathText(path.filename()) + " references `" + libName +
                                   "`, which leaves the PSF's own directory; a library reference must "
                                   "name a sibling file");
    }
    const std::filesystem::path libPath = findLibraryNear(dir, libName);
    if (libPath.empty()) {
      if (!options.allowMissingLibraries) {
        return failResult<std::vector<Psf>>(
            Code::LibMissing, akseq::base::pathText(path.filename()) + " references `" + libName +
                                  "`, which is not beside it and could not be found in the folders around "
                                  "it (" + akseq::base::pathText(dir / libName) + ")");
      }
      // Tolerant: skip and report, in encounter order. This is the ONLY branch the two forms differ in.
      if (options.report != nullptr) options.report->missingLibraries.push_back(libName);
      continue;
    }
    auto sub = loadChainRec(libPath, maxDepth, depth + 1, options);
    if (!sub.ok()) return failResult<std::vector<Psf>>(sub.error.code, sub.error.detail);
    for (auto& member : sub.value) {
      // EVERY MEMBER THE RECURSION BROUGHT IN IS A LIBRARY TO US, even though it was `self` in its own
      // call. The flag is what lets `flatten` find the SONG member's 2SF overlay when the chain has
      // more than one level (a library that itself names a library).
      member.isSongMember = false;
      chain.push_back(std::move(member));
    }
    if (!selfPlaced) {
      self.isSongMember = true;
      chain.push_back(self);
      selfPlaced = true;
    }
  }

  if (!selfPlaced) {
    self.isSongMember = true;
    chain.push_back(std::move(self));
  }
  return Result<std::vector<Psf>>{std::move(chain), Error{}};
}

}  // namespace

Result<std::vector<Psf>> loadChain(const std::filesystem::path& psfPath, int maxDepth) {
  std::error_code ec;
  const std::filesystem::path absPath = std::filesystem::absolute(psfPath, ec);
  return loadChainRec(ec ? psfPath : absPath, maxDepth, 0, ChainWalkOptions{});
}

Result<std::vector<Psf>> loadChainAllowMissingLibraries(const std::filesystem::path& psfPath,
                                                       ChainLoadReport* report, int maxDepth) {
  // The report describes THIS call, never a previous one; clear it before a walk that could fail.
  if (report != nullptr) report->missingLibraries.clear();
  std::error_code ec;
  const std::filesystem::path absPath = std::filesystem::absolute(psfPath, ec);
  ChainWalkOptions options;
  options.allowMissingLibraries = true;
  options.report = report;
  return loadChainRec(ec ? psfPath : absPath, maxDepth, 0, options);
}

namespace {

// THE 2SF MERGE (version 0x24). Every member contributes `data[dataSize]` at its own `loadAddress`,
// deepest first; the song's tiny overlay is therefore applied last and wins. VGMTrans's `overlay()`
// in `PSFLoader.cpp` is this exact algorithm, including "extend the image with zeros when an overlay
// lands outside it".
//
// A 2SF member's program is `u32 loadAddress, u32 dataSize, data[dataSize]`; `parse()` has already
// validated the prefix and the declared size, so this only has to bound the RESULT (a crafted chain
// could otherwise ask for a multi-gigabyte image through a huge load address).
Result<Program> flatten2sf(const std::vector<Psf>& chain) {
  struct Part {
    std::uint32_t address = 0;
    std::span<const std::uint8_t> data{};
  };
  std::vector<Part> parts;
  parts.reserve(chain.size());
  std::uint64_t start = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t end = 0;
  for (const Psf& member : chain) {
    if (!member.isNds2sf) {
      return failResult<Program>(Code::UnsupportedVersion,
                                 "the chain mixes a PSF1 member with 2SF members; a 2SF chain must be "
                                 "2SF throughout");
    }
    if (static_cast<std::uint64_t>(kProgramPrefixSize) + member.psfDataSize > member.exe.size()) {
      return failResult<Program>(Code::CorruptHeader,
                                 "a 2SF member declares " + hexSize(member.psfDataSize) +
                                     " payload bytes after its 8-byte prefix but carries " +
                                     hexSize(member.exe.size()) + " bytes of program");
    }
    const std::span<const std::uint8_t> data = member.overlayData();
    if (data.empty()) continue;  // an empty program contributes nothing
    start = std::min(start, static_cast<std::uint64_t>(member.psfLoadAddress));
    end = std::max(end, static_cast<std::uint64_t>(member.psfLoadAddress) + data.size());
    parts.push_back(Part{member.psfLoadAddress, data});
  }
  if (parts.empty()) {
    return failResult<Program>(Code::CorruptHeader, "every 2SF member of the chain carries an empty program");
  }
  if (end <= start) {
    return failResult<Program>(Code::CorruptHeader, "2SF flattened image would be empty");
  }
  if (end - start > kMax2sfImageSize) {
    return failResult<Program>(Code::CorruptHeader,
                               "2SF flattened image would span " + hexSize(static_cast<std::size_t>(end - start)) +
                                   " bytes (0x" + hex32(static_cast<std::uint32_t>(start)) + "..0x" +
                                   hex32(static_cast<std::uint32_t>(end)) + "), beyond the 128 MB a 2SF chain "
                                   "can address");
  }

  Program program;
  program.loadVma = static_cast<std::uint32_t>(start);
  program.endVma = static_cast<std::uint32_t>(end);
  program.image.assign(static_cast<std::size_t>(end - start), 0);
  for (const Part& part : parts) {
    std::copy(part.data.begin(), part.data.end(),
              program.image.begin() + static_cast<std::ptrdiff_t>(part.address - program.loadVma));
  }

  // THE SONG SELECTION, carried separately because it is two bytes inside a 20 MB image. `loadChain`
  // marks the file the user opened; a hand-built vector (tests) has no marker, so the shallowest
  // member carrying an overlay is used instead — which for the two-member [library, song] shape the
  // DS sets have is the same answer.
  const Psf* song = nullptr;
  for (const Psf& member : chain) {
    if (member.isSongMember) song = &member;
  }
  if (song == nullptr) {
    for (const Psf& member : chain) {
      if (!member.overlayData().empty()) song = &member;
    }
  }
  if (song != nullptr) {
    program.overlayVma = song->psfLoadAddress;
    const auto overlay = song->overlayData();
    program.overlay.assign(overlay.begin(), overlay.end());
  }
  return Result<Program>{std::move(program), Error{}};
}

}  // namespace

Result<Program> flatten(const std::vector<Psf>& chainDeepestFirst) {
  if (chainDeepestFirst.empty()) {
    return failResult<Program>(Code::CorruptHeader, "empty `_lib` chain");
  }

  // A PSF2 has no program image at all — its content is `psf2Files` (docs/123 §123.1), and the FFX
  // input driver reads that directly. Flattening one (or a chain containing one) describes nothing.
  for (const Psf& member : chainDeepestFirst) {
    if (member.isPsf2) {
      return failResult<Program>(Code::UnsupportedVersion,
                                 "flatten() builds a PS-X EXE image; a PSF2 chain carries a "
                                 "filesystem instead (read Psf::psf2Files)");
    }
  }

  // A chain is ONE format: a 2SF song cannot overlay a PS-X EXE, and a PSF1 song cannot overlay an
  // ARM7 firmware image. Checked here rather than failing later inside a decoder with a vague message.
  const bool nds2sf = chainDeepestFirst.front().isNds2sf;
  for (const Psf& member : chainDeepestFirst) {
    if (member.isNds2sf != nds2sf) {
      return failResult<Program>(Code::UnsupportedVersion,
                                 "the `_lib` chain mixes PSF1 and 2SF members, so it does not describe one "
                                 "program image");
    }
  }
  if (nds2sf) return flatten2sf(chainDeepestFirst);

  std::vector<PsxExe> exes;
  exes.reserve(chainDeepestFirst.size());
  for (const auto& member : chainDeepestFirst) {
    auto exe = parseExe(member.exe);
    if (!exe.ok()) return failResult<Program>(exe.error.code, exe.error.detail);
    exes.push_back(std::move(exe.value));
  }

  // CORE-06: bounds are computed in 64 bits and validated BEFORE anything is allocated. The old code
  // folded `textVma + textSize` in 32 bits, then allocated `end - start`, and only afterwards checked
  // that each section fits -- so a crafted chain (library at 0x1000, song at 0xFFFFFF00) asked for
  // just under 4 GiB and let `std::bad_alloc` escape through a Result API. 8 MB is the physical window
  // the guest can address and far beyond any real PSF chain (FF7's psflib is under 1 MB).
  constexpr std::uint64_t kMaxFlatImageSize = 0x00800000u;
  std::uint64_t start = exes.front().textVma;
  std::uint64_t end = static_cast<std::uint64_t>(exes.front().textVma) + exes.front().textSize;
  for (const auto& e : exes) {
    start = std::min(start, static_cast<std::uint64_t>(e.textVma));
    end = std::max(end, static_cast<std::uint64_t>(e.textVma) + e.textSize);
  }
  if (end <= start) {
    return failResult<Program>(Code::BadPsxExe, "flattened image would be empty");
  }
  if (end - start > kMaxFlatImageSize) {
    return failResult<Program>(Code::CorruptHeader,
                               "flattened image would span " + hexSize(static_cast<std::size_t>(end - start)) +
                                   " bytes (0x" + hex32(static_cast<std::uint32_t>(start)) + "..0x" +
                                   hex32(static_cast<std::uint32_t>(end)) +
                                   "), beyond the 8 MB a PSF chain can address");
  }

  // Validate every member against the range BEFORE allocating the image (the old order allocated
  // first, which is what made the crafted chain expensive rather than merely refused).
  for (const auto& e : exes) {
    if (static_cast<std::uint64_t>(e.textVma) < start ||
        static_cast<std::uint64_t>(e.textVma) + e.textSize > end) {
      return failResult<Program>(Code::BadPsxExe,
                                 "text section " + hex32(e.textVma) + "+" + hex32(e.textSize) +
                                     " does not fit the image range " + hex32(static_cast<std::uint32_t>(start)) +
                                     ".." + hex32(static_cast<std::uint32_t>(end)));
    }
  }

  Program program;
  // Initial PC and SP come from the deepest library, not from the overlay. [dossier 2.4]
  program.initialPc = exes.front().initialPc;
  program.initialSp = exes.front().initialSp;
  program.loadVma = static_cast<std::uint32_t>(start);
  program.endVma = static_cast<std::uint32_t>(end);
  program.image.assign(static_cast<std::size_t>(end - start), 0);

  // Apply in order, so a later member overwrites an earlier one: the overlay replaces the
  // placeholder region inside the library image.
  for (const auto& e : exes) {
    std::copy(e.text.begin(), e.text.end(),
              program.image.begin() + static_cast<std::ptrdiff_t>(e.textVma - program.loadVma));
  }

  return Result<Program>{std::move(program), Error{}};
}

Result<Psf> makeSelfContained(const Psf& song, const Psf& library, const Program& flat,
                             const std::vector<std::uint8_t>& image) {
  // A 2SF member has no PS-X EXE header to carry, and this build exports DS songs to the PlayStation
  // target (FF9), not back into a DS container.
  // A version of 0 is a default-constructed Psf (the tests and tag-override callers build one); it is
  // stamped PSF1 by `serialize`, so it is a PSF1 member here too.
  const auto isPsf1Version = [](std::uint8_t version) {
    return version == 0 || version == kPsf1Version;
  };
  if (!isPsf1Version(song.header.version) || !isPsf1Version(library.header.version)) {
    return failResult<Psf>(Code::UnsupportedVersion,
                           "makeSelfContained is PSF1-only: a 2SF member has no PS-X EXE header");
  }
  // The PS-X EXE header is 0x800 bytes before the text. `psf::kHeaderSize` is NOT this: it is the
  // 16-byte PSF *container* header, and confusing the two patched 0x800 bytes early once already.
  constexpr std::size_t kPsxExeHeaderSize = 0x800;
  if (library.exe.size() < kPsxExeHeaderSize) {
    return failResult<Psf>(Code::BadPsxExe, "makeSelfContained: the library program is shorter than a "
                                            "PS-X EXE header");
  }
  if (image.empty()) {
    return failResult<Psf>(Code::CorruptHeader, "makeSelfContained: the image is empty");
  }

  Psf out = song;
  out.exe.assign(kPsxExeHeaderSize + image.size(), 0);
  std::copy_n(library.exe.begin(), kPsxExeHeaderSize, out.exe.begin());

  const auto putLe32 = [&out](std::size_t at, std::uint32_t v) {
    out.exe[at + 0] = static_cast<std::uint8_t>(v & 0xFF);
    out.exe[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    out.exe[at + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    out.exe[at + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
  };
  // The text's own address and size, in the header's own fields. The entry point (0x10) and stack
  // (0x30) stay the library's, which is where the driver starts. [dossier 2.4]
  putLe32(0x18, flat.loadVma);
  putLe32(0x1C, static_cast<std::uint32_t>(image.size()));
  std::copy(image.begin(), image.end(), out.exe.begin() + kPsxExeHeaderSize);

  // NO `_lib` ANYWHERE, and say so: a player that still found a library reference would overlay the
  // song back onto the ORIGINAL bank and undo the whole point of merging. Numbered libraries are
  // removed for EVERY number, not just 2..5: `collectLibNames` now accepts a gap (CORE-14), so a
  // surviving `_lib6` would re-introduce exactly the overlay this function exists to prevent.
  std::erase_if(out.tags.items, [](const auto& p) {
    if (p.first == "_lib") return true;
    if (p.first.size() <= 4 || p.first.compare(0, 4, "_lib") != 0) return false;
    for (std::size_t i = 4; i < p.first.size(); ++i) {
      if (p.first[i] < '0' || p.first[i] > '9') return false;
    }
    return true;
  });

  // The tag SECTION is carried verbatim by `serialize`, so it has to be rebuilt here rather than left
  // pointing at the old tag text.
  out.tags.set("_selfcontained", "1");
  rebuildTagSection(out);
  // The stored compressed program is stale now; `serialize` re-deflates from `exe`.
  out.program.clear();
  return Result<Psf>{std::move(out), Error{}};
}

// ---------------------------------------------------------------------------
// The tag section, derived from the tags
// ---------------------------------------------------------------------------

void rebuildTagSection(Psf& psf) {
  // THE INVARIANT THIS EXISTS FOR: `serialize` writes `tagSection` VERBATIM and never looks at `tags`, so a
  // caller that edits `psf.tags` and does not call this writes the file with the OLD tags. That is not a
  // theoretical trap -- it cost a measured round trip on the FF5 export, where the overrides were applied to
  // `tags` and the exported file kept the host container's `title`, `length` and `fade` exactly as before.
  //
  // NO SEPARATOR NEWLINE AFTER `[TAG]`. The signature is five bytes and the tag text starts immediately:
  // the Corlett spec and every real FF7 fixture write `[TAG]utf8=1` with the first tag on the SAME line as
  // the signature. This function wrote `"[TAG]\n"`, which puts an EMPTY first line inside the tag section --
  // a line with no `name=value` that strict parsers may treat as invalid, and a form no fixture or player
  // produces. `parseTagText` skips such a line (it looks for an `=`), so the in-app round trip hid it; the
  // bytes were still non-canonical. Measured before the fix: an exported converted FF9 file's tag section
  // began `[TAG]\nutf8=1\n`, against `FF7PSF/101 The Prelude.minipsf`'s `[TAG]utf8=1\n`.
  //
  // `utf8` IS WRITTEN ONCE, FROM `declaresUtf8`, NOT FROM THE ITEM LIST. The tag parser merges repeated names
  // into one value joined by newlines (that is how a multi-line comment survives), and every FF7 fixture
  // carries `utf8=1` twice -- so re-emitting the item list verbatim produced a `utf8` tag whose value was
  // "1\n1" beside a second `utf8=1` line. Measured in the exported file's own tag dump.
  std::string tagText = "[TAG]";
  if (psf.tags.declaresUtf8) tagText += "utf8=1\n";
  for (const auto& item : psf.tags.items) {
    if (nameEquals(item.first, "utf8")) continue;
    tagText += item.first + "=" + item.second + "\n";
  }
  psf.tagSection.assign(tagText.begin(), tagText.end());
  psf.hasTagSection = true;
}

}  // namespace akseq::psf
