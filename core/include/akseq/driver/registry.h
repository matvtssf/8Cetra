// Akao Sequencer — the driver REGISTRY: discovery and static registration (v1).
//
// Registration is by pointer to a function-local static object, so there is no allocation, no
// destruction order problem, and no registration that can outlive its driver:
//
//   namespace {
//   const MyDriver kMyDriver;
//   }
//   // in one translation unit of the plugin, run at start-up:
//   const bool kRegistered = akseq::driver::registerInputDriver(&kMyDriver);
//
// The built-ins register through the same call (core/src/driver/builtin_*.cpp), which is deliberate:
// an interface only external code uses is an interface that drifts.
//
// DYNAMIC LOADING IS NOT IN v1. Loading third-party shared libraries needs an ABI version gate and a
// threat model before it is safe; the user's goal — people can write drivers — is met by "implement the
// interface, register it, build it in" (docs/83 Section 2 rule 4, docs/84 the contributor guide).
#pragma once

#include "akseq/driver/driver.h"

#include <span>
#include <string>
#include <string_view>

namespace akseq::driver {

// Registration returns false when the id was already taken: the first registration wins, so a plugin
// cannot shadow a built-in silently. A false return is a programming error and is reported by
// `registryDiagnostics()` with both ids.
[[nodiscard]] bool registerInputDriver(const InputDriver* driver) noexcept;
[[nodiscard]] bool registerOutputDriver(const OutputDriver* driver) noexcept;

// Register the drivers this build ships: FF7/FF8/FF9 input adapters and the output drivers whose
// encoders are compiled in. Idempotent, called by the accessors below; exposed so a test can assert the
// built-in set without relying on a translation unit's static initialisation having run first.
void registerBuiltinDrivers() noexcept;

// The registered set, in registration order (built-ins first). Stable for the lifetime of the process.
[[nodiscard]] std::span<const InputDriver* const> inputDrivers() noexcept;
[[nodiscard]] std::span<const OutputDriver* const> outputDrivers() noexcept;

[[nodiscard]] const InputDriver* inputDriverById(std::string_view id) noexcept;
[[nodiscard]] const OutputDriver* outputDriverById(std::string_view id) noexcept;

// The first registered input driver that claims these bytes, or null. Order matters: a structural PSF
// predicate must not be asked after a permissive one (docs/83 Section 2 rule 3).
[[nodiscard]] const InputDriver* detectInputDriver(const InputBytes& bytes) noexcept;

// Non-fatal registry problems (duplicate ids, a null driver passed in). Empty is the healthy state.
[[nodiscard]] std::span<const std::string> registryDiagnostics() noexcept;

}  // namespace akseq::driver
