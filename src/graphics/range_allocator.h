#pragma once
// Which parts of one buffer are in use. No graphics API here: the renderer owns the buffer, and gives a range
// back only once the GPU is done with it.

#include <cstddef>
#include <iterator>
#include <map>
#include <set>
#include <utility>

namespace lcs::graphics {

class RangeAllocator {
public:
    static constexpr size_t kGranularity = 256; // offsets and sizes: aligned for every vertex and index format
    static constexpr size_t kNone = static_cast<size_t>(-1);

    explicit RangeAllocator(size_t capacity) : m_capacity(capacity / kGranularity * kGranularity) {
        if (m_capacity) add_hole(0, m_capacity);
    }

    // The offset of `bytes` in the smallest hole that holds them, or kNone.
    size_t allocate(size_t bytes) {
        if (bytes == 0 || bytes > m_capacity) return kNone;
        const size_t need = round_up(bytes);
        const auto best = m_by_size.lower_bound({need, 0});
        if (best == m_by_size.end()) return kNone;
        const auto [size, offset] = *best;
        remove_hole(m_free.find(offset));
        if (size > need) add_hole(offset + need, size - need);
        m_used += need;
        return offset;
    }

    // `bytes` as given to allocate(). Neighbouring holes are joined.
    void release(size_t offset, size_t bytes) {
        if (bytes == 0) return;
        size_t size = round_up(bytes);
        m_used -= size;
        auto next = m_free.lower_bound(offset);
        if (next != m_free.end() && offset + size == next->first) {
            size += next->second;
            next = remove_hole(next);
        }
        if (next != m_free.begin()) {
            const auto prev = std::prev(next);
            if (prev->first + prev->second == offset) {
                offset = prev->first;
                size += prev->second;
                remove_hole(prev);
            }
        }
        add_hole(offset, size);
    }

    size_t used() const { return m_used; }
    size_t capacity() const { return m_capacity; }
    size_t holes() const { return m_free.size(); }

private:
    static size_t round_up(size_t n) { return (n + kGranularity - 1) / kGranularity * kGranularity; }

    using Holes = std::map<size_t, size_t>; // offset -> size

    void add_hole(size_t offset, size_t size) {
        m_free.emplace(offset, size);
        m_by_size.emplace(size, offset);
    }
    Holes::iterator remove_hole(Holes::iterator it) {
        m_by_size.erase({it->second, it->first});
        return m_free.erase(it);
    }

    size_t m_capacity = 0;
    size_t m_used = 0;
    Holes m_free;
    std::set<std::pair<size_t, size_t>> m_by_size; // the same holes as (size, offset)
};

} // namespace lcs::graphics
