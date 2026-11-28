// Akao Sequencer — the Impulse Tracker MIDI macro evaluator (docs/221). See it_filter.h for the contract.

#include "akseq/codec/it/it_filter.h"

#include <cctype>
#include <string>
#include <vector>

namespace akseq::codec::it {
namespace {

[[nodiscard]] bool isHexDigit(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || c == 'd' || c == 'e' || c == 'f';
}

[[nodiscard]] int hexValue(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return c - 'a' + 10;
}

// The macro expands to a byte stream. Uppercase A-F and digits are nibbles; `z` is one full byte; every
// other lowercase letter is a variable this evaluator cannot know (the note, channel, velocity, ...). A
// variable does not move the byte alignment because it always stands for a whole byte, so a filter
// message BEFORE an unresolved variable is still real; one after it may be misaligned and is reported.
[[nodiscard]] std::vector<std::uint8_t> expandMacro(const std::string& text, int zValue, bool* unresolved,
                                                    std::string* reason) {
  std::vector<std::uint8_t> bytes;
  bytes.reserve(text.size());
  int pendingNibble = -1;
  for (const char c : text) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (isHexDigit(c)) {
      const int nibble = hexValue(c);
      if (pendingNibble < 0) {
        pendingNibble = nibble;
      } else {
        bytes.push_back(static_cast<std::uint8_t>((pendingNibble << 4) | nibble));
        pendingNibble = -1;
      }
      continue;
    }
    if (c == 'z') {
      if (pendingNibble >= 0) {
        if (unresolved != nullptr) *unresolved = true;
        if (reason != nullptr) *reason = "the `z` variable stands on a half-nibble boundary";
        pendingNibble = -1;
        continue;
      }
      bytes.push_back(static_cast<std::uint8_t>(zValue & 0x7F));
      continue;
    }
    if (std::islower(static_cast<unsigned char>(c)) != 0) {
      if (unresolved != nullptr) *unresolved = true;
      if (reason != nullptr) {
        *reason = std::string("the macro variable `") + c +
                  "` has no value in the sequencer (only `z` is known)";
      }
      if (pendingNibble >= 0) pendingNibble = -1;
      continue;
    }
    // Any other printable character is a macro NAME in IT's syntax, not a byte. Treat it as unresolved
    // rather than silently dropping it.
    if (unresolved != nullptr) *unresolved = true;
    if (reason != nullptr) *reason = std::string("unsupported macro character '") + c + "'";
  }
  if (pendingNibble >= 0) {
    if (unresolved != nullptr) *unresolved = true;
    if (reason != nullptr) *reason = "the macro ends on a half-nibble boundary";
  }
  return bytes;
}

}  // namespace

FilterMacroResult executeFilterMacro(const std::string& macroText, int zValue) {
  FilterMacroResult result;
  if (macroText.empty()) return result;
  result.ran = true;
  bool unresolved = false;
  std::string reason;
  const std::vector<std::uint8_t> bytes = expandMacro(macroText, zValue, &unresolved, &reason);
  if (unresolved) {
    result.unresolved = true;
    result.reason = reason;
  }
  // Scan for the internal messages. `F0 F0` cannot occur in valid SysEx (a data byte is < 0x80), and
  // FA/FC/FF are status bytes, so this scan cannot mistake a MIDI payload for a filter command.
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const std::uint8_t b = bytes[i];
    if (b == 0xF0 && i + 3 < bytes.size() && bytes[i + 1] == 0xF0) {
      const std::uint8_t kind = bytes[i + 2];
      const int value = static_cast<int>(bytes[i + 3]) & 0x7F;
      if (kind == 0x00) {
        result.commands.push_back({FilterCommandKind::Cutoff, value});
        result.filterMessage = true;
        i += 3;
        continue;
      }
      if (kind == 0x01) {
        result.commands.push_back({FilterCommandKind::Resonance, value});
        result.filterMessage = true;
        i += 3;
        continue;
      }
      // F0F002xx is OpenMPT's filter MODE (lowpass/highpass), which IT itself does not have. Named so the
      // importer can count it instead of pretending it is cutoff.
      if (kind == 0x02) {
        result.unresolved = true;
        result.reason = "F0F002xx filter-mode message (OpenMPT extension, not an IT filter command)";
        i += 3;
        continue;
      }
      i += 1;
      continue;
    }
    if (b == 0xFA || b == 0xFC || b == 0xFF) {
      result.commands.push_back({FilterCommandKind::Reset, 0});
      result.filterMessage = true;
      continue;
    }
  }
  return result;
}

FilterMacroResult resolveZCommand(const MidiMacroConfig& config, int activeParameteredMacro,
                                  int commandParameter) {
  const int parameter = commandParameter & 0xFF;
  if (parameter >= 0x80) {
    const std::size_t index = static_cast<std::size_t>(parameter - 0x80);
    if (index >= config.fixed.size()) return FilterMacroResult{};
    return executeFilterMacro(config.fixed[index], parameter);
  }
  const std::size_t index =
      static_cast<std::size_t>(activeParameteredMacro < 0 ? 0 : (activeParameteredMacro & 0x0F));
  return executeFilterMacro(config.parametered[index], parameter);
}

const char* filterCommandName(FilterCommandKind kind) noexcept {
  switch (kind) {
    case FilterCommandKind::Cutoff:
      return "cutoff";
    case FilterCommandKind::Resonance:
      return "resonance";
    case FilterCommandKind::Reset:
      return "reset";
  }
  return "filter";
}

}  // namespace akseq::codec::it
