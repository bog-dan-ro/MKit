// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace mkit::detail {
// Unaligned-safe bus loads. A little-endian target with MOVBE can fold the
// load and swap into one instruction. A big-endian target needs only the load.
template <class T> T readBig(const uint8_t *bytes)
{
    static_assert(std::is_unsigned_v<T>);
    T value;
    std::memcpy(&value, bytes, sizeof(T));
    if constexpr (std::endian::native == std::endian::little)
        return std::byteswap(value);
    return value;
}
template <class T> void writeBig(uint8_t *bytes, T value)
{
    static_assert(std::is_unsigned_v<T>);
    if constexpr (std::endian::native == std::endian::little)
        value = std::byteswap(value);
    std::memcpy(bytes, &value, sizeof(T));
}
} // namespace mkit::detail
