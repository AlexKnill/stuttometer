#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace stuttometer {

inline constexpr uint8_t KERNEL_OPCODE_THREAD_START      = 1;
inline constexpr uint8_t KERNEL_OPCODE_THREAD_END        = 2;
inline constexpr uint8_t KERNEL_OPCODE_THREAD_DCSTART    = 3;
inline constexpr uint8_t KERNEL_OPCODE_THREAD_DCEND      = 4;
inline constexpr uint8_t KERNEL_OPCODE_ISR_MSI           = 50;
inline constexpr uint8_t KERNEL_OPCODE_DPC_CLASSIC       = 66;
inline constexpr uint8_t KERNEL_OPCODE_ISR_CLASSIC       = 67;
inline constexpr uint8_t KERNEL_OPCODE_DPC               = 68;
inline constexpr uint8_t KERNEL_OPCODE_TIMER             = 69;
inline constexpr uint8_t KERNEL_OPCODE_CSWITCH           = 36;
inline constexpr uint8_t KERNEL_OPCODE_DISK_READ_INIT    = 12;
inline constexpr uint8_t KERNEL_OPCODE_DISK_WRITE_INIT   = 13;
inline constexpr uint8_t KERNEL_OPCODE_DISK_READ         = 10;
inline constexpr uint8_t KERNEL_OPCODE_DISK_WRITE        = 11;
inline constexpr uint8_t KERNEL_OPCODE_HARDFAULT         = 32;
inline constexpr uint8_t KERNEL_OPCODE_VIRTUAL_ALLOC     = 98;

// Reads a CPU sample: the sampled address and, unless the payload ends there, the sampled thread (0 = idle).
[[nodiscard]] inline bool unpack_sampled_profile(
    const void* data, size_t size, uint64_t& address, uint32_t& tid
) noexcept {
    if (!data || size < sizeof(address)) {
        return false;
    }
    const auto* raw = static_cast<const uint8_t*>(data);
    std::memcpy(&address, raw, sizeof(address));
    tid = 0;
    if (size >= sizeof(address) + sizeof(tid)) {
        std::memcpy(&tid, raw + sizeof(address), sizeof(tid));
    }
    return true;
}

} // namespace stuttometer
