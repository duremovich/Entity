#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception

// Commands for precomps (ADR-0029). "precomp" is a definition's id or name.
//
// To edit inside a precomp, add "precomp" to an ordinary layer command:
//   { "type": "ImportVideo", "precomp": "Lower third", "filepath": "...", ... }
// See CommandDispatcher::worksInPrecomp for the ones that take it.

#include "entity/command/Commands.hpp"
#include "entity/command/EntityEdit.hpp"
#include "entity/precomp/PrecompLibrary.hpp"

#include <memory>
#include <optional>
#include <string>

namespace entity {

/** What the user sets on a definition. */
struct PrecompSettings {
    std::string   name{"Precomp"};
    std::uint32_t width{1920};
    std::uint32_t height{1080};
    double        frameRate{30.0};
    FrameNumber   durationFrames{300};

    bool operator==(const PrecompSettings&) const = default;
    bool valid() const;
    static PrecompSettings of(const PrecompDefinition& def);
};

/** { "type": "CreatePrecompDefinition", "name": "Lower third", "width": 1920,
 *    "height": 1080, "frameRate": 30, "durationFrames": 300 } */
class CreatePrecompDefinitionCommand : public UndoableCommand {
public:
    explicit CreatePrecompDefinitionCommand(PrecompSettings s) : m_settings(std::move(s)) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "CreatePrecompDefinition"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    PrecompSettings m_settings;
    std::string     m_id;
    std::unique_ptr<PrecompDefinition> m_removed;  // while undone
};

/** { "type": "DeletePrecompDefinition", "definition": "Lower third" }. Refused while used. */
class DeletePrecompDefinitionCommand : public UndoableCommand {
public:
    explicit DeletePrecompDefinitionCommand(std::string definition)
        : m_definition(std::move(definition)) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "DeletePrecompDefinition"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_definition;
    std::unique_ptr<PrecompDefinition> m_removed;
};

/** { "type": "SetPrecompDefinition", "definition": "Lower third", "name", "width", "height",
 *    "frameRate", "durationFrames" }; what is left out stays. */
class SetPrecompDefinitionCommand : public UndoableCommand {
public:
    SetPrecompDefinitionCommand(std::string definition, nlohmann::json changes);
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetPrecompDefinition"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string     m_definition;
    std::shared_ptr<const nlohmann::json> m_changes;  // json is only declared in some headers
    PrecompSettings m_before;
};

/** { "type": "CreatePrecompInstance", "definition": "Lower third", "trackIndex": 0,
 *    "startFrame": 0, "duration": 300 }. Without a duration: once through the precomp. */
class CreatePrecompInstanceCommand : public CreateLayersCommand {
public:
    CreatePrecompInstanceCommand(std::string definition, int trackIndex, FrameNumber startFrame,
                                 std::optional<FrameNumber> duration = std::nullopt)
        : m_definition(std::move(definition)), m_trackIndex(trackIndex),
          m_startFrame(startFrame), m_duration(duration) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreatePrecompInstance"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_definition;
    int         m_trackIndex;
    FrameNumber m_startFrame;
    std::optional<FrameNumber> m_duration;
};

/** { "type": "SetPrecompInstance", "trackIndex": 0, "layerIndex": 0, "speed": 2.0,
 *    "innerStartFrame": 10, "playbackMode": "Loop" }; what is left out stays. */
class SetPrecompInstanceCommand : public UndoableCommand {
public:
    SetPrecompInstanceCommand(int trackIndex, int layerIndex, nlohmann::json changes);
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "SetPrecompInstance"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_layerIndex;
    std::shared_ptr<const nlohmann::json> m_changes;
    EntityEdit m_edit;
};

/** { "type": "OpenPrecompTab", "definition": "Lower third" }. Without one: the main timeline.
 *  "preview": true opens the preview window with it, false closes it. */
class OpenPrecompTabCommand : public Command {
public:
    explicit OpenPrecompTabCommand(std::string definition, std::optional<bool> preview = {})
        : m_definition(std::move(definition)), m_preview(preview) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "OpenPrecompTab"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string         m_definition;
    std::optional<bool> m_preview;  // open or close the preview window
};

/** JSON: { "type": "AssertPrecompTabs", "open": "P", "count": 1 }. `open` is empty for the main timeline. */
class AssertPrecompTabsCommand : public Command {
public:
    AssertPrecompTabsCommand(std::string open, std::size_t count)
        : m_open(std::move(open)), m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertPrecompTabs"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_open;
    std::size_t m_count;
};

/** { "type": "AssertPrecompDefinitionCount", "count": 1 } */
class AssertPrecompDefinitionCountCommand : public Command {
public:
    explicit AssertPrecompDefinitionCountCommand(std::size_t count) : m_count(count) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertPrecompDefinitionCount"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::size_t m_count;
};

/**
 * What an instance shows. Every key but the address is optional:
 * { "type": "AssertPrecompInstance", "trackIndex": 0, "layerIndex": 0,
 *   "shadows": 2,                  // copies of the precomp's layers
 *   "resolved": true,              // its definition exists
 *   "innerStartFrame": 0, "speed": 1.0, "playbackMode": "Loop",
 *   "atFrame": 45,                 // main timeline; default: the playhead
 *   "innerFrame": 15 }             // -1: not showing
 */
class AssertPrecompInstanceCommand : public Command {
public:
    explicit AssertPrecompInstanceCommand(nlohmann::json expected);
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertPrecompInstance"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::shared_ptr<const nlohmann::json> m_expected;
};

} // namespace entity
