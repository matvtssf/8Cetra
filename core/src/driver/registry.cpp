// Akao Sequencer — the driver registry implementation (docs/83 Section 2.1).
#include "akseq/driver/registry.h"

#include <string>
#include <vector>

namespace akseq::driver {

// The two built-in lists live in their own translation units so a plugin author can read the
// registration side without the registry's storage.
std::span<const InputDriver* const> builtinInputDrivers() noexcept;
std::span<const OutputDriver* const> builtinOutputDrivers() noexcept;

namespace {

struct Registry {
  std::vector<const InputDriver*> inputs;
  std::vector<const OutputDriver*> outputs;
  std::vector<std::string> diagnostics;
  bool builtinsRegistered = false;
};

// ONE registry for the process. Function-local static so registration from any translation unit's
// static initialiser sees an already-constructed object, and so nothing is destroyed before a late
// static's destructor could run.
Registry& registry() noexcept {
  static Registry instance;
  return instance;
}

}  // namespace

bool registerInputDriver(const InputDriver* driver) noexcept {
  Registry& r = registry();
  if (driver == nullptr) {
    r.diagnostics.emplace_back("registerInputDriver: null driver ignored");
    return false;
  }
  for (const InputDriver* existing : r.inputs) {
    if (existing->id() == driver->id()) {
      r.diagnostics.emplace_back("registerInputDriver: duplicate id '" + std::string(driver->id()) +
                                 "' ignored (first registration wins)");
      return false;
    }
  }
  r.inputs.push_back(driver);
  return true;
}

bool registerOutputDriver(const OutputDriver* driver) noexcept {
  Registry& r = registry();
  if (driver == nullptr) {
    r.diagnostics.emplace_back("registerOutputDriver: null driver ignored");
    return false;
  }
  for (const OutputDriver* existing : r.outputs) {
    if (existing->id() == driver->id()) {
      r.diagnostics.emplace_back("registerOutputDriver: duplicate id '" + std::string(driver->id()) +
                                 "' ignored (first registration wins)");
      return false;
    }
  }
  r.outputs.push_back(driver);
  return true;
}

void registerBuiltinDrivers() noexcept {
  Registry& r = registry();
  if (r.builtinsRegistered) return;
  r.builtinsRegistered = true;
  for (const InputDriver* input : builtinInputDrivers()) (void)registerInputDriver(input);
  for (const OutputDriver* output : builtinOutputDrivers()) (void)registerOutputDriver(output);
}

std::span<const InputDriver* const> inputDrivers() noexcept {
  registerBuiltinDrivers();
  return registry().inputs;
}

std::span<const OutputDriver* const> outputDrivers() noexcept {
  registerBuiltinDrivers();
  return registry().outputs;
}

const InputDriver* inputDriverById(std::string_view id) noexcept {
  registerBuiltinDrivers();
  for (const InputDriver* driver : registry().inputs) {
    if (driver->id() == id) return driver;
  }
  return nullptr;
}

const OutputDriver* outputDriverById(std::string_view id) noexcept {
  registerBuiltinDrivers();
  for (const OutputDriver* driver : registry().outputs) {
    if (driver->id() == id) return driver;
  }
  return nullptr;
}

const InputDriver* detectInputDriver(const InputBytes& bytes) noexcept {
  registerBuiltinDrivers();
  for (const InputDriver* driver : registry().inputs) {
    if (driver->canRead(bytes)) return driver;
  }
  return nullptr;
}

// THE OUTPUT TARGET FOR A SONG (docs/86). The input and output registries share the id space on purpose:
// "ff8" names FF8's music system whichever direction the bytes are going, so a song imported by the ff8
// input driver targets the ff8 output driver by construction. Games with an input path but no writer
// (FF1/FF2/FF3) fall through to the lowest target, which is the first registered output driver:
// `builtinOutputDrivers()` returns FF7 first and the registry preserves registration order, so the
// fallback cannot drift from the catalogue without the ordering changing too.
//
// FF4/FF5/FF6 USED TO BE NAMED IN THAT PARAGRAPH and are not any more: the SPC-output round gave them
// their own writers (docs/87), so the rule now routes each of them to itself exactly as it does FF8/FF9.
// CHRONO TRIGGER'S "ct" IS THE SAME RULE ONE LEVEL DOWN: the id is not an input-driver id but the shell's
// name for a source decoded as CT's rearranged AKAO SNES V4-CT variant, and it resolves here to the `ct`
// writer registered under that id. An FF6 source keeps "ff6" and therefore keeps targeting FF6's driver;
// nothing about the rule — id match first, then the configured preference, then the lowest target —
// changes for it.
//
// THE SOURCE-ONLY PLAYSTATION SYSTEMS ARE THE EXPLICIT EXCEPTION. FF5PSX/FF1PSX/FF6PSX/CTPSX have no
// writer of their own, so the fallback above would target ff7. The user's instruction is the opposite:
// "by default we are going to have it convert to the Final Fantasy IX Akao driver." `config`
// `kSourceOutputTargets` names the answer, and the registry still refuses to answer with a driver that
// is not registered: a preferred target whose writer is absent falls back to the lowest target rather
// than returning a pointer nobody can encode with.
const OutputDriver* outputTargetForSource(std::string_view sourceDriverId) noexcept {
  registerBuiltinDrivers();
  const auto outputs = registry().outputs;
  if (outputs.empty()) return nullptr;
  for (const OutputDriver* driver : outputs) {
    if (driver->id() == sourceDriverId) return driver;
  }
  const std::string_view preferred = config::preferredOutputTargetForSource(sourceDriverId);
  if (!preferred.empty()) {
    for (const OutputDriver* driver : outputs) {
      if (driver->id() == preferred) return driver;
    }
  }
  return outputs.front();
}

std::span<const std::string> registryDiagnostics() noexcept {
  registerBuiltinDrivers();
  return registry().diagnostics;
}

}  // namespace akseq::driver
