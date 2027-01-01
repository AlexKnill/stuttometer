#pragma once

namespace stuttometer {

// Keeps the PC from going to sleep while it exists; the screen may still turn off.
// Windows holds the request per thread, so create and destroy it on the same thread.
class KeepAwake {
public:
    KeepAwake() noexcept;
    ~KeepAwake();

    KeepAwake(const KeepAwake&) = delete;
    KeepAwake& operator=(const KeepAwake&) = delete;

    bool active() const noexcept { return active_; }  // whether Windows accepted the request

private:
    bool active_{false};
};

}  // namespace stuttometer
