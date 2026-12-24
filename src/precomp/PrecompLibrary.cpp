#include "entity/precomp/PrecompLibrary.hpp"

#include "entity/components/Precomp.hpp"
#include "entity/precomp/PrecompInstancer.hpp"
#include "entity/timeline/Timeline.hpp"

#include <algorithm>
#include <iostream>
#include <random>

namespace entity {

PrecompDefinition::PrecompDefinition() = default;

PrecompDefinition::~PrecompDefinition() {
    if (timeline) timeline->clear();
}

PrecompLibrary::PrecompLibrary(entt::registry& registry)
    : m_registry(registry) {}

PrecompLibrary::~PrecompLibrary() = default;

PrecompDefinition* PrecompLibrary::createDefinition(const std::string& name,
                                                    std::uint32_t canvasWidth,
                                                    std::uint32_t canvasHeight,
                                                    double frameRate,
                                                    FrameNumber durationFrames,
                                                    std::string id) {
    auto def = std::make_unique<PrecompDefinition>();
    def->name         = name;
    def->canvasWidth  = canvasWidth;
    def->canvasHeight = canvasHeight;
    def->frameRate    = (frameRate > 0.0) ? frameRate : 30.0;
    def->durationFrames = (durationFrames >= 0) ? durationFrames : 0;

    while (id.empty() || findDefinition(id) != nullptr) id = generateId();
    def->id = std::move(id);

    def->timeline = std::make_unique<Timeline>(m_registry);
    def->timeline->setFrameRate(def->frameRate);
    def->timeline->setDuration(def->timeline->frameToTime(def->durationFrames));

    // Copies, pastes and undone deletes on this timeline.
    def->timeline->setClipCreatedCallback(
        [&registry = m_registry, id = def->id](entt::entity layer, const std::string&) {
            adoptPrecompMember(registry, layer, id);
        });

    m_definitions.push_back(std::move(def));
    PrecompDefinition* created = m_definitions.back().get();
    std::cout << "[PrecompLibrary] Created definition '" << created->name
              << "' id=" << created->id
              << " canvas=" << created->canvasWidth << "x" << created->canvasHeight
              << " fps=" << created->frameRate
              << " durationFrames=" << created->durationFrames << std::endl;
    return created;
}

PrecompDefinition* PrecompLibrary::findDefinition(const std::string& id) {
    for (auto& def : m_definitions) {
        if (def->id == id) return def.get();
    }
    return nullptr;
}

const PrecompDefinition* PrecompLibrary::findDefinition(const std::string& id) const {
    for (const auto& def : m_definitions) {
        if (def->id == id) return def.get();
    }
    return nullptr;
}

bool PrecompLibrary::touch(const std::string& id) {
    PrecompDefinition* def = findDefinition(id);
    if (!def) return false;
    ++def->version;
    return true;
}

PrecompDefinition* PrecompLibrary::find(const std::string& idOrName) {
    if (auto* def = findDefinition(idOrName)) return def;
    for (auto& def : m_definitions) {
        if (def->name == idOrName) return def.get();
    }
    return nullptr;
}

std::unique_ptr<PrecompDefinition> PrecompLibrary::take(const std::string& id) {
    const auto it = std::find_if(m_definitions.begin(), m_definitions.end(),
                                 [&](const auto& def) { return def->id == id; });
    if (it == m_definitions.end()) return nullptr;
    if (m_removing) m_removing(id);
    auto def = std::move(*it);
    m_definitions.erase(it);
    return def;
}

void PrecompLibrary::put(std::unique_ptr<PrecompDefinition> definition) {
    if (definition) m_definitions.push_back(std::move(definition));
}

std::size_t PrecompLibrary::instanceCount(const std::string& id) const {
    std::size_t n = 0;
    for (auto [e, pre] : m_registry.view<PrecompInstance>(entt::exclude<PrecompPreview>).each()) n += pre.definitionId == id;
    return n;
}

bool PrecompLibrary::canDelete(const std::string& id) const {
    return findDefinition(id) != nullptr && instanceCount(id) == 0;
}

void PrecompLibrary::clear() {
    m_definitions.clear();
}

std::string PrecompLibrary::generateId() const {
    // No uuid utility exists in-tree; ids only need in-project uniqueness
    // (stability comes from being persisted strings — Phase F).
    static std::mt19937_64 rng{std::random_device{}()};
    static constexpr char kHex[] = "0123456789abcdef";
    std::uniform_int_distribution<int> dist(0, 15);
    std::string id = "precomp-";
    for (int i = 0; i < 16; ++i) id += kHex[dist(rng)];
    return id;
}

} // namespace entity
