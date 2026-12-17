#pragma once

#include "vdp.h"

#include <algorithm>
#include <cstdlib>

namespace acemd::win32 {

class Deinterlacer {
public:
    std::span<const std::uint32_t> pixels(const VideoFrame& frame)
    {
        const auto source = frame.visiblePixels();
        if (frame.field == VideoFrame::Field::progressive)
            return source;

        // A restored snapshot can have only the guest's woven frame until a full host field completes.
        const unsigned parity = frame.field == VideoFrame::Field::odd ? 1 : 0;
        output_.resize(source.size());
        for (unsigned y = 0; y < frame.height; ++y) {
            const auto offset = y * frame.width;
            auto row = std::span(output_).subspan(offset, frame.width);
            if ((y & 1) == parity) {
                std::ranges::copy(source.subspan(offset, frame.width), row.begin());
                continue;
            }

            const auto above = (y == 0 ? 1 : y - 1) * frame.width;
            const auto below = (y + 1 == frame.height ? y - 1 : y + 1) * frame.width;
            const auto upper = source.subspan(above, frame.width);
            const auto lower = source.subspan(below, frame.width);
            for (unsigned x = 0; x < frame.width; ++x)
                row[x] = interpolate(upper, lower, x);
        }
        return output_;
    }

private:
    static int colorDistance(std::uint32_t a, std::uint32_t b)
    {
        return std::abs(int(a & 255) - int(b & 255))
            + std::abs(int((a >> 8) & 255) - int((b >> 8) & 255))
            + std::abs(int((a >> 16) & 255) - int((b >> 16) & 255));
    }

    static std::uint32_t interpolate(std::span<const std::uint32_t> upper,
        std::span<const std::uint32_t> lower, int x)
    {
        if (upper[x] == lower[x])
            return upper[x];

        // Follow the direction with the smallest color difference across a three-pixel neighborhood.
        int direction = 0;
        const int radius = std::min({2, x - 1, static_cast<int>(upper.size()) - x - 2});
        if (radius > 0) {
            const auto score = [&](int slope) {
                return colorDistance(upper[x - 1 - slope], lower[x - 1 + slope])
                    + colorDistance(upper[x - slope], lower[x + slope])
                    + colorDistance(upper[x + 1 - slope], lower[x + 1 + slope]);
            };
            int best = score(0);
            for (int slope : {-1, 1, -2, 2}) {
                if (std::abs(slope) > radius)
                    continue;
                const int candidate = score(slope);
                if (candidate < best) {
                    best = candidate;
                    direction = slope;
                }
            }
        }
        const auto a = upper[x - direction];
        const auto b = lower[x + direction];
        // Average the channels without carrying across their boundaries.
        return (a & b) + (((a ^ b) & 0xfefefefeu) >> 1);
    }

    std::vector<std::uint32_t> output_;

};

} // namespace acemd::win32
