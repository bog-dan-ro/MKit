// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <ymfm_opn.h>
#include <array>
#include <cstdint>
#include <vector>

namespace zxkit {
class StateWriter;
class StateReader;
} // namespace zxkit

namespace mkit {
class Sound final : private ymfm::ymfm_interface
{
public:
    Sound() : fm_(*this) { }
    void reset();
    void resetFm(uint64_t cycle);
    void sync(uint64_t cycle);
    void finishFrame();
    void writeFm(unsigned port, uint8_t data, uint64_t cycle);
    uint8_t readFm(uint64_t cycle);
    void writePsg(uint8_t data, uint64_t cycle);
    void saveState(zxkit::StateWriter &writer);
    void loadState(zxkit::StateReader &reader);
    const std::vector<int16_t> &samples() const
    {
        return previous_;
    }

private:
    void ymfm_set_timer(uint32_t timer, int32_t duration) override;
    void ymfm_set_busy_end(uint32_t clocks) override
    {
        busyUntil_ = now_ + clocks;
    }
    bool ymfm_is_busy() override
    {
        return now_ < busyUntil_;
    }
    int psgSample();
    ymfm::ym2612 fm_;
    std::array<uint64_t, 2> timer_{};
    uint64_t now_{}, nextSample_{ 144 }, busyUntil_{};
    std::vector<int16_t> current_, previous_;
    std::array<unsigned, 4> period_{}, count_{}, volume_{};
    std::array<bool, 4> high_{};
    unsigned latch_{}, noise_{}, phase_{};
    uint16_t shift_ = 0x8000;
};
} // namespace mkit
