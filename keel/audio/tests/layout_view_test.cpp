#include <keel/audio/buffer.hpp>
#include <keel/audio/format.hpp>
#include <keel/audio/interleaved.hpp>
#include <keel/audio/layout.hpp>
#include <keel/audio/view.hpp>
#include <keel/testing/test.hpp>

#include <cstdint>
#include <string_view>

using namespace keel::audio;
using keel::base::NonRealtime;

KEEL_TEST(channel_layouts_have_expected_counts_and_names) {
    KEEL_CHECK_EQ(ChannelLayout::mono().channelCount(), 1u);
    KEEL_CHECK_EQ(ChannelLayout::stereo().channelCount(), 2u);
    KEEL_CHECK_EQ(ChannelLayout::lcr().channelCount(), 3u);
    KEEL_CHECK_EQ(ChannelLayout::quad().channelCount(), 4u);
    KEEL_CHECK_EQ(ChannelLayout::surround51().channelCount(), 6u);
    KEEL_CHECK_EQ(ChannelLayout::surround71().channelCount(), 8u);
    KEEL_CHECK_EQ(ChannelLayout::surround714().channelCount(), 12u);
    KEEL_CHECK_EQ(ChannelLayout::ambisonic(1).channelCount(), 4u);
    KEEL_CHECK_EQ(ChannelLayout::ambisonic(3).channelCount(), 16u);
    KEEL_CHECK_EQ(ChannelLayout::discrete(6).channelCount(), 6u);
    KEEL_CHECK_EQ(std::string_view{ChannelLayout::stereo().name()}, std::string_view{"stereo"});
    KEEL_CHECK_EQ(std::string_view{ChannelLayout::surround51().name()}, std::string_view{"5.1"});
    KEEL_CHECK_EQ(std::string_view{ChannelLayout::surround714().name()}, std::string_view{"7.1.4"});
    KEEL_CHECK_EQ(std::string_view{ChannelLayout::ambisonic(2).name()}, std::string_view{"ambisonic-2"});
    KEEL_CHECK_EQ(std::string_view{ChannelLayout::discrete(6).name()}, std::string_view{"discrete-6"});
    KEEL_CHECK_EQ(std::string_view{speakerName(Speaker::Lfe)}, std::string_view{"Lfe"});
}

KEEL_TEST(channel_layout_speaker_indices_and_equality) {
    constexpr ChannelLayout layout = ChannelLayout::surround51();
    static_assert(layout.hasSpeaker(Speaker::Lfe));
    static_assert(layout.indexOf(Speaker::L) == 0);
    static_assert(layout.indexOf(Speaker::R) == 1);
    static_assert(layout.indexOf(Speaker::C) == 2);
    static_assert(layout.indexOf(Speaker::Lfe) == 3);
    static_assert(layout.indexOf(Speaker::Ls) == 4);
    static_assert(layout.indexOf(Speaker::Rs) == 5);
    static_assert(layout.indexOf(Speaker::Sl) == -1);
    KEEL_CHECK(ChannelLayout::stereo() == ChannelLayout::speakers(speakerBit(Speaker::L) | speakerBit(Speaker::R)));
    KEEL_CHECK(!(ChannelLayout::stereo() == ChannelLayout::discrete(2)));
    KEEL_CHECK(!ChannelLayout::discrete(2).hasSpeaker(Speaker::L));
    KEEL_CHECK(ChannelLayout::discrete(0).empty());
    KEEL_CHECK_EQ(bytesPerSample(SampleFormat::Int24), 3u);
    KEEL_CHECK(isFloatFormat(SampleFormat::Float64));
    KEEL_CHECK(!isFloatFormat(SampleFormat::Int16));
}

KEEL_TEST(buffer_allocates_aligned_padded_channels) {
    const NonRealtime nrt;
    Buffer<float> buffer(nrt, 3, 100);
    KEEL_REQUIRE(buffer.valid());
    KEEL_CHECK_EQ(buffer.numChannels(), 3u);
    KEEL_CHECK_EQ(buffer.capacity(), 100u);
    KEEL_CHECK_EQ(buffer.paddedCapacity(), 112u); // rounded up to 16 floats (64 bytes)
    View<float> view = buffer.view();
    KEEL_CHECK(view.isAligned(64));
    KEEL_CHECK_EQ(view.numChannels(), 3u);
    KEEL_CHECK_EQ(view.numFrames(), 100u);
    for (uint32_t c = 0; c < 3; ++c) {
        for (uint32_t f = 0; f < 100; ++f) {
            KEEL_CHECK_EQ(view.at(c, f), 0.0f); // zero-filled
        }
    }
    KEEL_CHECK(view.data(1) - view.data(0) == 112);
    KEEL_CHECK_EQ(buffer.view(40).numFrames(), 40u);
    KEEL_CHECK_EQ(buffer.view(400).numFrames(), 100u);
    view.at(2, 99) = 1.0f;
    buffer.clear();
    KEEL_CHECK_EQ(buffer.constView().at(2, 99), 0.0f);
    KEEL_CHECK(buffer.footprintBytes() >= 3u * 112u * sizeof(float));

    Buffer<double> doubles(nrt, 1, 5);
    KEEL_CHECK_EQ(doubles.paddedCapacity(), 8u); // 8 doubles per cache line
    Buffer<float> empty;
    KEEL_CHECK(!empty.valid());
    KEEL_CHECK(empty.view().empty());
    Buffer<float> moved = std::move(buffer);
    KEEL_CHECK(moved.valid());
    KEEL_CHECK(!buffer.valid()); // NOLINT(bugprone-use-after-move)
}

KEEL_TEST(view_slicing_and_channel_ranges_are_zero_copy) {
    const NonRealtime nrt;
    Buffer<float> buffer(nrt, 4, 32);
    View<float> view = buffer.view();
    for (uint32_t c = 0; c < 4; ++c) {
        for (uint32_t f = 0; f < 32; ++f) {
            view.at(c, f) = static_cast<float>(c * 100 + f);
        }
    }
    const View<float> tail = view.slice(24, 8);
    KEEL_CHECK_EQ(tail.numFrames(), 8u);
    KEEL_CHECK_EQ(tail.frameOffset(), 24u);
    KEEL_CHECK_EQ(tail.at(1, 0), 124.0f);
    KEEL_CHECK(tail.data(0) == view.data(0) + 24);
    const View<float> inner = tail.slice(2, 4);
    KEEL_CHECK_EQ(inner.at(3, 1), 327.0f);
    const View<float> pair = view.channels(1, 2);
    KEEL_CHECK_EQ(pair.numChannels(), 2u);
    KEEL_CHECK_EQ(pair.at(0, 5), 105.0f);
    KEEL_CHECK_EQ(pair.at(1, 5), 205.0f);
    KEEL_CHECK_EQ(pair.channel(1).size(), std::size_t{32});

    const ConstView<float> constant = view; // implicit mutable -> const
    KEEL_CHECK_EQ(constant.at(0, 0), 0.0f);
    KEEL_CHECK(view.aliases(constant));
    KEEL_CHECK(view.channels(0, 1).aliases(view.channels(0, 2)));
    KEEL_CHECK(!view.channels(0, 1).aliases(view.channels(1, 1)));
    KEEL_CHECK(!view.slice(0, 8).aliases(view.slice(8, 8)));

    float left[4] = {1, 2, 3, 4};
    float right[4] = {5, 6, 7, 8};
    float* host[2] = {left, right};
    const View<float> hostView(host, 2, 4); // zero-copy over host arrays
    KEEL_CHECK_EQ(hostView.at(1, 3), 8.0f);
    KEEL_CHECK(hostView.channelPointers() == host);

    float packed[6] = {1, 2, 3, 4, 5, 6};
    const Interleaved<float> interleaved(packed, 2, 3);
    KEEL_CHECK_EQ(interleaved.at(2, 1), 6.0f);
    KEEL_CHECK(interleaved.frame(1) == packed + 2);
}
