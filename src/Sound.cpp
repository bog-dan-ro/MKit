// SPDX-License-Identifier: GPL-3.0-or-later
#include "Sound.h"
#include <algorithm>
#include <limits>

namespace mkit {
void Sound::reset()
{
    now_ = busyUntil_ = 0;
    nextSample_ = 144;
    timer_.fill(UINT64_MAX);
    fm_.reset();
    period_.fill(0);
    count_.fill(1);
    volume_.fill(15);
    high_.fill(false);
    latch_ = noise_ = phase_ = 0;
    shift_ = 0x8000;
    current_.clear();
    previous_.clear();
    current_.reserve(2300);
    previous_.reserve(2300);
}
void Sound::resetFm(uint64_t cycle)
{
    sync(cycle);
    fm_.reset();
    busyUntil_ = now_;
    timer_.fill(UINT64_MAX);
}
void Sound::ymfm_set_timer(uint32_t timer, int32_t duration)
{
    timer_[timer] = duration < 0 ? UINT64_MAX : now_ + duration;
}
int Sound::psgSample()
{
    // One FM sample spans 1008 master clocks. The PSG divider ticks every 240.
    phase_ += 1008;
    unsigned ticks = phase_ / 240;
    phase_ %= 240;
    for (unsigned ch = 0; ch < 4; ++ch) {
        unsigned period = ch == 3
                ? ((noise_ & 3) == 3 ? std::max(1u, period_[2]) : 16u << (noise_ & 3))
                : std::max(1u, period_[ch]);
        unsigned left = ticks;
        while (left >= count_[ch]) {
            left -= count_[ch];
            count_[ch] = period;
            high_[ch] = !high_[ch];
            if (ch == 3 && high_[ch]) {
                unsigned feedback = (noise_ & 4 ? (shift_ ^ (shift_ >> 3)) : shift_) & 1;
                shift_ = (shift_ >> 1) | (feedback << 15);
            }
        }
        count_[ch] -= left;
    }
    constexpr int levels[] = { 1536, 1220, 969, 770, 612, 486, 386, 306,
                               243,  193,  154, 122, 97,  77,  61,  0 };
    int sum = 0;
    for (unsigned i = 0; i < 4; ++i)
        sum += (i == 3 ? bool(shift_ & 1) : high_[i]) ? levels[volume_[i]] : -levels[volume_[i]];
    return sum;
}
void Sound::sync(uint64_t cycle)
{
    if (cycle <= now_)
        return;
    while (true) {
        auto next = std::min({ nextSample_, timer_[0], timer_[1] });
        if (next > cycle)
            break;
        now_ = next;
        for (unsigned i = 0; i < 2; ++i)
            if (now_ == timer_[i]) {
                timer_[i] = UINT64_MAX;
                m_engine->engine_timer_expired(i);
            }
        if (now_ == nextSample_) {
            ymfm::ym2612::output_data fm;
            fm_.generate(&fm);
            int psg = psgSample();
            for (int channel : fm.data)
                current_.push_back(int16_t(std::clamp(channel + psg, -32768, 32767)));
            nextSample_ += 144;
        }
    }
    now_ = cycle;
}
void Sound::finishFrame()
{
    previous_.swap(current_);
    current_.clear();
}
void Sound::writeFm(unsigned port, uint8_t data, uint64_t cycle)
{
    sync(cycle);
    fm_.write(port, data);
}
uint8_t Sound::readFm(uint64_t cycle)
{
    sync(cycle);
    return fm_.read_status();
}
void Sound::writePsg(uint8_t data, uint64_t cycle)
{
    sync(cycle);
    if (data & 128)
        latch_ = (data >> 4) & 7;
    unsigned ch = latch_ >> 1;
    if (latch_ & 1)
        volume_[ch] = data & 15;
    else if (ch == 3) {
        noise_ = data & 7;
        shift_ = 0x8000;
    } else if (data & 128)
        period_[ch] = (period_[ch] & 0x3f0) | (data & 15);
    else
        period_[ch] = (period_[ch] & 15) | ((data & 63) << 4);
}
} // namespace mkit
