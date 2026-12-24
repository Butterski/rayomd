// SPDX-License-Identifier: Apache-2.0

#pragma once

// What reading one PDF file may cost, whatever the file does: one account of work and one of memory, charged where the
// work is done. RayoMD's own, not RayoPDF's (../pdf_page.cpp).

#include <cstddef>
#include <cstdint>

namespace RayoPdf {

class Budget {
public:
    // A unit of work is about a nanosecond: a byte inflated, a few bytes of an object read or written cost more, as the
    // callers say. `asked`, if any, is asked every few milliseconds whether to stop.
    using Cancelled = bool (*)();
    Budget(uint64_t work, size_t memory, Cancelled asked) : work_(work), memory_(memory), cancelled_(asked) {}

    // Charges `units`; false once there are none left, from then on: what was read since cannot be relied on.
    bool Spend(uint64_t units) {
        if (units >= work_) return Stop();
        work_ -= units;
        sinceAsked_ += units;
        if (sinceAsked_ < kBetweenQuestions) return true;
        sinceAsked_ = 0;
        return cancelled_ == nullptr || !cancelled_() || Stop();
    }
    // Charges memory that is kept as long as the file is open.
    bool Hold(size_t bytes) {
        if (bytes > memory_) return Stop();
        memory_ -= bytes;
        return true;
    }
    bool Spent() const { return work_ == 0; }
    uint64_t WorkLeft() const { return work_; }
    // For work that repeats some that was within the budget.
    void Renew(uint64_t work) { work_ = work; }

private:
    static constexpr uint64_t kBetweenQuestions = uint64_t(1) << 22;

    bool Stop() {
        work_ = 0;
        return false;
    }

    uint64_t work_;
    size_t memory_;
    uint64_t sinceAsked_ = 0;
    Cancelled cancelled_;
};

} // namespace RayoPdf
