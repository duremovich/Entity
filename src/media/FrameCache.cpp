#include "entity/media/FrameCache.hpp"

#include "entity/media/DecodeBufferPool.hpp"
#include "entity/profile/Tracy.hpp"

#include <vector>

namespace entity {

FrameCache::FrameCache(size_t maxBytes)
    : m_maxBytes(maxBytes)
{
}

FrameCache::~FrameCache() = default;

void FrameCache::put(entt::entity clip, FrameNumber frame, DecodedFrame&& data) {
    // Disabled cache: don't pretend to store anything. Caller should still
    // function (next get() returns a miss, decoder gets re-asked).
    if (m_maxBytes == 0) return;

    const size_t bytes = data.size();
    // A zero-byte frame is almost certainly a decode error; refuse to cache
    // it so a bad decode doesn't pollute the cache with phantom hits that
    // upload empty buffers.
    if (bytes == 0) return;

    std::list<Entry> gone;  // freed after unlocking: the show thread waits for it
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);

    // Move into a heap allocation so the cache can hand out shared_ptr<const>
    // aliases without copying the pixel buffer. Custom deleter recycles the
    // pixel buffer to the DecodeBufferPool when the last lease drops --
    // eliminates the per-frame ~37.7 MB malloc that produced visible
    // stuttering on 4K ProRes 4444. The deleter captures m_pool by value
    // (a weak_ptr copy) so it survives FrameCache destruction; if the pool
    // dies first, weak_ptr.lock() returns null and the buffer falls through
    // to plain delete.
    auto framePtr = std::shared_ptr<DecodedFrame>(
        new DecodedFrame(std::move(data)),
        [poolWeak = m_pool](DecodedFrame* p) {
            // CpuHeap frames: recycle the pixel vector into the DecodeBufferPool
            // so the next frame can reuse the allocation without a malloc.
            // UploadHeap frames: the uploadBuf shared_ptr drops naturally when
            // `delete p` runs below; the UploadHeapBufferPool deleter (Phase 1)
            // handles the GPU fence-wait and pool recycle internally.
            if (p->storage == DecodedFrame::Storage::CpuHeap) {
                if (auto pool = poolWeak.lock()) {
                    if (!p->cpuData.empty()) {
                        pool->release(std::move(p->cpuData));
                    }
                }
            }
            delete p;
        });

    const Key key{clip, frame};

    // Replace-in-place if the key already exists. Common when a clip resyncs
    // from the same source position (e.g. ping-pong overshoot then re-seek).
    if (auto it = m_index.find(key); it != m_index.end()) {
        m_bytesUsed -= it->second->bytes;
        gone.splice(gone.end(), m_lru, it->second);
        m_index.erase(it);
    }

    m_lru.push_front(Entry{key, std::shared_ptr<const DecodedFrame>(std::move(framePtr)), bytes});
    m_index.emplace(key, m_lru.begin());
    m_bytesUsed += bytes;

    evictUntilUnderBudget(gone);
}

FrameLease FrameCache::get(entt::entity clip, FrameNumber frame) {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);

    auto it = m_index.find(Key{clip, frame});
    if (it == m_index.end()) {
        m_misses.fetch_add(1, std::memory_order_relaxed);
        return FrameLease{};
    }

    // Promote to MRU (front of list). std::list::splice keeps the iterator
    // valid, so the index entry doesn't need updating.
    m_lru.splice(m_lru.begin(), m_lru, it->second);
    m_hits.fetch_add(1, std::memory_order_relaxed);
    return FrameLease{it->second->frame};
}

FrameLease FrameCache::getStandIn(entt::entity clip, FrameNumber frame) {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    auto it = m_index.find(Key{clip, frame});
    if (it == m_index.end()) return FrameLease{};
    m_lru.splice(m_lru.begin(), m_lru, it->second);
    return FrameLease{it->second->frame};
}

bool FrameCache::has(entt::entity clip, FrameNumber frame) const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    return m_index.find(Key{clip, frame}) != m_index.end();
}

std::optional<FrameNumber> FrameCache::nearestTo(entt::entity clip, FrameNumber target) const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);

    // Linear scan over all entries belonging to this clip. With LRU storage
    // we don't keep a per-clip sorted index; under steady-state playback
    // the cache holds tens-to-hundreds of entries total, so this is fine.
    // If profiling ever flags it, the fix is a per-clip sorted set of frame
    // numbers maintained alongside the LRU list.
    std::optional<FrameNumber> best;
    int64_t                    bestDist = 0;

    for (const auto& entry : m_lru) {
        if (entry.key.clip != clip) continue;
        int64_t dist = static_cast<int64_t>(entry.key.frame) - static_cast<int64_t>(target);
        if (dist < 0) dist = -dist;
        if (!best || dist < bestDist) {
            best = entry.key.frame;
            bestDist = dist;
        }
    }
    return best;
}

void FrameCache::evictClip(entt::entity clip) {
    std::list<Entry> gone;  // freed after unlocking: the show thread waits for it
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);

    for (auto it = m_lru.begin(); it != m_lru.end(); ) {
        if (it->key.clip == clip) {
            m_bytesUsed -= it->bytes;
            m_index.erase(it->key);
            gone.splice(gone.end(), m_lru, it++);
        } else {
            ++it;
        }
    }
}

void FrameCache::exchange(entt::entity a, entt::entity b) {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    std::vector<Lru::iterator> moved;
    for (auto it = m_lru.begin(); it != m_lru.end(); ++it) {
        if (it->key.clip != a && it->key.clip != b) continue;
        m_index.erase(it->key);
        it->key.clip = it->key.clip == a ? b : a;
        moved.push_back(it);
    }
    for (const auto& it : moved) m_index.emplace(it->key, it);
}

void FrameCache::setMaxBytes(size_t maxBytes) {
    std::list<Entry> gone;  // freed after unlocking: the show thread waits for it
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    m_maxBytes = maxBytes;
    evictUntilUnderBudget(gone);
}

void FrameCache::setBufferPool(std::shared_ptr<DecodeBufferPool> pool) {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    m_pool = pool;
}

size_t FrameCache::maxBytes() const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    return m_maxBytes;
}

size_t FrameCache::bytesUsed() const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    return m_bytesUsed;
}

size_t FrameCache::entryCount() const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_mutex);
    return m_index.size();
}

std::pair<uint64_t, uint64_t> FrameCache::consumeAccessCounters() {
    const uint64_t hits   = m_hits.exchange(0, std::memory_order_relaxed);
    const uint64_t misses = m_misses.exchange(0, std::memory_order_relaxed);
    return {hits, misses};
}

void FrameCache::evictUntilUnderBudget(std::list<Entry>& gone) {
    // Caller holds m_mutex.
    while (m_bytesUsed > m_maxBytes && !m_lru.empty()) {
        auto& tail = m_lru.back();
        m_bytesUsed -= tail.bytes;
        m_index.erase(tail.key);
        gone.splice(gone.end(), m_lru, std::prev(m_lru.end()));
    }
}

} // namespace entity
