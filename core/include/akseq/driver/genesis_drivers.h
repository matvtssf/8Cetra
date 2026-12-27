#pragma once

#include <cstddef>

namespace akseq::driver {

class InputDriver;
class OutputDriver;

// The built-in VGM/VGZ input adapter and the three Genesis-family target
// adapters (`genesis`, `segacd`, `genesis32x`).  Stable for the process
// lifetime.
[[nodiscard]] const InputDriver* builtinGenesisInputDriver() noexcept;
[[nodiscard]] const OutputDriver* builtinGenesisOutputDriver(std::size_t index) noexcept;

}  // namespace akseq::driver
