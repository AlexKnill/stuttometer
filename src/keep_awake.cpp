#include "stuttometer/internal/keep_awake.hpp"

#include <windows.h>

namespace stuttometer {

KeepAwake::KeepAwake() noexcept
    : active_(SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED) != 0) {}

KeepAwake::~KeepAwake() {
    if (active_) SetThreadExecutionState(ES_CONTINUOUS);
}

}  // namespace stuttometer
