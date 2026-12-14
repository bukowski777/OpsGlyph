#pragma once

#include <cstdint>
#include <optional>

namespace opsglyph {

enum class PollEventKind : std::uint8_t {
  updated,
  not_modified,
  offline,
  transport_interrupted,
  wifi_unavailable,
  clock_invalid,
  body_timeout,
  body_incomplete,
  body_too_large,
  response_rejected,
};

struct PollResult {
  PollEventKind kind = PollEventKind::offline;
  std::optional<PollEventKind> retry_reason;
};

template <typename Fetch>
PollResult pollWithRetry(Fetch fetch) {
  const auto first = fetch(false);
  if (first == PollEventKind::body_timeout || first == PollEventKind::body_incomplete ||
      first == PollEventKind::transport_interrupted) {
    // Require a complete response before confirming recovery.
    return {fetch(true), first};
  }
  return {first, std::nullopt};
}

}  // namespace opsglyph
