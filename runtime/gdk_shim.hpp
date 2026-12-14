#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace xbridge::runtime::gdk {

enum class QueueDispatchMode : uint32_t {
    ThreadPool = 0,
    SerializedThreadPool = 1,
    Manual = 2,
    Immediate = 3,
};

struct XTaskQueueHandleImpl;
using XTaskQueueHandle = XTaskQueueHandleImpl*;
using XTaskQueueCallback = void (*)(void* context, bool canceled);

bool create_task_queue(QueueDispatchMode work_mode, QueueDispatchMode completion_mode, XTaskQueueHandle* out_queue);
void close_task_queue(XTaskQueueHandle queue);
bool submit_work_callback(XTaskQueueHandle queue, void* context, XTaskQueueCallback callback);
bool submit_completion_callback(XTaskQueueHandle queue, void* context, XTaskQueueCallback callback);
// Drains manual queues; returns number of callbacks dispatched.
uint32_t dispatch_manual_queue(XTaskQueueHandle queue, bool completion_port, uint32_t max_callbacks = 0);
void terminate_task_queue(XTaskQueueHandle queue, bool wait = true);

struct XAsyncState;

struct XAsyncBlock {
    XTaskQueueHandle queue = nullptr;
    void* context = nullptr;
    void (*callback)(XAsyncBlock* async) = nullptr;
    std::shared_ptr<XAsyncState> internal_state;
};

using XAsyncWorkFn = int32_t (*)(XAsyncBlock* async, void* payload, size_t payload_size);

bool async_run(XAsyncBlock* async, std::function<int32_t(std::vector<uint8_t>& out_result)> work_fn);
int32_t async_get_status(XAsyncBlock* async, bool wait = false);
bool async_get_result(XAsyncBlock* async, void* buffer, size_t buffer_size, size_t* out_written = nullptr);
void async_cancel(XAsyncBlock* async);

struct XMemStats {
    uint64_t active_allocations = 0;
    uint64_t active_bytes = 0;
    uint64_t total_allocations = 0;
    uint64_t peak_bytes = 0;
};

void* xmem_alloc(size_t size_bytes, size_t alignment = 16);
void xmem_free(void* ptr);
XMemStats xmem_query_stats();

} // namespace xbridge::runtime::gdk
