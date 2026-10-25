// Akao Sequencer — the Impulse Tracker (.it) input and output driver ADAPTERS.
//
// WHY THIS IS ITS OWN FILE. The plugin contract says a driver is a thin translation of an importer or an
// encoder into `driver::InputDriver` / `driver::OutputDriver` (`core/src/driver/builtin_inputs.cpp`
// states the same rule for every other family). The IT family has a decoder (`codec::it::readItFile`),
// an importer (`codec::it::importIt`), a writer (`codec::it::exportItFile`) and an in-memory container,
// so its two adapters live here — one file for both directions, so the id, version and kind cannot
// disagree between them — and `builtin_inputs.cpp` / `builtin_outputs.cpp` only append the pointer.
//
// The registration order and the detection predicate are stated where every other driver's are: the
// input list's order is detection order (`builtin_inputs.cpp`), and `canRead` is the container's own
// cheap structural predicate, asked only for `InputKind::ModuleFile` bytes (a `.psf`/`.spc`/ROM can never
// be claimed by this driver, which is what keeps it from shadowing the PSF families).

#pragma once

namespace akseq::driver {

class InputDriver;
class OutputDriver;

// The built-in `.it` adapters. Stable for the lifetime of the process (function-local statics, the same
// registration pattern `registry.h` documents).
[[nodiscard]] const InputDriver* builtinItInputDriver() noexcept;
[[nodiscard]] const OutputDriver* builtinItOutputDriver() noexcept;

}  // namespace akseq::driver
