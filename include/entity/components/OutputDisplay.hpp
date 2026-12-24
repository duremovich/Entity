#pragma once

#include "../core/Types.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <entt/entt.hpp>
#include <glm/glm.hpp>

namespace entity {

/**
 * Calibration overlay state for a projector being calibrated to this output.
 * The crosshair pattern + optional precision checkerboard is drawn directly
 * on top of the projector content on the show thread. Editor thread mutates
 * these fields when the user interacts with ProjectorCalibrationWindow; the
 * snapshot baker copies them into bus::OutputSnapshot.
 *
 * Runtime state only — not persisted to project files.
 */
struct CalibrationOverlay {
    bool                       enabled{false};
    int32_t                    numPoints{0};
    std::array<glm::vec2, 16>  points{};
    int32_t                    activeIndex{-1};
    bool                       precisionCursor{false};
};

/**
 * Type of output display.
 */
enum class OutputType {
    Physical,    // Physical display (monitor, projector)
    Preview,     // Preview window within the application
    NDI,         // NDI network output
    Virtual      // Virtual output for testing/visualization
};

/**
 * Input source region definition.
 * Defines which region of the composited raster feeds this output.
 */
struct InputRegion {
    // Region in normalized coordinates (0-1)
    float x{0.0f};       // Left edge
    float y{0.0f};       // Top edge
    float width{1.0f};   // Width (1.0 = full width)
    float height{1.0f};  // Height (1.0 = full height)

    // Pixel coordinates (computed from normalized coords and raster size)
    int32_t pixelX{0};
    int32_t pixelY{0};
    int32_t pixelWidth{1920};
    int32_t pixelHeight{1080};

    bool operator==(const InputRegion&) const = default;

    /**
     * Update pixel coordinates from normalized coords and raster size.
     */
    void updatePixelCoords(int32_t rasterWidth, int32_t rasterHeight) {
        pixelX = static_cast<int32_t>(x * rasterWidth);
        pixelY = static_cast<int32_t>(y * rasterHeight);
        pixelWidth = static_cast<int32_t>(width * rasterWidth);
        pixelHeight = static_cast<int32_t>(height * rasterHeight);
    }

    /**
     * Set region from pixel coordinates.
     */
    void setFromPixels(int32_t px, int32_t py, int32_t pw, int32_t ph,
                       int32_t rasterWidth, int32_t rasterHeight) {
        pixelX = px;
        pixelY = py;
        pixelWidth = pw;
        pixelHeight = ph;
        x = static_cast<float>(px) / rasterWidth;
        y = static_cast<float>(py) / rasterHeight;
        width = static_cast<float>(pw) / rasterWidth;
        height = static_cast<float>(ph) / rasterHeight;
    }

    /**
     * Reset to full raster.
     */
    void reset() {
        x = 0.0f;
        y = 0.0f;
        width = 1.0f;
        height = 1.0f;
    }

    /**
     * Check if this is the full raster (no cropping).
     */
    bool isFullRaster() const {
        return x == 0.0f && y == 0.0f && width == 1.0f && height == 1.0f;
    }
};

/**
 * OutputDisplay component for projection mapping outputs.
 *
 * Represents a physical display (projector, LED wall, monitor) or
 * virtual output (preview, NDI) that receives mapped content.
 *
 * Each output has:
 * - Input region: Which part of the composited raster to use
 * - Output target: Physical display index or virtual output type
 * - Resolution: Native resolution of the output device
 */
struct OutputDisplay {
    // Display identification
    std::string name{"Output 1"};
    uint32_t outputIndex{0};
    OutputType type{OutputType::Physical};

    // Input source region (which part of raster feeds this output)
    InputRegion inputRegion;

    // Output resolution
    int32_t width{1920};
    int32_t height{1080};
    float refreshRate{60.0f};

    // Physical display info (for OutputType::Physical)
    int32_t physicalDisplayIndex{0};   // Index from display enumeration
    std::string deviceName;             // System device name (e.g., "\\\\.\\DISPLAY1")
    std::string displayName;            // Friendly name (e.g., "DELL U2718Q")

    // NDI output info (for OutputType::NDI)
    std::string ndiSourceName{"Entity Output"};

    // State
    bool enabled{true};

    // Window position (for windowed mode or preview)
    int32_t windowX{100};
    int32_t windowY{100};
    int32_t windowWidth{1280};
    int32_t windowHeight{720};

    // Color/gamma per output (for display calibration)
    // Pipeline ordering after Phase C.12: brightness → OCIO display+view ODT → gamma trim.
    float brightness{1.0f};
    float gamma{1.0f};

    // OCIO display + view used by mapping_surface_ps as the per-output ODT.
    // Empty = fall back to the active config's default display/view at draw time.
    std::string ocioDisplay;
    std::string ocioView;

    // Renderer slot for the physical output window/swap chain.
    // UINT32_MAX = not created yet (disabled, no display assigned, or virtual).
    // Populated by OutputManager when the output is enabled with a display assigned.
    uint32_t outputWindowSlot{UINT32_MAX};

    // Which Screen's compose target feeds this output. entt::null = use the
    // first visible Screen found in the registry (sane default when there's
    // only one). Explicit routing comes later — Phase C #1 is single-raster.
    entt::entity sourceScreen{entt::null};

    // When set, this output is driven by a Projector: the projector's target
    // screen content is rendered fullscreen to this output. Takes priority over
    // sourceScreen. entt::null = not projector-driven.
    entt::entity sourceProjector{entt::null};

    // Calibration crosshair overlay state. enabled = false means no overlay.
    // Set by ProjectorCalibrationWindow when routing to this output; the show
    // thread reads this through the OutputSnapshot and draws the overlay
    // directly onto the projector output RTV.
    CalibrationOverlay calibrationOverlay{};

    // The user's own routing, held while ProjectorCalibrationWindow has
    // temporarily routed this output to the projector being calibrated
    // (sourceProjector/sourceScreen then hold the temporary values).
    // active=false: no temporary route; sourceScreen/sourceProjector are
    // the user's routing. The window restores these on unroute, and
    // ProjectSerializer saves them instead of the temporary route, so a
    // save made mid-calibration writes the real routing. Runtime only.
    struct CalibrationRouteBackup {
        bool         active{false};
        entt::entity sourceScreen{entt::null};
        entt::entity sourceProjector{entt::null};
    };
    CalibrationRouteBackup calibrationRouteBackup{};

    /**
     * Get the aspect ratio of the output.
     */
    float getAspectRatio() const {
        return height > 0 ? static_cast<float>(width) / height : 1.0f;
    }

    /**
     * Check if output is a physical display.
     */
    bool isPhysical() const {
        return type == OutputType::Physical;
    }

    /**
     * Check if output is a virtual/preview output.
     */
    bool isVirtual() const {
        return type == OutputType::Preview || type == OutputType::Virtual;
    }

    /**
     * Get type as string for display.
     */
    const char* getTypeString() const {
        switch (type) {
            case OutputType::Physical: return "Physical";
            case OutputType::Preview:  return "Preview";
            case OutputType::NDI:      return "NDI";
            case OutputType::Virtual:  return "Virtual";
            default: return "Unknown";
        }
    }
};

// Temporary calibration routing (ProjectorCalibrationWindow). Free helpers
// so every route/unroute path shares one implementation and the rules are
// unit-testable without the window.
//
// beginCalibrationRoute: remember the output's own routing (screen AND
// projector) unless a backup is already active, then drive the output from
// `projector`.
inline void beginCalibrationRoute(OutputDisplay& od, entt::entity projector) {
    if (!od.calibrationRouteBackup.active) {
        od.calibrationRouteBackup.active          = true;
        od.calibrationRouteBackup.sourceScreen    = od.sourceScreen;
        od.calibrationRouteBackup.sourceProjector = od.sourceProjector;
    }
    od.sourceProjector = projector;
    od.sourceScreen    = entt::null;
}

// endCalibrationRoute: put back exactly what beginCalibrationRoute saved and
// turn the overlay off. With no active backup (the user re-picked the
// source while calibrating) the current routing is the user's and stays.
inline void endCalibrationRoute(OutputDisplay& od) {
    if (od.calibrationRouteBackup.active) {
        od.sourceScreen    = od.calibrationRouteBackup.sourceScreen;
        od.sourceProjector = od.calibrationRouteBackup.sourceProjector;
        od.calibrationRouteBackup = {};
    }
    od.calibrationOverlay.enabled   = false;
    od.calibrationOverlay.numPoints = 0;
}

// The routing the user configured, ignoring any temporary calibration
// route — what a save must write.
inline entt::entity userSourceScreen(const OutputDisplay& od) {
    return od.calibrationRouteBackup.active ? od.calibrationRouteBackup.sourceScreen
                                            : od.sourceScreen;
}
inline entt::entity userSourceProjector(const OutputDisplay& od) {
    return od.calibrationRouteBackup.active ? od.calibrationRouteBackup.sourceProjector
                                            : od.sourceProjector;
}

} // namespace entity
