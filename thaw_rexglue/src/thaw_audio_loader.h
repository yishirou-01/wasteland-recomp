#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace thaw::audio {

// Expanded capacity: 63 vanilla tracks + 449 custom slots = 512 total tracks!
inline constexpr int kVanillaTrackCount = 63;
inline constexpr int kMaxTotalTracks = 512;
inline constexpr int kMaxCustomSlots = kMaxTotalTracks - kVanillaTrackCount;  // 449

// Computes Neversoft QBKey CRC32 for custom_00..custom_99 / custom_100..custom_448.
// Matches legacy kCustomSlotChecksums[0..64] bit-for-bit for 100% save compatibility.
uint32_t ComputeCustomSlotChecksum(int slot_idx);
std::string FormatCustomSlotName(int slot_idx);

// Canonical checksums for custom_00 .. custom_64 (~crc32(lower("custom_NN")))
inline constexpr uint32_t kCustomSlotChecksums[65] = {
  0x99CAEC35, // custom_00
  0xEECDDCA3, // custom_01
  0x77C48D19, // custom_02
  0x00C3BD8F, // custom_03
  0x9EA7282C, // custom_04
  0xE9A018BA, // custom_05
  0x70A94900, // custom_06
  0x07AE7996, // custom_07
  0x97116407, // custom_08
  0xE0165491, // custom_09
  0x80D1DD74, // custom_10
  0xF7D6EDE2, // custom_11
  0x6EDFBC58, // custom_12
  0x19D88CCE, // custom_13
  0x87BC196D, // custom_14
  0xF0BB29FB, // custom_15
  0x69B27841, // custom_16
  0x1EB548D7, // custom_17
  0x8E0A5546, // custom_18
  0xF90D65D0, // custom_19
  0xABFC8EB7, // custom_20
  0xDCFBBE21, // custom_21
  0x45F2EF9B, // custom_22
  0x32F5DF0D, // custom_23
  0xAC914AAE, // custom_24
  0xDB967A38, // custom_25
  0x429F2B82, // custom_26
  0x35981B14, // custom_27
  0xA5270685, // custom_28
  0xD2203613, // custom_29
  0xB2E7BFF6, // custom_30
  0xC5E08F60, // custom_31
  0x5CE9DEDA, // custom_32
  0x2BEEEE4C, // custom_33
  0xB58A7BEF, // custom_34
  0xC28D4B79, // custom_35
  0x5B841AC3, // custom_36
  0x2C832A55, // custom_37
  0xBC3C37C4, // custom_38
  0xCB3B0752, // custom_39
  0xFDA62931, // custom_40
  0x8AA119A7, // custom_41
  0x13A8481D, // custom_42
  0x64AF788B, // custom_43
  0xFACBED28, // custom_44
  0x8DCCDDBE, // custom_45
  0x14C58C04, // custom_46
  0x63C2BC92, // custom_47
  0xF37DA103, // custom_48
  0x847A9195, // custom_49
  0xE4BD1870, // custom_50
  0x93BA28E6, // custom_51
  0x0AB3795C, // custom_52
  0x7DB449CA, // custom_53
  0xE3D0DC69, // custom_54
  0x94D7ECFF, // custom_55
  0x0DDEBD45, // custom_56
  0x7AD98DD3, // custom_57
  0xEA669042, // custom_58
  0x9D61A0D4, // custom_59
  0xCF904BB3, // custom_60
  0xB8977B25, // custom_61
  0x219E2A9F, // custom_62
  0x56991A09, // custom_63
  0xC8FD8FAA  // custom_64
};

struct TrackMetadata {
  std::string artist;
  std::string title;
  std::string filepath;
  int slot_idx = -1;
  uint32_t checksum = 0;
  bool is_active = false;
  bool was_newly_activated = false; // 86.2: true if slot passed from empty to active on this boot
};

// 68: Standalone RIFF WAV parser diagnostics
struct RiffWavInfo {
  bool is_valid = false;
  uint16_t format_tag = 0;
  uint16_t channels = 0;
  uint32_t sample_rate = 0;
  uint16_t bits_per_sample = 0;
  size_t file_size = 0;
  uint32_t data_offset = 0;
  uint32_t data_size = 0;
  std::string rejection_reason;
};

// 68.1-68.3: Real RIFF chunk traversal parser
RiffWavInfo ParseRiffWav(const std::string& filepath);

// 69.6: Incremental streaming decoder (FFmpeg libavformat + libswresample)
class IncrementalAudioDecoder {
public:
  IncrementalAudioDecoder();
  ~IncrementalAudioDecoder();

  bool Open(const std::string& filepath);
  void Close();
  bool IsOpen() const;

  // Reads up to max_bytes of 48kHz stereo Big-Endian s16 PCM.
  // Sets *out_eof = true when stream finishes.
  size_t ReadPcm(uint8_t* out_buffer, size_t max_bytes, bool* out_eof);

  size_t total_bytes_fed() const { return total_bytes_fed_; }

private:
  struct Impl;
  Impl* impl_ = nullptr;
  size_t total_bytes_fed_ = 0;
};

// 69.4 - 69.5: Discover custom music files and maintain stable slot mapping
std::vector<TrackMetadata> DiscoverAndAssignMusicSlots(const std::string& mods_dir,
                                                      const std::string& fallback_dir);

} // namespace thaw::audio
