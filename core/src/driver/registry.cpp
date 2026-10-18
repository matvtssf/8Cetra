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

std::span<const std::string> registryDiagnostics() noexcept {
  registerBuiltinDrivers();
  return registry().diagnostics;
}

}  // namespace akseq::driver
