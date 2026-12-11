#pragma once

#include "snapshot.hpp"

namespace opsglyph {

class DemoReplay {
public:
    using Fixtures = std::array<std::string_view, 3>;

    bool active() const { return next_ != inactive; }

    bool advance(const Fixtures& fixtures, Snapshot& shown) {
        const auto index = active() ? next_ : 0;
        Snapshot candidate;
        if (!parse_snapshot(fixtures[index], candidate) || candidate.mode != Mode::demo) {
            return false;
        }
        shown = candidate;
        next_ = (index + 1) % fixtures.size();
        return true;
    }

    void reset() { next_ = inactive; }

private:
    static constexpr auto inactive = std::tuple_size_v<Fixtures>;
    std::uint8_t next_ = inactive;
};

} // namespace opsglyph
