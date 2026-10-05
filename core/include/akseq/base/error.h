// Akao Sequencer — the single error vocabulary for the whole engine.
//
// Errors are stable machine-readable codes, not localized sentences (dossier L-9). Tests and
// golden files assert on the code; presentation is the UI layer's job. Keeping one enum for
// every module means a caller can report a container fault and a codec fault uniformly.

#pragma once

#include <cstdint>
#include <string>

namespace akseq::base {

enum class Code : std::uint8_t {
  Ok = 0,

  // --- container (PSF) ---
  TooSmall,            // fewer bytes than a header
  BadSignature,        // the expected magic was not present
  UnsupportedVersion,  // a version we deliberately do not handle
  CorruptHeader,       // size or offset fields are inconsistent with the file
  CrcMismatch,         // stored checksum does not match the data it covers
  Inflate,             // decompression failed
  BadPsxExe,           // payload is not a valid PS-X EXE image
  Io,                  // a file could not be read
  LibMissing,          // a referenced library file does not exist
  LibDepthExceeded,    // library recursion exceeded the documented limit

  // --- codec (AKAO) ---
  NoSequence,       // no AKAO sequence header found in the image
  UnknownOpcode,    // an opcode whose meaning we have not established
  UndefinedOpcode,  // a byte range the format itself leaves undefined
  TrackOutOfRange,  // a track pointer or branch left the sequence
  EventLimit,       // decoding produced an implausible number of events

  // --- editing ---
  // An edit the format cannot express, as opposed to anything being corrupt: a note length with no
  // delta-time index near it, or a pitch change that would need the OCTAVE event moved. Kept
  // separate from the parse errors because the caller's remedy is different — choose another value
  // rather than repair a file. Appended last so no existing value shifts.
  UnsupportedValue,
};

[[nodiscard]] inline const char* codeName(Code code) noexcept {
  switch (code) {
    case Code::Ok: return "Ok";
    case Code::TooSmall: return "TooSmall";
    case Code::BadSignature: return "BadSignature";
    case Code::UnsupportedVersion: return "UnsupportedVersion";
    case Code::CorruptHeader: return "CorruptHeader";
    case Code::CrcMismatch: return "CrcMismatch";
    case Code::Inflate: return "Inflate";
    case Code::BadPsxExe: return "BadPsxExe";
    case Code::Io: return "Io";
    case Code::LibMissing: return "LibMissing";
    case Code::LibDepthExceeded: return "LibDepthExceeded";
    case Code::NoSequence: return "NoSequence";
    case Code::UnknownOpcode: return "UnknownOpcode";
    case Code::UndefinedOpcode: return "UndefinedOpcode";
    case Code::TrackOutOfRange: return "TrackOutOfRange";
    case Code::EventLimit: return "EventLimit";
    case Code::UnsupportedValue: return "UnsupportedValue";
  }
  return "Unknown";
}

struct Error {
  Code code = Code::Ok;
  std::string detail;
  std::uint64_t offset = 0;

  [[nodiscard]] bool ok() const noexcept { return code == Code::Ok; }
  explicit operator bool() const noexcept { return ok(); }
};

template <class T>
struct Result {
  T value{};
  Error error{};

  [[nodiscard]] bool ok() const noexcept { return error.ok(); }
  [[nodiscard]] const T& operator*() const noexcept { return value; }
  [[nodiscard]] T& operator*() noexcept { return value; }
  [[nodiscard]] const T* operator->() const noexcept { return &value; }
  [[nodiscard]] T* operator->() noexcept { return &value; }
};

}  // namespace akseq::base
