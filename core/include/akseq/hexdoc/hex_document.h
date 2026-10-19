// THE HEX VIEWER'S DATA MODEL — bytes plus the meaning of every byte.
//
// The user's request (2026-10-19): a hex viewer "to see the details of an SPC or PSF", living in the MML tab,
// showing "real time changes", and — the part that makes it a tool rather than a dump — "the ability to click
// on hex numbers in the SPC/PSF/ROM and give an explanation of what effect/function/note/etc that the user is
// looking at when that hex number is clicked."
//
// So a HexDocument is NOT just bytes. Each document carries:
//
//   * `bytes`      the data as loaded (the sequence program image, the `.spc` file, the `.psf` file, a ROM);
//   * `regions`    named, coloured spans — "AKAO sequence header", "track 3 stream", "ARAM $1C00 song data",
//                  "S-DSP registers", "iNES header" — so the grid can say where the reader is even before a
//                  click;
//   * `notes`      a per-byte explanation where the format defines one: an opcode's mnemonic/category/tick,
//                  an operand's field, a header field's value, a driver table's identity, a sample directory
//                  entry. A byte no note covers still resolves to its region, and a byte outside every region
//                  is honestly `Unknown`;
//   * `timelines`  per-track tick -> byte range, so the playhead can highlight the bytes of the events that
//                  are sounding RIGHT NOW. This is the "real time" half: the document is rebuilt after every
//                  model change, and the live spans move with the transport.
//
// WHY THIS LIVES IN `core/` AND NOT IN THE WIDGET. The explanations are format knowledge — the AKAO opcode
// table, the PSF container's fields, the SPC header, the iNES header — and this project's rule is that format
// knowledge is portable, tested code rather than a paint routine. `tests/hex_document.cpp` can therefore
// assert that every byte of a sequence is accounted for and that a click on a note names the right note,
// without a QApplication.
//
// WHAT IT IS NOT: an editor. Nothing here writes bytes; the editor's writes go through the undo stack and the
// MML/sequence model, and this document is a VIEW of the result. That is deliberate: a hex editor that could
// write would be a second way to change the song, with no undo record and no encoder agreement.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/psf/psf_file.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::hexdoc {

// WHAT A BYTE IS, at the coarsest useful granularity. This is a COLOUR KEY, not a type system: every byte of an
// event's opcode is `Opcode`, every operand byte is `Operand`, and the widget maps one role to one Theme colour
// (see `Theme::hexOpcode` and friends). Finer distinctions — which opcode, which operand — live in the
// per-byte explanation, where a click can read them.
enum class ByteRole : std::uint8_t {
  Unknown = 0,     // not covered by any region: the honest answer for a gap
  Header,          // a sequence/container header field, or a track pointer
  PointerTable,    // a table of addresses (AKAO track pointers, SPC sample directory, vectors ...)
  Opcode,          // an event's opcode byte (including a note/tie/rest byte)
  Operand,         // an event's operand byte
  Unmapped,        // inside a decoded frame but not reached by the decoder (a branch-only byte)
  Container,       // PSF container: header, reserved, tag section
  ContainerData,   // PSF container: the (usually zlib-compressed) program payload
  Ram,             // SPC ARAM with no better classification (stack, zero page, unused)
  Driver,          // driver code / driver tables in ARAM
  Sample,          // sample data or the sample directory
  Dsp,             // the S-DSP's 128 register bytes
  RomHeader,       // a ROM's own header (iNES, SNES internal header, vectors)
  RomData,         // ordinary ROM payload (PRG/CHR banks, cartridge data)
};

// A named span of the document. Regions MAY NEST (the SPC file contains ARAM, which contains the song data);
// `HexDocument::regionAt` resolves the most specific one, i.e. the containing region with the greatest
// `begin`, and the last added among equals.
struct Region {
  std::uint32_t begin = 0;    // offset into `bytes`
  std::uint32_t end = 0;      // exclusive
  std::uint32_t address = 0;  // the address the region's first byte has (file offset, VMA, or ARAM address)
  ByteRole role = ByteRole::Unknown;
  std::string name;           // short: "AKAO sequence header", "ARAM $1C14 song data"
  std::string detail;         // one sentence for the explanation pane / status line
};

// One named field of a click's explanation, for the pane's table. `detail` may be empty.
struct ExplanationField {
  std::string name;
  std::string value;
  std::string detail;
};

// WHAT A CLICK SHOWS. `title` is the one-line answer ("0x2A: note C-5, 1/8"); `detail` explains it; `fields`
// is the optional structured breakdown (operand bytes, addresses, flags).
struct ByteExplanation {
  std::uint32_t offset = 0;   // index into `bytes`
  std::uint32_t address = 0;  // its address (VMA / ARAM / file offset)
  ByteRole role = ByteRole::Unknown;
  std::string title;
  std::string detail;
  std::vector<ExplanationField> fields;
  // Set when the byte belongs to a decoded event, so a click can also seek the music there (the MML pane's
  // click-to-seek has the same rule). -1 means "not an event".
  int track = -1;
  std::int32_t tick = -1;
};

// The byte range of an event sounding at the playhead, for the live highlight.
struct LiveSpan {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  int track = -1;
};

// What the pane's header says about the document as a whole.
struct DocumentInfo {
  std::string title;     // "101 The Prelude.minipsf — sequence program image"
  std::string subtitle;  // "13 tracks, 2,767 notes, 5,952 bytes, 0x1C0000.."
  // A stable id the shell and the check use: "sequence-image", "psf", "spc", "nes-rom", "snes-rom".
  std::string kind;
  std::uint32_t baseAddress = 0;  // address of byte 0 (the grid's offset column starts here)
  int addressDigits = 6;          // how many hex digits the offset column needs
  // True when `spansAtTick` can return anything — i.e. the document carries a decoded event timeline.
  bool hasTimeline = false;
};

class HexDocument {
 public:
  HexDocument();
  HexDocument(const HexDocument&);
  HexDocument& operator=(const HexDocument&);
  HexDocument(HexDocument&&) noexcept;
  HexDocument& operator=(HexDocument&&) noexcept;
  ~HexDocument();

  // ---- builders ---------------------------------------------------------------------------------
  //
  // Each builder is a pure function of the data it is given. None of them throws, none of them touches the
  // filesystem, and each produces an EMPTY document (with a subtitle saying why) rather than a misleading one
  // when its input is not what it claims.

  // An AKAO VERSION_1_0 program image, annotated from the decoded sequence. `image` is what `seq` was decoded
  // from — the flattened PS-X EXE text — and `seq.offset` indexes it. Header fields, the track pointer table,
  // every event's opcode and operands, and the bytes the decoder did not reach are all accounted for.
  // `title`/`subtitle` are the caller's ("101 The Prelude.minipsf"). Requires `seq.offset < image.size()`.
  [[nodiscard]] static HexDocument sequenceImage(const akseq::codec::akao::Sequence& seq,
                                                 std::span<const std::uint8_t> image,
                                                 std::string title, std::string subtitle);

  // A PSF/MiniPSF file exactly as loaded: header, reserved bytes, the (compressed) program payload, and the
  // tag section. `parsed` must have come from `parse(fileBytes)`; the builder leans on its offsets and tags.
  [[nodiscard]] static HexDocument psfContainer(std::span<const std::uint8_t> fileBytes,
                                                const akseq::psf::Psf& parsed, std::string title);

  // A `.spc` snapshot: the 0x100-byte SPC header (signature, ID666 title, CPU registers), the 64 KiB of ARAM
  // at 0x100, and the 128 S-DSP registers at 0x10100. When the driver inside is one this build decodes
  // (FF5, and FF4 through its own decoder), the song's own ARAM range is annotated per event/byte; a plain
  // `loadSpc` failure is reported in the subtitle instead of throwing. `title` is the caller's label.
  [[nodiscard]] static HexDocument spcContainer(std::span<const std::uint8_t> fileBytes, std::string title);

  // An iNES image: the 16-byte header (PRG/CHR banks, mapper, mirroring ...), the trainer when present, and
  // the PRG/CHR bank ranges. `probe` is `probeNesRom(romBytes)`, so the engine's own bank offset and the
  // game name are annotations rather than a second identification.
  [[nodiscard]] static HexDocument nesRom(std::span<const std::uint8_t> romBytes,
                                          const akseq::codec::nes::NesRomProbe& probe, std::string title);

  // A Super Famicom cartridge image: the internal header (title, map mode, ROM/SRAM size, region, checksum,
  // vectors) at 0x7FC0 (LoROM) or 0xFFC0 (HiROM), plus the cartridge size. No per-song annotations: this
  // build converts a ROM's music into its editing model and does not retain the music's ROM addresses per
  // note, which the subtitle says rather than implying more.
  [[nodiscard]] static HexDocument snesRom(std::span<const std::uint8_t> romBytes, std::string title);

  // ---- reading ----------------------------------------------------------------------------------

  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] const DocumentInfo& info() const noexcept;
  [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept;
  [[nodiscard]] std::uint32_t baseAddress() const noexcept;
  [[nodiscard]] const std::vector<Region>& regions() const noexcept;
  // Number of bytes that carry an explanation of their own (not merely a region).
  [[nodiscard]] std::size_t noteCount() const noexcept;

  // The most specific region containing `offset`, or nullptr.
  [[nodiscard]] const Region* regionAt(std::uint64_t offset) const noexcept;
  // The role of `offset`: its note's role, else its region's, else `Unknown`. Used for colouring.
  [[nodiscard]] ByteRole roleAt(std::uint64_t offset) const noexcept;
  // The address of `offset`: the note's own address, else the region's, else `baseAddress + offset`.
  [[nodiscard]] std::uint32_t addressAt(std::uint64_t offset) const noexcept;
  // The click answer. Always valid — an offset with no note returns its region's name and an honest sentence
  // ("no decoded meaning for this byte") rather than an empty string. An out-of-range offset returns a
  // `ByteExplanation` whose title says so.
  [[nodiscard]] ByteExplanation explain(std::uint64_t offset) const;

  // The byte ranges of the events a track is executing at `tick`, for the live highlight. Empty for a
  // document with no timeline (`info().hasTimeline == false`).
  [[nodiscard]] std::vector<LiveSpan> spansAtTick(std::int32_t tick) const;

 private:
  struct Note {
    std::uint32_t offset = 0;
    std::uint32_t address = 0;
    ByteRole role = ByteRole::Unknown;
    std::string title;
    std::string detail;
    std::vector<ExplanationField> fields;
    int track = -1;
    std::int32_t tick = -1;
  };
  // One decoded event's place on a track's timeline. Sorted by tick; the live span at tick T is the last
  // event with event.tick <= T (the stream is what is executing), which is what the player itself reads.
  struct TimedEvent {
    std::int32_t tick = 0;
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
  };

  // Used by the builders (defined in hex_document.cpp). Kept private and small so the public surface stays a
  // read-only view, and so a builder cannot forget to sort/validate: `finish()` does both.
  void setInfo(DocumentInfo info);
  void setBytes(std::vector<std::uint8_t> bytes);
  void addRegion(Region region);
  void addNote(Note note);
  void addTimelineTrack(std::vector<TimedEvent> events);
  void finish();

  DocumentInfo info_{};
  std::vector<std::uint8_t> bytes_;
  std::vector<Region> regions_;
  std::vector<Note> notes_;  // sorted by offset after finish()
  std::vector<std::vector<TimedEvent>> timelines_;
};

}  // namespace akseq::hexdoc
