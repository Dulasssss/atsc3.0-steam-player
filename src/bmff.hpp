#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace atsc3 {

using Bytes = std::vector<uint8_t>;

bool videoInit(Bytes& bytes, uint32_t* trackId = nullptr);
bool audioInit(Bytes& bytes, uint32_t* trackId = nullptr);
bool mediaSegment(const Bytes& bytes);
std::optional<Bytes> mergeRouteInit(const Bytes& video, const Bytes& audio, uint32_t audioTrack,
                                    uint32_t& outputAudioTrack);
std::optional<uint32_t> routeTimescale(const Bytes& init, uint32_t track);
std::optional<uint64_t> routeDecodeTime(const Bytes& segment, uint32_t track);
bool prepareRouteSegment(Bytes& bytes, uint32_t track, uint32_t outputTrack, uint64_t origin);

struct Fragment {
    Bytes header;
    std::vector<uint32_t> sampleSizes;
    uint64_t duration = 0;
    size_t sequenceOffset = 0;
    size_t decodeOffset = 0;
    size_t mdatOffset = 0;
    bool wideTime = false;

    bool setTimeline(uint32_t sequence, uint64_t decodeTime);
};
std::optional<Fragment> mmtFragment(Bytes header, uint32_t videoTrackId);

}
