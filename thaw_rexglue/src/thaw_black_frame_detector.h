#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace thaw::detector {

struct DrawRecord {
  int submesh{0};
  uint32_t pass_key{0};
  uint32_t guest_vb0_addr{0};
  uint32_t guest_ib_addr{0};
  uint32_t vcnt{0};
  uint32_t fcnt{0};
};

struct FrameDrawSummary {
  uint64_t frame_idx{0};
  uint32_t slot_idx{0};
  double luminance{0.0};
  std::vector<DrawRecord> draws;
};

// Record a draw call in the current frame
void RecordDraw(int submesh, uint32_t pass_key, uint32_t vb0, uint32_t ib, uint32_t vcnt, uint32_t fcnt);

// Called at each frame present (after VdSwap)
void OnPresent(uint64_t frame_idx, uint32_t current_slot_idx);

// Get total count and rate
uint64_t GetTotalBlackFrames();
double GetBlackFramesPerMinute();
void ResetStats();

} // namespace thaw::detector
