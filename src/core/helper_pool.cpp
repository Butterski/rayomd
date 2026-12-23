// SPDX-License-Identifier: Apache-2.0

#include "helper_pool.h"

#include "../common/thread_object.h"

#include <algorithm>
#include <deque>

namespace TinyPdf::Internal {
namespace {

class HelperPool {
public:
    static HelperPool& Get() {
        static HelperPool* const pool = new HelperPool();
        return *pool;
    }

    void Request(HelperJob& job, unsigned helpers) {
        helpers = std::min(helpers, kMaxHelpers);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (unsigned helper = 0; helper < helpers; helper++) queue_.push_back(&job);
            // A thread more for what no waiting one will take. When the system starts none, the job's owner does
            // the work, as when every helper is busy.
            while (threads_ < kMaxHelpers && threads_ - busy_ < queue_.size()) {
                RayoMd::Thread::Worker helper;
                if (!helper.Start([](void* pool) -> void* { static_cast<HelperPool*>(pool)->Run(); return nullptr; }, this)) break;
                helper.Detach();
                threads_++;
            }
        }
        if (helpers == 1) queued_.notify_one();
        else queued_.notify_all();
    }

    // No helper takes `job` from now on; those that took it are counted in job.running.
    void Cancel(HelperJob& job) {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.erase(std::remove(queue_.begin(), queue_.end(), &job), queue_.end());
    }

private:
    void Run() {
        for (HelperJob* job = nullptr;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (job != nullptr) busy_--;
                queued_.wait(lock, [&]() { return !queue_.empty(); });
                job = queue_.front();
                queue_.pop_front();
                busy_++;
                job->running.fetch_add(1);
            }
            job->Work();
            // Under the lock: once this helper has left, the job's owner may destroy it.
            std::lock_guard<std::mutex> lock(job->mutex);
            job->running.fetch_sub(1);
            job->changed.notify_all();
        }
    }

    std::mutex mutex_;
    std::condition_variable queued_;
    std::deque<HelperJob*> queue_;
    unsigned threads_ = 0;
    unsigned busy_ = 0;     // of them, those with a job
};

} // namespace

void RequestHelpers(HelperJob& job, unsigned helpers) {
    if (helpers > 0) HelperPool::Get().Request(job, helpers);
}

void LeaveHelpers(HelperJob& job) {
    HelperPool::Get().Cancel(job);
    std::unique_lock<std::mutex> lock(job.mutex);
    job.changed.wait(lock, [&]() { return job.running.load() == 0; });
}

} // namespace TinyPdf::Internal
