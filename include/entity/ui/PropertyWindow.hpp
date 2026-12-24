#pragma once

#include "entity/command/EntityEdit.hpp"
#include "EditorWindow.hpp"
#include "../components/AnimatedProperties.hpp"
#include "../components/EffectParam.hpp"
#include "../core/Types.hpp"
#include <imgui.h>
#include <array>
#include <functional>
#include <optional>
#include <unordered_map>
#include <entt/entt.hpp>

namespace entity {

// Forward declarations
class Timeline;
class CommandDispatcher;
class Engine;
struct Clip;
struct EffectParameters;
namespace effects { class EffectKindRegistry; struct ParamSchema; }
namespace remote { class RemoteControlStore; }

/**
 * PropertyWindow - Displays and edits properties of the selected clip.
 *
 * Shows:
 * - Transform properties (position, rotation, scale)
 * - Opacity
 * - Clip info (duration, filepath)
 */
class PropertyWindow : public EditorWindow {
public:
    explicit PropertyWindow(Timeline* timeline);
    ~PropertyWindow() override = default;

    // Optional — when set, UI edits go through the dispatcher as
    // undoable commands. Without it, edits still mutate live state but
    // aren't recorded on the undo stack (fallback path for headless tests
    // that construct PropertyWindow without an Engine).
    void setCommandDispatcher(CommandDispatcher* dispatcher) { m_dispatcher = dispatcher; }

    // Optional — when set, the Effects section lists registered kinds in
    // the "Add Effect" menu (issue #54). Without it, the section degrades
    // to a read-only listing of effects already on the clip.
    void setEffectKindRegistry(const effects::EffectKindRegistry* reg) {
        m_effectKindRegistry = reg;
    }

    // Optional — when set, the "Remote Control" section shows live
    // engaged state + current values from the store (ADR-0028).
    void setRemoteControlStore(remote::RemoteControlStore* store) {
        m_remoteStore = store;
    }

    // Optional — when set, the clip Media combo lists the project's
    // media library. Without it, the combo hides itself.
    void setEngine(Engine* engine) { m_engine = engine; }

    void render() override;

    /** The timeline whose selection is shown: the main one, or an open precomp's. */
    void setTimeline(Timeline* timeline);
    /** Forget an unfinished edit: what it is about is being deleted. */
    void discardEdit();
    const char* getName() const override { return "Properties"; }

    ImGuiWindowFlags getWindowFlags() const override {
        return ImGuiWindowFlags_None;
    }

private:
    /**
     * Render transform property editors.
     */
    void renderTransformSection();

    /**
     * Render layer/opacity property editors.
     */
    void renderLayerSection();

    /**
     * Render playback mode settings.
     */
    void renderPlaybackSection();

    /**
     * Render clip info (read-only).
     */
    void renderClipInfo();

    /**
     * Live per-clip transport readout at the foot of Clip Info: mapped vs
     * presented media frame, decoder worker position, cache hit, and
     * section-break continuation state. Diagnostic — read-only.
     */
    void renderClipPlaybackReadout(entt::entity clipEntity, const Clip& clip);

    /**
     * Render timeline properties (when no clip selected).
     */
    void renderTimelineProperties();

    /**
     * Render screen properties (when a screen is selected).
     */
    void renderScreenProperties();

    /**
     * Render prop properties (when a prop is selected). Shape mirrors
     * renderScreenProperties() minus the resolution / type controls —
     * props don't render to a compose target.
     */
    void renderPropProperties();

    /**
     * Render projector properties (when a projector is selected).
     */
    void renderProjectorProperties();

    /**
     * Render cue properties (when a cue is selected via Timeline::setSelectedCueNumber).
     * Phase A — number, label, timestamp editable; each edit enqueues
     * EditCueCommand with setPreviousState capturing the pre-edit cue.
     */
    void renderCueProperties();

    /**
     * Render section break properties (when a break is selected via
     * Timeline::setSelectedSectionBreak). Color, frame, and fadeSeconds
     * are editable.
     */
    void renderSectionBreakProperties();

    /**
     * Render OA layer properties: target picker + keyframe editor.
     * Called when the selected entity has ObjectAnimationLayer but no Clip.
     */
    void renderOALayerProperties(entt::entity entity);

    /**
     * Render Generative layer properties: identity (name/color), target
     * screen picker, opacity, render-target size. Called when the selected
     * entity has GenerativeLayer but no Clip. Sub-kind (Muncher, future
     * particles, ...) is detected via composition — extra widgets get
     * folded in here per state component.
     */
    void renderGenerativeLayerProperties(entt::entity entity);

    /**
     * Render Signal Output Layer properties: identity (name/color), OSC
     * address, mode combo (Momentary/Continuous), arg list editor (type,
     * literal value, value-bound checkbox), continuous-only: value-source
     * combo + range-mapping scalars. Called when the selected entity has
     * SignalLayer but no Clip. Direct-mutation style (v1; undo/command
     * wrapping is a follow-on, mirrors Generative layer authoring).
     */
    void renderSignalLayerProperties(entt::entity entity);

    /**
     * Render the per-layer effects section (issue #54). Lists the current
     * EffectChain entries with parameter sliders + enable/remove. Shows an
     * "Add Effect" popup populated from the EffectKindRegistry.
     */
    void renderEffectsSection(entt::entity layerEntity);

    /**
     * Render per-clip audio controls (gain dB slider, mute toggle, solo toggle).
     * Only shown when the selected clip has an AudioSource component with
     * hasAudioStream == true.
     */
    void renderAudioSection(entt::entity clipEntity);

    /**
     * Render the "Remote Control" section for any content layer (clip or
     * generative). Shows Patch/Unpatch button, ID InputText -> RenameRemotePatch
     * on deactivate-after-edit, Armed checkbox, live Engaged toggle + value
     * readout (ADR-0028).
     */
    void renderRemoteControlSection(entt::entity layerEntity);

    /**
     * Render the Content Routing picker (dropdown + kind badge + Edit... link).
     * Shared between clip and generative layer property panels. Clip presentation
     * wins: Text("Content Routing") + tooltip. The idSuffix differentiates the
     * ImGui widget IDs between the two call sites (e.g. "contentRouting" vs
     * "gencontentrouting"). Clip-side also emits SetClipTargetScreenCommand for
     * the legacy alias; generative side does only the optimistic ref write.
     * @param entity    The layer entity whose ContentRoutingRef to read/write.
     * @param idSuffix  Appended to "##" for the Combo and SmallButton IDs.
     * @return true if the user changed the selection (ContentRoutingRef already
     *         written); caller handles any kind-specific post-change work.
     */
    bool renderContentRoutingPicker(entt::entity entity, const char* idSuffix);

    /**
     * Render keyframe controls for a property.
     * Shows stopwatch, prev/add/next keyframe buttons.
     * @param property The animatable property to control
     * @param propertyName Display name for the property
     * @param currentValue Current value of the property
     * @param onValueChanged Callback when value is changed via keyframe
     */
    void renderKeyframeControls(AnimatableProperty property, const char* propertyName,
                                float currentValue, std::function<void(float)> onValueChanged = nullptr);

    /**
     * Get the current frame relative to the clip start.
     * Returns -1 if playhead is outside the clip bounds.
     */
    int getCurrentClipFrame() const;

    /**
     * Get the current frame relative to an OA layer's startFrame.
     * Returns -1 if the playhead is outside [startFrame, startFrame+duration).
     */
    int getCurrentOAFrame(entt::entity oaEntity) const;

    /**
     * Render interactive keyframe controls for an OA layer property.
     * Shows stopwatch toggle, prev/add-at-current/next buttons. Uses
     * getCurrentOAFrame instead of getCurrentClipFrame.
     */
    void renderOAKeyframeControls(entt::entity oaEntity,
                                  AnimatableProperty property,
                                  const char* propertyName);

    /**
     * Render a full OA value row: stopwatch+nav buttons (via
     * renderOAKeyframeControls) followed by a DragFloat that reads the
     * track's evaluated value at the current layer-local frame and, on drag,
     * upserts a keyframe at that frame. Drag is disabled when the playhead
     * is outside the layer window (getCurrentOAFrame() returns -1).
     *
     * Unlike the Clip pattern (renderTransformSection), there is no static
     * value to update — OA layers have no own Transform; every value *is*
     * a keyframe. Dragging at a frame inside the layer auto-creates the
     * track + keyframe on first edit. ADR-0020.
     */
    void renderOAValueRow(entt::entity oaEntity,
                          AnimatableProperty property,
                          const char* label,
                          float dragStep,
                          float minVal, float maxVal,
                          const char* format);

    /**
     * Navigate to the previous keyframe for a property.
     */
    void goToPreviousKeyframe(AnimatableProperty property);

    /**
     * Navigate to the next keyframe for a property.
     */
    void goToNextKeyframe(AnimatableProperty property);

    /**
     * Toggle keyframe at current frame for a property.
     * If keyframe exists, removes it. Otherwise adds one with current value.
     */
    void toggleKeyframeAtCurrentFrame(AnimatableProperty property, float currentValue);

    /**
     * Update keyframe value when property is changed via UI.
     * If property has animation (keyframes), auto-adds/updates keyframe at current frame.
     * This enables After Effects-style workflow where changing an animated property
     * automatically creates/updates keyframes.
     * @param property The animatable property being changed
     * @param newValue The new value to set
     */
    void updateKeyframeOnValueChange(AnimatableProperty property, float newValue);

    /**
     * Render keyframe controls (stopwatch / prev / diamond / next) for a
     * single effect parameter on a specific effect entity. Hash-keyed
     * sibling of renderKeyframeControls — operates on
     * EffectAnimatedParameters (FNV-1a of schema.name) instead of the
     * AnimatableProperty enum on AnimatedProperties. Diamond / stopwatch
     * dispatch Upsert/Remove EffectKeyframeCommand.
     */
    void renderEffectKeyframeControls(entt::entity effectEntity,
                                      const effects::ParamSchema& schema,
                                      float currentValue);

    /**
     * Widget row for a non-Float effect parameter (Vec2 / Vec3 / Color /
     * Int / Bool / Enum). No stopwatch — only Float params have timeline
     * lanes in v1 (per-channel tracks are a future data-model change).
     * Drag widgets follow the optimistic-mutate + Activated/Deactivated
     * undo idiom; Checkbox / Combo commit instantly.
     */
    void renderNonFloatEffectParam(entt::entity effectEntity,
                                   const effects::ParamSchema& schema,
                                   std::size_t slot,
                                   EffectParameters& params);

private:
    Timeline* m_timeline{nullptr};  // Non-owning pointer to Timeline
    CommandDispatcher* m_dispatcher{nullptr};  // Non-owning, optional
    const effects::EffectKindRegistry* m_effectKindRegistry{nullptr};  // Non-owning, optional
    Engine* m_engine{nullptr};  // Non-owning, optional (for Media combo media-library access)
    remote::RemoteControlStore* m_remoteStore{nullptr};  // Non-owning, optional (ADR-0028)

    // Pre-edit snapshot captured on IsItemActivated. If the property was
    // keyframed at drag start AND the playhead is inside the clip,
    // updateKeyframeOnValueChange() rewrites the keyframe at that clip
    // frame during the drag. In that case the undoable unit is the
    // keyframe (restore-or-delete), not the scalar — restoring the scalar
    // alone does nothing because AnimationSystem will overwrite it from
    // the keyframe track on the next tick.
    struct PreEditState {
        float scalarValue{0.0f};
        bool wasKeyframed{false};            // emit UpsertKeyframe vs scalar command
        FrameNumber keyframeFrame{0};        // clip-local frame of the keyframe write
        std::optional<float> keyframeValue;  // nullopt = no keyframe existed there
    };
    // The edit in progress in a widget without a command of its own.
    entt::entity shownEntity() const;
    void         renderContents();
    void         commitEdit();
    void         enqueue(std::unique_ptr<class Command> command);
    void         renderPrecompSection(struct PrecompInstance& pre);
    bool         focusMoved() const;  // from one widget to another in this frame
    EntityEdit::State       m_frameBefore;  // during render(): what isn't accounted for yet
    Timecode                m_frameDurationBefore{0};
    entt::entity            m_edited{entt::null};
    EntityEdit              m_edit;
    std::optional<Timecode> m_durationBefore;
    unsigned int            m_editActiveId{0};  // ImGuiID
    int                     m_pinnedFrame{-1};  // clip frame when that widget took over

    PreEditState m_preEditOpacity;
    PreEditState m_preEditRotZ;

    // Pre-edit snapshot for the active OA value-row DragFloat. OA layers
    // have nine animatable channels (PositionX/Y/Z, RotationX/Y/Z, ScaleX/Y/Z)
    // but only one slider is active in ImGui at any moment, so a single
    // struct is enough. Captures which property + frame the drag opened on
    // so the IsItemDeactivatedAfterEdit branch can emit the right undo
    // command without re-deriving from current state (which has already
    // mutated by then).
    struct OAPreEditState {
        AnimatableProperty   property{AnimatableProperty::PositionX};
        FrameNumber          frame{0};
        std::optional<float> keyframeValue;  // nullopt = no keyframe existed before drag
        bool                 valid{false};
    };
    OAPreEditState m_preEditOA;

    // Simple scalar pre-edit captures for the In/Out point DragInts in
    // renderClipInfo. mediaStartFrame, mediaOutFrame, and duration aren't
    // animatable properties so the keyframe-aware PreEditState shape is
    // overkill.
    FrameNumber m_preEditMediaStartFrame{0};
    FrameNumber m_preEditMediaOutFrame{0};
    FrameNumber m_preEditLeadFrames{0};
    FrameNumber m_preEditDuration{0};

    // Pre-edit captures for Layer-only Timing DragInts (OA / Generative /
    // Signal). Used by SetLayerStartFrameCommand / SetLayerDurationCommand.
    FrameNumber m_preEditLayerStartFrame{0};
    FrameNumber m_preEditLayerDuration{0};

    // Pre-edit capture for the active Effect-parameter slider. Mirrors
    // PreEditState above — if the param is keyframed at drag-start, the
    // undoable unit is the keyframe (UpsertEffectKeyframeCommand) not
    // the scalar (SetEffectFloatParamCommand). Only one slider is
    // active in ImGui at a time, so a single struct is enough.
    struct EffectPreEditState {
        float                scalarValue{0.0f};
        ParamValue           paramValue{};             // full pre-edit value (non-Float widgets)
        bool                 wasKeyframed{false};      // dispatch Upsert vs scalar set
        FrameNumber          keyframeFrame{0};         // layer-local frame at drag start
        std::optional<float> keyframeValue;            // nullopt = no kf existed pre-edit
        std::string          paramName;                // schema.name (FNV-1a key)
        entt::entity         effectEntity{entt::null};
    };
    EffectPreEditState m_preEditEffect;
    std::array<std::uint32_t, 2> m_preEditRenderSize{};

    // Filter text for the Media combo dropdown. Cleared on dropdown open
    // (see IsWindowAppearing branch in renderPlaybackSection).
    char m_mediaFilterBuf[256]{0};

    // Pre-edit capture for the Solid layer color picker.
    std::array<float, 4> m_preEditSolidColor{1.0f, 1.0f, 1.0f, 1.0f};

    // Pre-edit captures for Text layer property DragFloat / InputTextMultiline.
    // Populated on IsItemActivated; consumed on IsItemDeactivatedAfterEdit.
    std::string m_preEditTextContent;
    float       m_preEditTextFontSize{0.0f};
    float       m_preEditTextColorR{0.0f};
    float       m_preEditTextColorG{0.0f};
    float       m_preEditTextColorB{0.0f};
    float       m_preEditTextColorA{0.0f};

    // Pre-edit capture for the audio gain slider. Populated on IsItemActivated;
    // used to emit SetAudioSourceGainCommand on IsItemDeactivatedAfterEdit.
    float m_preEditAudioGain{1.0f};
};

} // namespace entity
