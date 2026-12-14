#include "runtime/gdk_shim.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace xbridge::runtime::gdk {

namespace {

struct QueueItem {
    void* context = nullptr;
    XTaskQueueCallback callback = nullptr;
};

struct PortState {
    QueueDispatchMode mode = QueueDispatchMode::ThreadPool;
    std::mutex mtx;
    std::condition_variable cv;
    std::queue<QueueItem> items;
    bool terminated = false;
    std::vector<std::thread> workers;

    void start_workers_if_needed() {
        if (mode == QueueDispatchMode::Manual || mode == QueueDispatchMode::Immediate) {
            return;
        }
        const size_t n = (mode == QueueDispatchMode::SerializedThreadPool) ? 1 : 2;
        for (size_t i = 0; i < n; ++i) {
            workers.emplace_back([this]() { worker_loop(); });
        }
    }

    void worker_loop() {
        for (;;) {
            QueueItem item{};
            bool canceled = false;
            {
                std::unique_lock<std::mutex> lock(mtx);
                cv.wait(lock, [&]() { return terminated || !items.empty(); });
                if (items.empty() && terminated) {
                    return;
                }
                item = items.front();
                items.pop();
                canceled = terminated;
            }
            if (item.callback) {
                item.callback(item.context, canceled);
            }
        }
    }

    bool submit(void* context, XTaskQueueCallback cb) {
        if (!cb) return false;
        if (mode == QueueDispatchMode::Immediate) {
            bool canceled = false;
            {
                std::lock_guard<std::mutex> lock(mtx);
                canceled = terminated;
            }
            cb(context, canceled);
            return true;
        }
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (terminated) return false;
            items.push({ context, cb });
        }
        cv.notify_one();
        return true;
    }

    uint32_t dispatch_manual(uint32_t max_callbacks) {
        uint32_t count = 0;
        for (;;) {
            if (max_callbacks > 0 && count >= max_callbacks) break;
            QueueItem item{};
            bool canceled = false;
            {
                std::lock_guard<std::mutex> lock(mtx);
                if (items.empty()) break;
                item = items.front();
                items.pop();
                canceled = terminated;
            }
            if (item.callback) {
                item.callback(item.context, canceled);
            }
            ++count;
        }
        return count;
    }

    void terminate(bool wait) {
        {
            std::lock_guard<std::mutex> lock(mtx);
            terminated = true;
        }
        cv.notify_all();
        if (wait) {
            for (auto& t : workers) {
                if (t.joinable()) t.join();
            }
            workers.clear();
        }
    }
};

struct XMemTracker {
    std::mutex mtx;
    std::unordered_map<void*, size_t> sizes;
    XMemStats stats{};
};

XMemTracker& mem_tracker() {
    static XMemTracker tracker;
    return tracker;
}

} // namespace

struct XTaskQueueHandleImpl {
    PortState work;
    PortState completion;
    std::atomic<uint32_t> ref_count{ 1 };
};

struct XAsyncState {
    std::mutex mtx;
    std::condition_variable cv;
    bool completed = false;
    bool canceled = false;
    int32_t status = 1; // pending (> 0), 0 = S_OK, < 0 = error
    std::vector<uint8_t> result_bytes;
    XAsyncBlock* block = nullptr;
    std::function<int32_t(std::vector<uint8_t>&)> work_fn;
};

bool create_task_queue(QueueDispatchMode work_mode, QueueDispatchMode completion_mode, XTaskQueueHandle* out_queue) {
    if (!out_queue) return false;
    auto* q = new XTaskQueueHandleImpl();
    q->work.mode = work_mode;
    q->completion.mode = completion_mode;
    q->work.start_workers_if_needed();
    q->completion.start_workers_if_needed();
    *out_queue = q;
    return true;
}

void close_task_queue(XTaskQueueHandle queue) {
    if (!queue) return;
    if (queue->ref_count.fetch_sub(1) == 1) {
        queue->work.terminate(true);
        queue->completion.terminate(true);
        delete queue;
    }
}

bool submit_work_callback(XTaskQueueHandle queue, void* context, XTaskQueueCallback callback) {
    if (!queue) return false;
    return queue->work.submit(context, callback);
}

bool submit_completion_callback(XTaskQueueHandle queue, void* context, XTaskQueueCallback callback) {
    if (!queue) return false;
    return queue->completion.submit(context, callback);
}

uint32_t dispatch_manual_queue(XTaskQueueHandle queue, bool completion_port, uint32_t max_callbacks) {
    if (!queue) return 0;
    return completion_port ? queue->completion.dispatch_manual(max_callbacks)
                           : queue->work.dispatch_manual(max_callbacks);
}

void terminate_task_queue(XTaskQueueHandle queue, bool wait) {
    if (!queue) return;
    queue->work.terminate(wait);
    queue->completion.terminate(wait);
}

bool async_run(XAsyncBlock* async, std::function<int32_t(std::vector<uint8_t>& out_result)> work_fn) {
    if (!async || !work_fn) return false;
    auto state = std::make_shared<XAsyncState>();
    state->block = async;
    state->work_fn = std::move(work_fn);
    async->internal_state = state;

    auto* holder = new std::shared_ptr<XAsyncState>(state);
    auto work_cb = [](void* ctx, bool canceled) {
        auto* sp = static_cast<std::shared_ptr<XAsyncState>*>(ctx);
        std::shared_ptr<XAsyncState> st = *sp;
        delete sp;

        int32_t hr = 0;
        std::vector<uint8_t> out;
        bool was_canceled = canceled;
        {
            std::lock_guard<std::mutex> lock(st->mtx);
            was_canceled = was_canceled || st->canceled;
        }
        if (was_canceled) {
            hr = -2147467260; // E_ABORT
        } else {
            hr = st->work_fn(out);
        }

        {
            std::lock_guard<std::mutex> lock(st->mtx);
            st->result_bytes = std::move(out);
            st->status = hr;
            st->completed = true;
        }
        st->cv.notify_all();

        if (st->block && st->block->callback) {
            if (st->block->queue) {
                auto* comp_holder = new std::shared_ptr<XAsyncState>(st);
                if (!submit_completion_callback(st->block->queue, comp_holder, [](void* cctx, bool) {
                        auto* csp = static_cast<std::shared_ptr<XAsyncState>*>(cctx);
                        auto cst = *csp;
                        delete csp;
                        if (cst->block && cst->block->callback) {
                            cst->block->callback(cst->block);
                        }
                    })) {
                    delete comp_holder;
                    st->block->callback(st->block);
                }
            } else {
                st->block->callback(st->block);
            }
        }
    };

    if (async->queue) {
        if (!submit_work_callback(async->queue, holder, work_cb)) {
            delete holder;
            return false;
        }
    } else {
        std::thread([holder, work_cb]() { work_cb(holder, false); }).detach();
    }
    return true;
}

int32_t async_get_status(XAsyncBlock* async, bool wait) {
    if (!async || !async->internal_state) return -2147024809; // E_INVALIDARG
    auto& st = *async->internal_state;
    std::unique_lock<std::mutex> lock(st.mtx);
    if (wait) {
        st.cv.wait(lock, [&]() { return st.completed; });
    }
    return st.completed ? st.status : 1; // 1 = E_PENDING
}

bool async_get_result(XAsyncBlock* async, void* buffer, size_t buffer_size, size_t* out_written) {
    if (!async || !async->internal_state) return false;
    auto& st = *async->internal_state;
    std::lock_guard<std::mutex> lock(st.mtx);
    if (!st.completed || st.status < 0) return false;
    const size_t to_copy = std::min(buffer_size, st.result_bytes.size());
    if (buffer && to_copy > 0) {
        std::memcpy(buffer, st.result_bytes.data(), to_copy);
    }
    if (out_written) *out_written = to_copy;
    return true;
}

void async_cancel(XAsyncBlock* async) {
    if (!async || !async->internal_state) return;
    std::lock_guard<std::mutex> lock(async->internal_state->mtx);
    async->internal_state->canceled = true;
}

void* xmem_alloc(size_t size_bytes, size_t alignment) {
    const size_t align = std::max<size_t>(alignment, sizeof(void*));
    const size_t sz = std::max<size_t>(size_bytes, 1);
    void* ptr = _aligned_malloc(sz, align);
    if (!ptr) return nullptr;

    auto& tr = mem_tracker();
    std::lock_guard<std::mutex> lock(tr.mtx);
    tr.sizes[ptr] = sz;
    tr.stats.active_allocations += 1;
    tr.stats.total_allocations += 1;
    tr.stats.active_bytes += sz;
    tr.stats.peak_bytes = std::max(tr.stats.peak_bytes, tr.stats.active_bytes);
    return ptr;
}

void xmem_free(void* ptr) {
    if (!ptr) return;
    auto& tr = mem_tracker();
    {
        std::lock_guard<std::mutex> lock(tr.mtx);
        auto it = tr.sizes.find(ptr);
        if (it != tr.sizes.end()) {
            tr.stats.active_bytes = (tr.stats.active_bytes >= it->second) ? (tr.stats.active_bytes - it->second) : 0;
            tr.stats.active_allocations = tr.stats.active_allocations > 0 ? (tr.stats.active_allocations - 1) : 0;
            tr.sizes.erase(it);
        }
    }
    _aligned_free(ptr);
}

XMemStats xmem_query_stats() {
    auto& tr = mem_tracker();
    std::lock_guard<std::mutex> lock(tr.mtx);
    return tr.stats;
}

} // namespace xbridge::runtime::gdk
