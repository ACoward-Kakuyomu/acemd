#pragma once

#include "machine.h"

#include <functional>

namespace acemd {

bool isLegacyState(std::span<const std::uint8_t> payload);
void loadLegacyState(Machine& fresh, std::span<const std::uint8_t> payload,
    const std::function<bool()>& cancelled = {});

} // namespace acemd
