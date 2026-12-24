// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Dylan Uremovich
#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

#include "../../plugins/dmx-artnet/SacnParser.hpp"
#include "../../plugins/dmx-artnet/UniverseTable.hpp"

using namespace entity::dmx;
using namespace std::chrono_literals;

namespace {
std::vector<std::uint8_t> sacnPacket() {
    std::vector<std::uint8_t> p(126 + 3, 0);
    p[1] = 0x10;
    const char id[] = "ASC-E1.17";
    std::copy(id, id + 9, p.begin() + 4);
    p[21]  = 4;    // E1.31 data
    p[43]  = 2;    // DMP
    p[108] = 120;  // priority
    p[114] = 7;    // universe
    p[117] = 2;    // set property
    p[124] = 4;    // start code + 3 channels
    p[126] = 11;
    p[128] = 33;
    return p;
}
}  // namespace

TEST(Sacn, ReadsLevels) {
    const auto p = sacnPacket();
    SacnDmx    out{};
    ASSERT_TRUE(parseSacnPacket(p.data(), p.size(), out));
    EXPECT_EQ(out.universe, 7);
    EXPECT_EQ(out.priority, 120);
    ASSERT_EQ(out.channelCount, 3);
    EXPECT_EQ(out.channels[2], 33);
}

TEST(Sacn, OnlyLevelsForTheStage) {
    SacnDmx out{};
    for (const auto& [at, value] : {std::pair{125, 0xDD}, {112, 0x80}, {112, 0x40}}) {
        auto p = sacnPacket();
        p[at]  = static_cast<std::uint8_t>(value);
        EXPECT_FALSE(parseSacnPacket(p.data(), p.size(), out)) << at << " " << value;
    }
    const auto p = sacnPacket();
    for (std::size_t n = 0; n < p.size(); ++n) {
        EXPECT_FALSE(parseSacnPacket(p.data(), n, out)) << n << " bytes";
    }
}

TEST(UniverseTable, LowerPriorityTakesOverWhenTheHigherIsGone) {
    UniverseTable      table;
    const std::uint8_t levels[] = {1};
    const auto         start    = std::chrono::steady_clock::now();
    EXPECT_TRUE(table.apply(1, levels, 1, SourceTag::Sacn, 150, start));
    EXPECT_FALSE(table.apply(1, levels, 1, SourceTag::Sacn, 100, start + 1s));
    EXPECT_TRUE(table.apply(1, levels, 1, SourceTag::Sacn, 100, start + 3s));
    EXPECT_TRUE(table.apply(1, levels, 1, SourceTag::Sacn, 150, start + 4s));  // back at once
}
