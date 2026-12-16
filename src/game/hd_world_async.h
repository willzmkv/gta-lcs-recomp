#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace lcs::game {

// Exact CClock::GetIsTimeInRange(hour_on, hour_off) semantics in pure C++.
inline bool is_game_hour_in_range(uint8_t cur_hour, uint8_t hour_on, uint8_t hour_off) {
    if (hour_on <= hour_off) {
        return cur_hour >= hour_on && cur_hour < hour_off;
    }
    return cur_hour >= hour_on || cur_hour < hour_off;
}

struct HdCellReadRequest {
    uint64_t key = 0;
    uint64_t generation = 0;
    uint64_t file_offset = 0;
    uint32_t payload_size = 0;
};

struct HdCellReadResult {
    uint64_t key = 0;
    uint64_t generation = 0;
    bool ok = false;
    std::vector<uint8_t> bytes;
};

// Background I/O worker for HD World .img cell payloads.
// Thread-safe, deduplicates in-flight/ready keys per generation, and discards
// stale-generation reads immediately when the active island/level changes.
class HdWorldAsyncReader {
public:
    using ReadFn = std::function<bool(const HdCellReadRequest&, std::vector<uint8_t>&)>;

    explicit HdWorldAsyncReader(ReadFn reader)
        : m_reader(std::move(reader)), m_worker([this]() { worker_loop(); }) {}

    ~HdWorldAsyncReader() {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_stop = true;
            m_pending.clear();
            m_ready.clear();
            m_in_flight.clear();
        }
        m_cv.notify_all();
        if (m_worker.joinable()) {
            m_worker.join();
        }
    }

    HdWorldAsyncReader(const HdWorldAsyncReader&) = delete;
    HdWorldAsyncReader& operator=(const HdWorldAsyncReader&) = delete;

    bool enqueue(const HdCellReadRequest& req) {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            if (m_stop || req.generation != m_generation) return false;
            if (!m_in_flight.insert(req.key).second) return false;
            m_pending.push_back(req);
        }
        m_cv.notify_one();
        return true;
    }

    void set_generation(uint64_t new_generation) {
        std::lock_guard<std::mutex> lk(m_mtx);
        if (new_generation == m_generation) return;
        m_generation = new_generation;
        m_pending.clear();
        m_ready.clear();
        m_in_flight.clear();
    }

    bool try_pop_ready(uint64_t expected_generation, HdCellReadResult& out) {
        std::lock_guard<std::mutex> lk(m_mtx);
        while (!m_ready.empty()) {
            HdCellReadResult front = std::move(m_ready.front());
            m_ready.pop_front();
            if (front.generation == m_generation) {
                m_in_flight.erase(front.key);
            }
            if (front.generation != expected_generation) {
                continue;
            }
            out = std::move(front);
            return true;
        }
        return false;
    }

private:
    void worker_loop() {
        while (true) {
            HdCellReadRequest req{};
            {
                std::unique_lock<std::mutex> lk(m_mtx);
                m_cv.wait(lk, [this]() { return m_stop || !m_pending.empty(); });
                if (m_stop) return;
                req = m_pending.front();
                m_pending.pop_front();
                if (req.generation != m_generation) {
                    continue;
                }
            }

            std::vector<uint8_t> buf;
            const bool ok = m_reader ? m_reader(req, buf) : false;

            {
                std::lock_guard<std::mutex> lk(m_mtx);
                if (m_stop || req.generation != m_generation) {
                    continue;
                }
                m_ready.push_back(HdCellReadResult{
                    .key = req.key,
                    .generation = req.generation,
                    .ok = ok,
                    .bytes = std::move(buf),
                });
            }
        }
    }

    ReadFn m_reader;
    mutable std::mutex m_mtx;
    std::condition_variable m_cv;
    bool m_stop = false;
    uint64_t m_generation = 0;
    std::deque<HdCellReadRequest> m_pending;
    std::deque<HdCellReadResult> m_ready;
    std::unordered_set<uint64_t> m_in_flight;
    std::thread m_worker;
};

} // namespace lcs::game
