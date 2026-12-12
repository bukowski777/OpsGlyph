#pragma once

#include <cstdint>

namespace opsglyph {

// One local preference byte. Codes 0–2 are the normal levels, 3–5 their Quiet equivalents.
class DisplaySettings {
public:
    explicit constexpr DisplaySettings(std::uint8_t stored = 2) : code_(stored < 6 ? stored : 2) {}
    std::uint8_t encoded() const { return code_; }
    bool quiet() const { return code_ >= 3; }
    unsigned level() const { return code_ % 3; }
    std::uint8_t brightness() const { return (80 + 40 * level()) / (quiet() ? 2 : 1); }
    void toggle_quiet() { code_ = (code_ + 3) % 6; }
    void cycle_brightness() { code_ = (quiet() ? 3 : 0) + (level() + 1) % 3; }

private:
    std::uint8_t code_;
};

} // namespace opsglyph
