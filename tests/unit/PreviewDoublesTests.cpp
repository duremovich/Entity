// The preview of a hold: a second decoder and texture for clips that changed.
#include "entity/director/PreviewDoubles.hpp"

#include "entity/components/AudioSource.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/HeldMedia.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/media/Decoder.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

using namespace entity;

namespace {

struct FakeDecoder : Decoder {
    std::string path;
    Result open(const std::string& filepath) override { path = filepath; return Result::Success; }
    void close() override {}
    Result decodeFrame(FrameNumber, DecodedFrame&) override { return Result::Success; }
    Result seek(FrameNumber) override { return Result::Success; }
    MediaType getMediaType() const override { return MediaType::PNGSequence; }
    uint32_t getWidth() const override { return 64; }
    uint32_t getHeight() const override { return 64; }
    double getFrameRate() const override { return 30.0; }
    FrameNumber getDuration() const override { return 100; }
    bool hasAlpha() const override { return false; }
    bool isOpen() const override { return !path.empty(); }
    const std::string& getFilePath() const override { return path; }
};

struct Rig {
    entt::registry            document;
    std::vector<entt::entity> asked;
    PreviewDoubles            doubles{document, [this](entt::entity e) { asked.push_back(e); }};

    entt::entity clip(const std::string& file) {
        const entt::entity e = document.create();
        auto& c    = document.emplace<Clip>(e);
        c.filepath = file;
        c.loaded   = true;
        c.duration = 100;
        open(e, file);
        return e;
    }
    void open(entt::entity e, const std::string& file) {
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->open(file);
        document.emplace_or_replace<ClipDecodeState>(e).decoder = std::move(decoder);
    }
    std::string path(entt::entity e) { return document.get<HeldMedia>(e).path; }
};

const std::string kA = "a.mov";
const std::string kB = "b.mov";

} // namespace

TEST(PreviewDoubles, PlaysWhatTheClipPlays) {
    Rig r;
    const auto e = r.clip(kA);
    r.document.emplace<AudioSource>(e);
    r.document.get<Clip>(e).mediaStartFrame = 7;
    r.doubles.update({e});
    const auto d = r.doubles.of(e);
    ASSERT_TRUE(d != entt::null);
    EXPECT_NE(d, e);
    EXPECT_EQ(r.document.get<Clip>(d).mediaStartFrame, 7);
    EXPECT_EQ(r.path(d), r.document.get<ClipDecodeState>(e).decoder->getFilePath());
    EXPECT_TRUE((r.document.all_of<FrameBuffer, VideoTexture>(d)));
    EXPECT_FALSE(r.document.all_of<AudioSource>(d));  // silent
    EXPECT_EQ(r.asked, std::vector{d});

    r.document.get<Clip>(e).mediaStartFrame = 9;
    r.doubles.update({e});
    EXPECT_EQ(r.doubles.of(e), d);
    EXPECT_EQ(r.document.get<Clip>(d).mediaStartFrame, 9);
    EXPECT_EQ(r.asked.size(), 1u);  // a trim keeps the decoder and the texture

    r.open(e, kB);
    r.doubles.update({e});
    EXPECT_FALSE(r.document.valid(d));  // another file doesn't
    ASSERT_TRUE(r.doubles.of(e) != entt::null);
    EXPECT_EQ(r.path(r.doubles.of(e)), kB);
    EXPECT_EQ(r.asked.size(), 2u);
}

TEST(PreviewDoubles, StayForAWhileWhenNotNeeded) {
    Rig r;
    const auto e = r.clip(kA);
    r.doubles.update({e});
    const auto d = r.doubles.of(e);
    for (int i = 0; i < PreviewDoubles::kKeepUpdates; ++i) r.doubles.update({});
    EXPECT_EQ(r.doubles.of(e), d);
    r.doubles.update({});
    EXPECT_FALSE(r.document.valid(d));
}

TEST(PreviewDoubles, AreFew) {
    Rig r;
    std::vector<entt::entity> clips;
    for (int i = 0; i < 10; ++i) clips.push_back(r.clip(kA));
    r.doubles.update(clips);
    for (std::size_t i = 0; i < clips.size(); ++i) {
        EXPECT_EQ(r.doubles.of(clips[i]) != entt::null, i < PreviewDoubles::kMost) << i;
    }
    for (int round = 0; round < 3; ++round) {
        for (const auto e : clips) {
            r.doubles.update({e});
            EXPECT_TRUE(r.doubles.of(e) != entt::null);
            EXPECT_LE(r.document.view<PreviewDouble>().size(), PreviewDoubles::kMost);
        }
    }
    r.document.destroy(clips.back());
    r.doubles.update({clips.front()});
    EXPECT_TRUE(r.doubles.of(clips.back()) == entt::null);
}

TEST(PreviewDoubles, SkipsAClipWithoutAFileAndLeavesNothingBehind) {
    Rig r;
    const auto e    = r.clip(kA);
    const auto gone = r.clip(kA);
    r.document.remove<ClipDecodeState>(gone);
    r.doubles.update({gone, e});
    EXPECT_TRUE(r.doubles.of(gone) == entt::null);
    EXPECT_TRUE(r.doubles.of(e) != entt::null);
    r.doubles.clear();
    EXPECT_TRUE(r.document.view<PreviewDouble>().empty());
    EXPECT_TRUE(r.document.view<HeldMedia>().empty());
    EXPECT_TRUE(r.doubles.of(e) == entt::null);
}

TEST(PreviewDoubles, ATakeMakesMoreAndGivesThemSound) {
    Rig r;
    std::vector<entt::entity> clips;
    for (int i = 0; i < 10; ++i) {
        clips.push_back(r.clip(kA));
        r.document.emplace<AudioSource>(clips.back()).gain = 0.5f;
    }
    r.doubles.update(clips);
    ASSERT_EQ(r.doubles.all().size(), PreviewDoubles::kMost);
    EXPECT_FALSE(r.document.all_of<AudioSource>(r.doubles.of(clips[0])));
    const entt::entity first = r.doubles.of(clips[0]);

    r.doubles.update(clips, /*forTake=*/true);
    ASSERT_EQ(r.doubles.all().size(), PreviewDoubles::kMostAtTake);
    EXPECT_EQ(r.doubles.of(clips[0]), first) << "it has its picture already";
    for (const auto& d : r.doubles.all()) {
        ASSERT_TRUE(r.document.all_of<AudioSource>(d.entity));
        EXPECT_FLOAT_EQ(r.document.get<AudioSource>(d.entity).gain, 0.5f);
    }
}
