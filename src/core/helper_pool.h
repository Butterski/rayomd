// SPDX-License-Identifier: Apache-2.0

#pragma once

// The process's helper threads: at most kMaxHelpers, started as jobs first ask for them, never
// stopped, and leaked so that no static destructor runs while they wait. A job is queued once for
// each helper it wants; a helper takes it from the queue, runs its Work, which returns once the
// job has nothing left for it, and takes the next. Image planes (image_encoder.cpp), packages' parts
// (export_shared.cpp), their pictures (form_raster.cpp) and PNG pages (page_raster.cpp) share them.

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace TinyPdf::Internal {

constexpr unsigned kMaxHelpers = 3;

class HelperJob {
public:
    // What a helper does for the job; returns when nothing is left for it.
    virtual void Work() = 0;

    // Helpers in Work: the count changes under `mutex`, and `changed` is notified when one leaves.
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<unsigned> running{ 0 };

protected:
    ~HelperJob() = default;
};

// Queues `job` for `helpers` helpers (at most kMaxHelpers), starting threads when none waits for it.
void RequestHelpers(HelperJob& job, unsigned helpers);
// No helper takes `job` from now on; returns once those that took it have left its Work.
void LeaveHelpers(HelperJob& job);

} // namespace TinyPdf::Internal
