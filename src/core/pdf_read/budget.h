// SPDX-License-Identifier: Apache-2.0

#pragma once

// What reading PDF files may cost, whatever they do: an account of work, of memory and of copies for all files of a build,
// and a budget of work and memory for each file, charged where the work is done. RayoMD's own, not RayoPDF's
// (../pdf_page.cpp).

#include <cstddef>
#include <cstdint>

namespace RayoPdf {

// What the files of one build have left together.
struct Account {
    uint64_t work;    // as Budget::Spend counts it
    size_t memory;    // bytes of values, for as long as their file is open
    size_t copies;    // bytes of what is copied
};

class Budget {
public:
    // A unit of work is about a nanosecond: a byte inflated, a few bytes of an object read or written cost more, as the
    // callers say. `asked`, if any, is asked every few milliseconds whether to stop. `account` lives as long as this.
    using Cancelled = bool (*)();
    Budget(uint64_t work, size_t memory, Account& account, Cancelled asked)
        : work_(work), memory_(memory), account_(account), cancelled_(asked) {}
    ~Budget() { account_.memory += held_; }
    Budget(const Budget&) = delete;
    Budget& operator=(const Budget&) = delete;

    // Charges `units`; false once there are none left, from then on: what was read since cannot be relied on. What the
    // account has not is left to it, for a file that needs less.
    bool Spend(uint64_t units) {
        if (units >= work_) return Stop();
        if (!lifted_) {
            if (units > account_.work) return Stop();
            account_.work -= units;
        }
        work_ -= units;
        sinceAsked_ += units;
        if (sinceAsked_ < kBetweenQuestions) return true;
        sinceAsked_ = 0;
        return GoesOn();
    }
    // Whether to go on, asked within work that is charged once it is done.
    bool GoesOn() { return cancelled_ == nullptr || !cancelled_() || Stop(); }
    // Charges memory that is kept as long as the file is open.
    bool Hold(size_t bytes) {
        if (bytes == SIZE_MAX || (!lifted_ && (bytes > account_.memory || bytes > memory_ - held_))) return Stop();
        if (lifted_) return true;
        account_.memory -= bytes;
        held_ += bytes;
        return true;
    }
    bool Spent() const { return work_ == 0; }
    uint64_t WorkLeft() const { return lifted_ || work_ < account_.work ? work_ : account_.work; }
    // For work that repeats some that was within the budget and the account.
    void Lift() {
        lifted_ = true;
        work_ = UINT64_MAX;
    }

private:
    static constexpr uint64_t kBetweenQuestions = uint64_t(1) << 22;

    bool Stop() {
        work_ = 0;
        return false;
    }

    uint64_t work_;
    const size_t memory_;
    Account& account_;
    size_t held_ = 0;
    bool lifted_ = false;
    uint64_t sinceAsked_ = 0;
    Cancelled cancelled_;
};

} // namespace RayoPdf
