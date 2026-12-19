/*
 * Copyright (C) 2024 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// motu wasm build: platform/host/thread/ThreadBase.h, run inline (see MOTU_WASM).
#ifndef HWUI_THREADBASE_H
#define HWUI_THREADBASE_H

// SPIKE (wasm JVM): built with threads, so the render thread is a real thread again, as on a host
// JVM (its host loop waits on a condition variable; a snapshot parks it there). The inline design
// below needs single-threaded primitives: a post under a held lock deadlocks with real ones
// (DrawFrameTask::postAndWait). CommonPool stays inline: it takes no lock.
#define MOTU_SPIKE_THREADS 1

#include <utils/Thread.h>

#include <algorithm>

#include "thread/WorkQueue.h"
#include "utils/Macros.h"

namespace android::uirenderer {

class ThreadBase : public Thread {
    PREVENT_COPY_AND_ASSIGN(ThreadBase);

public:
#if defined(MOTU_WASM) && !defined(MOTU_SPIKE_THREADS)
    // motu wasm build: no threads in a page. Posting work runs it now, on the caller (the JVM's
    // thread), so runSync() finds its future already set and nothing ever waits.
    ThreadBase() : Thread(false), mQueue([this]() { motuDrain(); }, mLock) {}
#else
    ThreadBase() : Thread(false), mQueue([this]() { mCondition.notify_all(); }, mLock) {}
#endif

    WorkQueue& queue() { return mQueue; }

    void requestExit() { Thread::requestExit(); }

#if defined(MOTU_WASM) && !defined(MOTU_SPIKE_THREADS)
    void start(const char* = "ThreadBase") { mMotuStarted = true; }
    bool isRunning() const { return mMotuStarted; }
#else
    void start(const char* name = "ThreadBase") { Thread::run(name); }
#endif

    void join() { Thread::join(); }

#if !defined(MOTU_WASM) || defined(MOTU_SPIKE_THREADS)
    bool isRunning() const { return Thread::isRunning(); }
#endif

protected:
    void waitForWork() {
        std::unique_lock lock{mLock};
        nsecs_t nextWakeup = mQueue.nextWakeup(lock);
        std::chrono::nanoseconds duration = std::chrono::nanoseconds::max();
        if (nextWakeup < std::numeric_limits<nsecs_t>::max()) {
            // 64 bits (AOSP has an int): work posted to run at once has runAt 0, and 0 - now cut to 32
            // bits is positive half of the time, up to 2.1 s of sleep with that work waiting.
            nsecs_t timeout = nextWakeup - WorkQueue::clock::now();
            if (timeout < 0) timeout = 0;
            duration = std::chrono::nanoseconds(timeout);
        }
        mCondition.wait_for(lock, duration);
    }

    void processQueue() { mQueue.process(); }

    virtual bool threadLoop() override {
        while (!exitPending()) {
            waitForWork();
            processQueue();
        }
        return false;
    }

private:
#if defined(MOTU_WASM) && !defined(MOTU_SPIKE_THREADS)
    // process() runs the items that were due when it started; work those items post lands in the
    // queue after that snapshot. So a post during a drain only marks it, and the drain goes round
    // again until a pass posts nothing. (Leaving it queued blocks every later runSync: WorkQueue only
    // wakes for an item that becomes the head, and the stranded one stays ahead of it.)
    void motuDrain() {
        if (mMotuDraining) {
            mMotuPostedWhileDraining = true;
            return;
        }
        mMotuDraining = true;
        do {
            mMotuPostedWhileDraining = false;
            mQueue.process();
        } while (mMotuPostedWhileDraining);
        mMotuDraining = false;
    }
    bool mMotuDraining = false;
    bool mMotuPostedWhileDraining = false;
    bool mMotuStarted = false;
#endif
    WorkQueue mQueue;
    std::mutex mLock;
    std::condition_variable mCondition;
};

}  // namespace android::uirenderer

#endif  // HWUI_THREADBASE_H
