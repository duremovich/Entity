#include "entity/remote/RemoteControlStore.hpp"
#include "entity/core/Utf8Sanitize.hpp"
#include <algorithm>
#include <cmath>

namespace entity::remote {

int RemoteControlStore::findSlotLocked(std::string_view patchId) const {
    auto it = m_idToSlot.find(std::string(patchId));
    return (it == m_idToSlot.end()) ? -1 : it->second;
}

int RemoteControlStore::allocateSlot(const std::string& patchId) {
    if (patchId.empty()) return -1;
    std::lock_guard<std::mutex> lock(m_idMutex);
    if (const int slot = findSlotLocked(patchId); slot >= 0) {
        if (m_heldFrees.erase(slot) == 0) return -1;
        // Taken over: this is its name now, any other one goes at the take.
        for (const auto& [id, s] : m_idToSlot) {
            if (s == slot && id != patchId) m_heldIds.insert(id);
        }
        m_heldIds.erase(patchId);
        return slot;
    }
    for (int i = 0; i < kMaxRemotePatches; ++i) {
        Slot& s = m_slots[static_cast<std::size_t>(i)];
        if (s.inUse.load(std::memory_order_relaxed)) continue;
        for (auto& v : s.values) v.store(0.0f, std::memory_order_relaxed);
        s.presentMask.store(0, std::memory_order_relaxed);
        s.engagedFlag.store(0, std::memory_order_relaxed);
        s.textGen.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> tl(s.textMutex);
            s.text.clear();
        }
        s.inUse.store(true, std::memory_order_release);
        m_idToSlot.emplace(patchId, i);
        return i;
    }
    return -1;  // table full
}

void RemoteControlStore::freeSlot(int slot) {
    if (slot < 0 || slot >= kMaxRemotePatches) return;
    std::lock_guard<std::mutex> lock(m_idMutex);
    if (m_holdFrees) {
        m_heldFrees.insert(slot);
        return;
    }
    freeSlotLocked(slot);
}

void RemoteControlStore::holdFrees(bool hold) {
    std::lock_guard<std::mutex> lock(m_idMutex);
    m_holdFrees = hold;
    if (hold) return;
    for (const int slot : m_heldFrees) freeSlotLocked(slot);
    m_heldFrees.clear();
    for (const std::string& id : m_heldIds) m_idToSlot.erase(id);
    m_heldIds.clear();
}

void RemoteControlStore::freeSlotLocked(int slot) {
    std::erase_if(m_idToSlot, [slot](const auto& entry) { return entry.second == slot; });
    Slot& s = m_slots[static_cast<std::size_t>(slot)];
    s.engagedFlag.store(0, std::memory_order_relaxed);
    s.presentMask.store(0, std::memory_order_relaxed);
    s.inUse.store(false, std::memory_order_release);
}

bool RemoteControlStore::renameSlot(int slot, const std::string& newId) {
    if (slot < 0 || slot >= kMaxRemotePatches || newId.empty()) return false;
    std::lock_guard<std::mutex> lock(m_idMutex);
    // Its own name from before the hold may come back.
    const bool back = m_heldIds.contains(newId) && findSlotLocked(newId) == slot;
    if (!back && m_idToSlot.count(newId)) return false;
    const auto now = std::find_if(m_idToSlot.begin(), m_idToSlot.end(), [&](const auto& entry) {
        return entry.second == slot && !m_heldIds.contains(entry.first);
    });
    if (now == m_idToSlot.end()) return false;
    if (m_holdFrees) {
        m_heldIds.insert(now->first);
    } else {
        m_idToSlot.erase(now);
    }
    m_heldIds.erase(newId);
    m_idToSlot.emplace(newId, slot);
    return true;
}

void RemoteControlStore::reset() {
    std::lock_guard<std::mutex> lock(m_idMutex);
    m_idToSlot.clear();
    m_heldFrees.clear();
    m_heldIds.clear();
    for (auto& s : m_slots) {
        s.engagedFlag.store(0, std::memory_order_relaxed);
        s.presentMask.store(0, std::memory_order_relaxed);
        s.inUse.store(false, std::memory_order_release);
    }
}

void RemoteControlStore::setEngaged(int slot, bool e) {
    if (slot < 0 || slot >= kMaxRemotePatches) return;
    m_slots[static_cast<std::size_t>(slot)]
        .engagedFlag.store(e ? 1u : 0u, std::memory_order_release);
}

bool RemoteControlStore::setParamById(std::string_view patchId,
                                      RemoteParam p, float value) {
    // One NaN or Inf would make every RenderFrame fail its JSON round trip and
    // stop video uploads until a good value arrived (#118).
    if (!std::isfinite(value)) return false;
    std::lock_guard<std::mutex> lock(m_idMutex);
    const int slot = findSlotLocked(patchId);
    if (slot < 0) return false;
    Slot& s = m_slots[static_cast<std::size_t>(slot)];
    s.values[static_cast<std::size_t>(p)].store(value,
                                                std::memory_order_relaxed);
    s.presentMask.fetch_or(1u << static_cast<unsigned>(p),
                           std::memory_order_release);
    return true;
}

bool RemoteControlStore::setEngagedById(std::string_view patchId, bool e) {
    std::lock_guard<std::mutex> lock(m_idMutex);
    const int slot = findSlotLocked(patchId);
    if (slot < 0) return false;
    m_slots[static_cast<std::size_t>(slot)]
        .engagedFlag.store(e ? 1u : 0u, std::memory_order_release);
    return true;
}

bool RemoteControlStore::setByName(std::string_view patchId, std::string_view param,
                                   double value) {
    const float f = static_cast<float>(value);
    if (param == "opacity")  return setParamById(patchId, RemoteParam::Opacity,  f);
    if (param == "pos/x")    return setParamById(patchId, RemoteParam::PosX,     f);
    if (param == "pos/y")    return setParamById(patchId, RemoteParam::PosY,     f);
    if (param == "scale/x")  return setParamById(patchId, RemoteParam::ScaleX,   f);
    if (param == "scale/y")  return setParamById(patchId, RemoteParam::ScaleY,   f);
    if (param == "rotation") return setParamById(patchId, RemoteParam::Rotation, f);
    if (param == "remote")   return setEngagedById(patchId, value != 0.0);
    return false;
}

bool RemoteControlStore::setTextById(std::string_view patchId,
                                     std::string_view text) {
    // Network text (OSC string args) is not guaranteed to be UTF-8. It is
    // copied into TextLayerState and from there into the project file, and
    // json::dump() throws on a bad byte, which would make every save and
    // autosave fail. Repair it here, where it enters the editor.
    const std::string clean = entity::sanitizeUtf8(text);
    std::lock_guard<std::mutex> lock(m_idMutex);
    const int slot = findSlotLocked(patchId);
    if (slot < 0) return false;
    Slot& s = m_slots[static_cast<std::size_t>(slot)];
    {
        std::lock_guard<std::mutex> tl(s.textMutex);
        s.text = clean;
    }
    s.textGen.fetch_add(1, std::memory_order_release);
    return true;
}

RemoteControlStore::Sample RemoteControlStore::sample(int slot) const noexcept {
    Sample out;
    if (slot < 0 || slot >= kMaxRemotePatches) return out;
    const Slot& s = m_slots[static_cast<std::size_t>(slot)];
    if (!s.inUse.load(std::memory_order_acquire)) return out;
    out.engaged     = s.engagedFlag.load(std::memory_order_acquire) != 0;
    out.presentMask = s.presentMask.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < kRemoteParamCount; ++i) {
        out.values[i] = s.values[i].load(std::memory_order_relaxed);
    }
    return out;
}

bool RemoteControlStore::engaged(int slot) const noexcept {
    if (slot < 0 || slot >= kMaxRemotePatches) return false;
    return m_slots[static_cast<std::size_t>(slot)]
               .engagedFlag.load(std::memory_order_acquire) != 0;
}

std::optional<std::string>
RemoteControlStore::consumeText(int slot, std::uint32_t& lastSeenGen) const {
    if (slot < 0 || slot >= kMaxRemotePatches) return std::nullopt;
    const Slot& s = m_slots[static_cast<std::size_t>(slot)];
    const std::uint32_t gen = s.textGen.load(std::memory_order_acquire);
    if (gen == lastSeenGen) return std::nullopt;
    lastSeenGen = gen;
    std::lock_guard<std::mutex> tl(s.textMutex);
    return s.text;
}

} // namespace entity::remote
