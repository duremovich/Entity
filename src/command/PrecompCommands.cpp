#include "entity/director/PreviewDoubles.hpp"
#include "entity/command/PrecompCommands.hpp"

#include "entity/components/Precomp.hpp"
#include "entity/components/TimelineTrack.hpp"
#include "entity/core/Engine.hpp"
#include "entity/precomp/PrecompClock.hpp"
#include "entity/timeline/Timeline.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace entity {

namespace {

using nlohmann::json;

entt::entity layerAt(Engine& engine, int trackIndex, int layerIndex) {
    const auto& tracks = engine.getTimeline()->getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return entt::null;
    const auto* track = engine.getRegistry().try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track || layerIndex < 0 || layerIndex >= static_cast<int>(track->layers.size())) {
        return entt::null;
    }
    return track->layers[layerIndex];
}

const char* modeName(PlaybackMode mode) {
    switch (mode) {
        case PlaybackMode::Loop:     return "Loop";
        case PlaybackMode::PingPong: return "PingPong";
        case PlaybackMode::Freeze:   break;
    }
    return "Freeze";
}

std::optional<PlaybackMode> modeFrom(const std::string& name) {
    for (PlaybackMode m : {PlaybackMode::Freeze, PlaybackMode::Loop, PlaybackMode::PingPong}) {
        if (name == modeName(m)) return m;
    }
    return std::nullopt;
}

void apply(PrecompDefinition& def, const PrecompSettings& s) {
    def.name           = s.name;
    def.canvasWidth    = s.width;
    def.canvasHeight   = s.height;
    def.frameRate      = s.frameRate;
    def.durationFrames = s.durationFrames;
    def.timeline->setFrameRate(s.frameRate);
    def.timeline->setDuration(def.timeline->frameToTime(s.durationFrames));
}

PrecompDefinition* find(Engine& engine, const std::string& idOrName, const char* who) {
    auto* library = engine.getPrecompLibrary();
    auto* def = library ? library->find(idOrName) : nullptr;
    if (!def) std::cerr << "[" << who << "] no precomp '" << idOrName << "'" << std::endl;
    return def;
}

} // namespace

bool PrecompSettings::valid() const {
    return width >= 16 && width <= 8192 && height >= 16 && height <= 8192 &&
           std::isfinite(frameRate) && frameRate >= 1.0 && frameRate <= 240.0 &&
           durationFrames > 0;
}

PrecompSettings PrecompSettings::of(const PrecompDefinition& def) {
    return {def.name, def.canvasWidth, def.canvasHeight, def.frameRate, def.durationFrames};
}

// ---------------------------------------------------------------------------

bool CreatePrecompDefinitionCommand::execute(Engine& engine) {
    auto* library = engine.getPrecompLibrary();
    if (!library || !m_settings.valid()) {
        std::cerr << "[CreatePrecompDefinition] size, frame rate or duration out of range"
                  << std::endl;
        return false;
    }
    auto* def = library->createDefinition(m_settings.name, m_settings.width, m_settings.height,
                                          m_settings.frameRate, m_settings.durationFrames);
    def->timeline->createTrack("Video Track 1");
    m_id = def->id;
    return true;
}

bool CreatePrecompDefinitionCommand::undo(Engine& engine) {
    auto* library = engine.getPrecompLibrary();
    if (!library || !library->canDelete(m_id)) return false;
    m_removed = library->take(m_id);
    return true;
}

bool CreatePrecompDefinitionCommand::redo(Engine& engine) {
    if (!m_removed) return false;
    engine.getPrecompLibrary()->put(std::move(m_removed));
    return true;
}

json CreatePrecompDefinitionCommand::toJson() const {
    return {{"type", "CreatePrecompDefinition"}, {"name", m_settings.name},
            {"width", m_settings.width}, {"height", m_settings.height},
            {"frameRate", m_settings.frameRate}, {"durationFrames", m_settings.durationFrames}};
}

std::string CreatePrecompDefinitionCommand::getDescription() const {
    return "Create precomp '" + m_settings.name + "'";
}

CommandPtr CreatePrecompDefinitionCommand::fromJson(const json& j) {
    PrecompSettings s;
    s.name           = j.value("name", s.name);
    s.width          = j.value("width", s.width);
    s.height         = j.value("height", s.height);
    s.frameRate      = j.value("frameRate", s.frameRate);
    s.durationFrames = j.value("durationFrames", s.durationFrames);
    return std::make_unique<CreatePrecompDefinitionCommand>(std::move(s));
}

// ---------------------------------------------------------------------------

bool DeletePrecompDefinitionCommand::execute(Engine& engine) {
    auto* def = find(engine, m_definition, "DeletePrecompDefinition");
    if (!def) return false;
    auto* library = engine.getPrecompLibrary();
    if (!library->canDelete(def->id)) {
        std::cerr << "[DeletePrecompDefinition] '" << def->name << "' is used by "
                  << library->instanceCount(def->id) << " layer(s) on the timeline" << std::endl;
        return false;
    }
    m_definition = def->id;
    m_removed    = library->take(def->id);
    return true;
}

bool DeletePrecompDefinitionCommand::undo(Engine& engine) {
    if (!m_removed) return false;
    engine.getPrecompLibrary()->put(std::move(m_removed));
    return true;
}

json DeletePrecompDefinitionCommand::toJson() const {
    return {{"type", "DeletePrecompDefinition"}, {"definition", m_definition}};
}

std::string DeletePrecompDefinitionCommand::getDescription() const {
    return "Delete precomp '" + (m_removed ? m_removed->name : m_definition) + "'";
}

CommandPtr DeletePrecompDefinitionCommand::fromJson(const json& j) {
    return std::make_unique<DeletePrecompDefinitionCommand>(j.value("definition", ""));
}

// ---------------------------------------------------------------------------

SetPrecompDefinitionCommand::SetPrecompDefinitionCommand(std::string definition, json changes)
    : m_definition(std::move(definition)),
      m_changes(std::make_shared<json>(std::move(changes))) {}

bool SetPrecompDefinitionCommand::execute(Engine& engine) {
    auto* def = find(engine, m_definition, "SetPrecompDefinition");
    if (!def) return false;
    m_before = PrecompSettings::of(*def);
    PrecompSettings s = m_before;
    s.name           = m_changes->value("name", s.name);
    s.width          = m_changes->value("width", s.width);
    s.height         = m_changes->value("height", s.height);
    s.frameRate      = m_changes->value("frameRate", s.frameRate);
    s.durationFrames = m_changes->value("durationFrames", s.durationFrames);
    if (!s.valid()) {
        std::cerr << "[SetPrecompDefinition] size, frame rate or duration out of range"
                  << std::endl;
        return false;
    }
    m_definition = def->id;
    apply(*def, s);
    engine.getPrecompLibrary()->touch(def->id);
    return true;
}

bool SetPrecompDefinitionCommand::undo(Engine& engine) {
    auto* def = find(engine, m_definition, "SetPrecompDefinition");
    if (!def) return false;
    apply(*def, m_before);
    engine.getPrecompLibrary()->touch(def->id);
    return true;
}

json SetPrecompDefinitionCommand::toJson() const {
    json j = *m_changes;
    j["type"]       = "SetPrecompDefinition";
    j["definition"] = m_definition;
    return j;
}

std::string SetPrecompDefinitionCommand::getDescription() const { return "Edit precomp"; }

CommandPtr SetPrecompDefinitionCommand::fromJson(const json& j) {
    json changes = json::object();
    for (const char* key : {"name", "width", "height", "frameRate", "durationFrames"}) {
        if (j.contains(key)) changes[key] = j.at(key);
    }
    return std::make_unique<SetPrecompDefinitionCommand>(j.value("definition", ""),
                                                         std::move(changes));
}

// ---------------------------------------------------------------------------

bool CreatePrecompInstanceCommand::execute(Engine& engine) {
    const auto* def = find(engine, m_definition, "CreatePrecompInstance");
    if (!def) return false;
    const FrameNumber once = std::max<FrameNumber>(
        1, std::llround(static_cast<double>(def->durationFrames) *
                        engine.getTimeline()->getFrameRate() / def->frameRate));
    return created(engine, engine.createPrecompInstance(def->id, m_trackIndex, m_startFrame,
                                                        m_duration.value_or(once)));
}

json CreatePrecompInstanceCommand::toJson() const {
    json j = {{"type", "CreatePrecompInstance"}, {"definition", m_definition},
              {"trackIndex", m_trackIndex}, {"startFrame", m_startFrame}};
    if (m_duration) j["duration"] = *m_duration;
    return j;
}

std::string CreatePrecompInstanceCommand::getDescription() const {
    return "Add precomp on track " + std::to_string(m_trackIndex);
}

CommandPtr CreatePrecompInstanceCommand::fromJson(const json& j) {
    std::optional<FrameNumber> duration;
    if (j.contains("duration")) duration = j.at("duration").get<FrameNumber>();
    return std::make_unique<CreatePrecompInstanceCommand>(
        j.value("definition", ""), j.value("trackIndex", 0),
        j.value("startFrame", FrameNumber{0}), duration);
}

// ---------------------------------------------------------------------------

SetPrecompInstanceCommand::SetPrecompInstanceCommand(int trackIndex, int layerIndex, json changes)
    : m_trackIndex(trackIndex), m_layerIndex(layerIndex),
      m_changes(std::make_shared<json>(std::move(changes))) {}

bool SetPrecompInstanceCommand::execute(Engine& engine) {
    auto& registry = engine.getRegistry();
    const entt::entity e = layerAt(engine, m_trackIndex, m_layerIndex);
    auto* pre = registry.valid(e) ? registry.try_get<PrecompInstance>(e) : nullptr;
    if (!pre) {
        std::cerr << "[SetPrecompInstance] no precomp at track " << m_trackIndex << ", layer "
                  << m_layerIndex << std::endl;
        return false;
    }
    const double speed      = m_changes->value("speed", pre->speed);
    const FrameNumber start = m_changes->value("innerStartFrame", pre->innerStartFrame);
    const FrameNumber lead  = m_changes->value("leadFrames", pre->leadFrames);
    const auto mode = modeFrom(m_changes->value("playbackMode", modeName(pre->playbackMode)));
    if (!std::isfinite(speed) || speed < 0.01 || speed > 100.0 || start < 0 || lead < 0 ||
        !mode) {
        std::cerr << "[SetPrecompInstance] speed, innerStartFrame, leadFrames or playbackMode out of range"
                  << std::endl;
        return false;
    }
    const auto before = EntityEdit::capture(registry, e);
    pre->speed           = speed;
    pre->innerStartFrame = start;
    pre->leadFrames      = lead;
    pre->playbackMode    = *mode;
    m_edit.add(before, EntityEdit::capture(registry, e));
    m_layerPin = e;
    return true;
}

bool SetPrecompInstanceCommand::undo(Engine& engine) {
    return m_edit.apply(engine.getRegistry(), m_layerPin, EntityEdit::Side::Before);
}

bool SetPrecompInstanceCommand::redo(Engine& engine) {
    return m_edit.apply(engine.getRegistry(), m_layerPin, EntityEdit::Side::After);
}

json SetPrecompInstanceCommand::toJson() const {
    json j = *m_changes;
    j["type"]       = "SetPrecompInstance";
    j["trackIndex"] = m_trackIndex;
    j["layerIndex"] = m_layerIndex;
    return j;
}

CommandPtr SetPrecompInstanceCommand::fromJson(const json& j) {
    json changes = json::object();
    for (const char* key : {"speed", "innerStartFrame", "leadFrames", "playbackMode"}) {
        if (j.contains(key)) changes[key] = j.at(key);
    }
    return std::make_unique<SetPrecompInstanceCommand>(j.value("trackIndex", 0),
                                                       j.value("layerIndex", 0),
                                                       std::move(changes));
}

// ---------------------------------------------------------------------------

bool OpenPrecompTabCommand::execute(Engine& engine) {
    if (m_preview) engine.setPrecompPreviewOpen(*m_preview);
    if (m_definition.empty()) {
        engine.openPrecompTab({});
        return true;
    }
    const auto* def = find(engine, m_definition, "OpenPrecompTab");
    if (def) engine.openPrecompTab(def->id);
    return def != nullptr;
}

json OpenPrecompTabCommand::toJson() const {
    json j = {{"type", "OpenPrecompTab"}, {"definition", m_definition}};
    if (m_preview) j["preview"] = *m_preview;
    return j;
}

CommandPtr OpenPrecompTabCommand::fromJson(const json& j) {
    std::optional<bool> preview;
    if (j.contains("preview")) preview = j.at("preview").get<bool>();
    return std::make_unique<OpenPrecompTabCommand>(j.value("definition", ""), preview);
}

bool AssertPrecompTabsCommand::execute(Engine& engine) {
    const auto* def = engine.getPrecompLibrary()->find(engine.openPrecomp());
    const std::string open = def ? def->name : "";
    const std::size_t count = engine.precompTabs().size();
    const bool ok = open == m_open && count == m_count;
    (ok ? std::cout : std::cerr) << "[AssertPrecompTabs] " << (ok ? "OK" : "FAIL") << ": open '"
                                 << open << "', " << count << " tab(s)" << std::endl;
    return ok;
}

json AssertPrecompTabsCommand::toJson() const {
    return {{"type", "AssertPrecompTabs"}, {"open", m_open}, {"count", m_count}};
}

CommandPtr AssertPrecompTabsCommand::fromJson(const json& j) {
    return std::make_unique<AssertPrecompTabsCommand>(j.value("open", ""),
                                                      j.value("count", std::size_t{0}));
}

bool AssertPrecompDefinitionCountCommand::execute(Engine& engine) {
    const auto* library = engine.getPrecompLibrary();
    const std::size_t actual = library ? library->count() : 0;
    const bool ok = actual == m_count;
    (ok ? std::cout : std::cerr) << "[AssertPrecompDefinitionCount] " << (ok ? "OK" : "FAIL")
                                 << ": expected " << m_count << ", got " << actual << std::endl;
    return ok;
}

json AssertPrecompDefinitionCountCommand::toJson() const {
    return {{"type", "AssertPrecompDefinitionCount"}, {"count", m_count}};
}

CommandPtr AssertPrecompDefinitionCountCommand::fromJson(const json& j) {
    return std::make_unique<AssertPrecompDefinitionCountCommand>(j.value("count", std::size_t{0}));
}

AssertPrecompInstanceCommand::AssertPrecompInstanceCommand(json expected)
    : m_expected(std::make_shared<json>(std::move(expected))) {}

bool AssertPrecompInstanceCommand::execute(Engine& engine) {
    auto& registry = engine.getRegistry();
    const json& want = *m_expected;
    const entt::entity e = layerAt(engine, want.value("trackIndex", 0), want.value("layerIndex", 0));
    const auto* pre = registry.valid(e) ? registry.try_get<PrecompInstance>(e) : nullptr;
    if (!pre) {
        std::cerr << "[AssertPrecompInstance] FAIL: no precomp there: " << want.dump() << std::endl;
        return false;
    }
    json got;
    std::size_t shadows = 0;
    for (auto [s, shadow] : registry.view<PrecompShadow>(entt::exclude<PreviewDouble>).each()) shadows += shadow.instance == e;
    got["shadows"]         = shadows;
    got["resolved"]        = pre->definitionDuration > 0;
    got["innerStartFrame"] = pre->innerStartFrame;
    got["leadFrames"]      = pre->leadFrames;
    got["speed"]           = pre->speed;
    got["playbackMode"]    = modeName(pre->playbackMode);
    const Timeline& timeline = *engine.getTimeline();
    const FrameNumber at = want.value("atFrame", timeline.getCurrentFrame());
    const auto params = precompParams(registry, timeline, e);
    const auto shown  = params ? mapOuterToInnerFrame(*params, at, timeline.getFrameRate())
                               : PrecompFrameResult{};
    got["innerFrame"] = shown.active ? shown.innerFrame : FrameNumber{-1};

    bool ok = true;
    for (const auto& [key, value] : got.items()) {
        if (want.contains(key) && want.at(key) != value) ok = false;
    }
    (ok ? std::cout : std::cerr) << "[AssertPrecompInstance] " << (ok ? "OK" : "FAIL")
                                 << ": expected " << want.dump() << ", got " << got.dump()
                                 << std::endl;
    return ok;
}

json AssertPrecompInstanceCommand::toJson() const {
    json j = *m_expected;
    j["type"] = "AssertPrecompInstance";
    return j;
}

CommandPtr AssertPrecompInstanceCommand::fromJson(const json& j) {
    json expected = j;
    expected.erase("type");
    return std::make_unique<AssertPrecompInstanceCommand>(std::move(expected));
}

} // namespace entity
