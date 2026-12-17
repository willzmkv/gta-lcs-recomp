#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace lcs::graphics {

inline bool async_vram_free_enabled(const char* env_val) {
    return !(env_val && env_val[0] == '0');
}

// Background worker that releases batches of retired GPU resources off the render thread.
// Destructor and drain() guarantee all enqueued items are released before returning.
template <typename T>
class AsyncResourceReleaser {
public:
    using ReleaseFn = std::function<void(T&&)>;

    explicit AsyncResourceReleaser(ReleaseFn fn = {})
        : m_release(std::move(fn)), m_worker([this]() { worker_loop(); }) {}

    ~AsyncResourceReleaser() {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_stop = true;
        }
        m_cv.notify_all();
        if (m_worker.joinable()) {
            m_worker.join();
        }
    }

    AsyncResourceReleaser(const AsyncResourceReleaser&) = delete;
    AsyncResourceReleaser& operator=(const AsyncResourceReleaser&) = delete;

    void enqueue_batch(std::vector<T>&& batch) {
        if (batch.empty()) return;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_queue.push_back(std::move(batch));
        }
        m_cv.notify_one();
    }

    void drain() {
        std::unique_lock<std::mutex> lk(m_mtx);
        m_idle_cv.wait(lk, [this]() { return m_queue.empty() && !m_busy; });
    }

    size_t released_count() const {
        return m_released.load(std::memory_order_relaxed);
    }

private:
    void worker_loop() {
        while (true) {
            std::vector<T> batch;
            {
                std::unique_lock<std::mutex> lk(m_mtx);
                m_cv.wait(lk, [this]() { return m_stop || !m_queue.empty(); });
                if (m_queue.empty()) {
                    if (m_stop) return;
                    continue;
                }
                batch = std::move(m_queue.front());
                m_queue.pop_front();
                m_busy = true;
            }

            if (m_release) {
                for (auto& item : batch) {
                    m_release(std::move(item));
                }
            }
            const size_t n = batch.size();
            batch.clear();
            m_released.fetch_add(n, std::memory_order_relaxed);

            {
                std::lock_guard<std::mutex> lk(m_mtx);
                m_busy = false;
                if (m_queue.empty()) {
                    m_idle_cv.notify_all();
                }
            }
        }
    }

    ReleaseFn m_release;
    mutable std::mutex m_mtx;
    std::condition_variable m_cv;
    std::condition_variable m_idle_cv;
    bool m_stop = false;
    bool m_busy = false;
    std::deque<std::vector<T>> m_queue;
    std::atomic<size_t> m_released{0};
    std::thread m_worker;
};

} // namespace lcs::graphics
