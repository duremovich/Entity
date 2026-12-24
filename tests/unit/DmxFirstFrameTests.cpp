// SPDX-License-Identifier: Apache-2.0
// What the first DMX frame of a universe does: the console may have been on for
// hours, so a button that is down in it was not pressed now.

#include "../../plugins/dmx-artnet/CommandEmitter.hpp"
#include "../../plugins/dmx-artnet/UniverseTable.hpp"

#include "entity/plugin/PluginContext.hpp"

#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace entity::dmx;

namespace {

struct FakeContext : entity::plugin::IPluginContext {
    std::vector<std::string> sent;

    int  apiVersion() const noexcept override { return 0; }
    entity::bus::IMessageTransport* bus() noexcept override { return nullptr; }
    void log(entity::plugin::LogLevel, std::string_view) noexcept override {}
    std::string_view pluginName() const noexcept override { return "fake"; }
    bool enqueueCommand(std::string_view type, std::string_view) noexcept override {
        sent.emplace_back(type);
        return true;
    }
    void registerShutdownHook(entity::plugin::PluginShutdownFn) noexcept override {}
    bool getBoolSetting(std::string_view, bool d) const noexcept override { return d; }
    int  getIntSetting(std::string_view, int d) const noexcept override { return d; }
    std::string getStringSetting(std::string_view, std::string_view d) const noexcept override {
        return std::string(d);
    }
    entity::plugin::TransportSnapshot getTransportSnapshot() const noexcept override { return {}; }
    std::size_t drainSignalEmits(entity::plugin::SignalEmitPod*, std::size_t) noexcept override {
        return 0;
    }
    bool setRemoteParam(std::string_view, std::string_view, double) noexcept override { return false; }
    bool setRemoteParamString(std::string_view, std::string_view, std::string_view) noexcept override {
        return false;
    }
};

}  // namespace

TEST(DmxFirstFrame, SetsFadersButPressesNothing) {
    std::vector<Mapping> mappings(4);
    const TriggerKind kinds[] = {TriggerKind::ThresholdEdge, TriggerKind::CueNumberSlot,
                                 TriggerKind::ContiguousCueBlock, TriggerKind::Continuous};
    const char* types[] = {"Edge", "Slot", "Block", "Fader"};
    for (std::uint16_t i = 0; i < 4; ++i) {
        mappings[i].universe     = 1;
        mappings[i].startChannel = static_cast<std::uint16_t>(i + 1);
        mappings[i].channelCount = 1;
        mappings[i].kind         = kinds[i];
        mappings[i].commandType  = types[i];
    }
    FakeContext   ctx;
    UniverseTable table;
    table.setChangeCallback([&](std::uint16_t u, const std::uint8_t* before, const std::uint8_t* after) {
        emitMappingFires(&ctx, mappings, u, before, after, "test");
    });
    const auto now = std::chrono::steady_clock::now();
    const std::uint8_t down[4] = {255, 255, 255, 255}, up[4] = {0, 0, 0, 255};

    ASSERT_TRUE(table.apply(1, down, 4, SourceTag::Sacn, 100, now));
    EXPECT_EQ(ctx.sent, std::vector<std::string>{"Fader"});

    ctx.sent.clear();
    table.apply(1, up, 4, SourceTag::Sacn, 100, now);
    EXPECT_TRUE(ctx.sent.empty());
    table.apply(1, down, 4, SourceTag::Sacn, 100, now);
    EXPECT_EQ(ctx.sent, (std::vector<std::string>{"Edge", "Slot", "Block"})) << "now they are pressed";
}
