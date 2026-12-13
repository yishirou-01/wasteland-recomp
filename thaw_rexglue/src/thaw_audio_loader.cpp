#include "thaw_audio_loader.h"

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
}

#define LOADER_LOG(fmt, ...) \
  do { \
    printf("[MUSICLOADER] " fmt "\n", ##__VA_ARGS__); \
    fflush(stdout); \
  } while (0)

namespace thaw::audio {

std::string FormatCustomSlotName(int slot_idx) {
  char buf[32];
  if (slot_idx < 100) {
    snprintf(buf, sizeof(buf), "custom_%02d", slot_idx);
  } else {
    snprintf(buf, sizeof(buf), "custom_%03d", slot_idx);
  }
  return std::string(buf);
}

uint32_t ComputeCustomSlotChecksum(int slot_idx) {
  std::string name = FormatCustomSlotName(slot_idx);
  uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char c : name) {
    if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
    crc ^= c;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

namespace {

// KSDATAFORMAT_SUBTYPE_PCM: {00000001-0000-0010-8000-00AA00389B71}
constexpr uint8_t kKsdFormatSubtypePcm[16] = {
  0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
  0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
};

uint16_t ReadU16LE(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t ReadU32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

std::string TruncateString(std::string str, size_t max_len) {
  if (str.length() > max_len) {
    str.resize(max_len);
  }
  return str;
}

} // namespace

RiffWavInfo ParseRiffWav(const std::string& filepath) {
  RiffWavInfo info{};
  FILE* fp = fopen(filepath.c_str(), "rb");
  if (!fp) {
    info.rejection_reason = "Cannot open file";
    LOADER_LOG("[68.2 WAV PARSER] Rejected '%s': %s", filepath.c_str(), info.rejection_reason.c_str());
    return info;
  }

  fseek(fp, 0, SEEK_END);
  info.file_size = static_cast<size_t>(ftell(fp));
  fseek(fp, 0, SEEK_SET);

  if (info.file_size < 12) {
    fclose(fp);
    info.rejection_reason = "File too small (< 12 bytes)";
    LOADER_LOG("[68.2 WAV PARSER] Rejected '%s': %s", filepath.c_str(), info.rejection_reason.c_str());
    return info;
  }

  uint8_t header[12];
  if (fread(header, 1, 12, fp) != 12) {
    fclose(fp);
    info.rejection_reason = "Failed to read 12-byte RIFF header";
    LOADER_LOG("[68.2 WAV PARSER] Rejected '%s': %s", filepath.c_str(), info.rejection_reason.c_str());
    return info;
  }

  if (memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
    fclose(fp);
    info.rejection_reason = "Not a RIFF/WAVE file (bad magic)";
    LOADER_LOG("[68.2 WAV PARSER] Rejected '%s': %s", filepath.c_str(), info.rejection_reason.c_str());
    return info;
  }

  bool found_fmt = false;
  bool found_data = false;
  size_t cur_offset = 12;

  while (cur_offset + 8 <= info.file_size) {
    fseek(fp, static_cast<long>(cur_offset), SEEK_SET);
    uint8_t chunk_hdr[8];
    if (fread(chunk_hdr, 1, 8, fp) != 8) break;

    char fourcc[5] = {0};
    memcpy(fourcc, chunk_hdr, 4);
    uint32_t chunk_size = ReadU32LE(chunk_hdr + 4);
    size_t chunk_data_offset = cur_offset + 8;

    if (memcmp(fourcc, "fmt ", 4) == 0) {
      found_fmt = true;
      std::vector<uint8_t> fmt_buf(chunk_size);
      if (fread(fmt_buf.data(), 1, chunk_size, fp) == chunk_size) {
        if (chunk_size >= 16) {
          info.format_tag = ReadU16LE(fmt_buf.data() + 0);
          info.channels = ReadU16LE(fmt_buf.data() + 2);
          info.sample_rate = ReadU32LE(fmt_buf.data() + 4);
          info.bits_per_sample = ReadU16LE(fmt_buf.data() + 14);

          if (info.format_tag == 0xFFFE) {
            // WAVE_FORMAT_EXTENSIBLE
            if (chunk_size >= 40) {
              const uint8_t* subformat = fmt_buf.data() + 24;
              if (memcmp(subformat, kKsdFormatSubtypePcm, 16) != 0) {
                info.rejection_reason = "WAVE_FORMAT_EXTENSIBLE SubFormat GUID is not PCM";
              }
            } else {
              info.rejection_reason = "WAVE_FORMAT_EXTENSIBLE fmt chunk too small (< 40 bytes)";
            }
          } else if (info.format_tag != 0x0001) {
            info.rejection_reason = "Unsupported format_tag (only PCM 0x0001 or EXTENSIBLE 0xFFFE supported)";
          }
        } else {
          info.rejection_reason = "fmt chunk smaller than 16 bytes";
        }
      }
    } else if (memcmp(fourcc, "data", 4) == 0) {
      found_data = true;
      info.data_offset = static_cast<uint32_t>(chunk_data_offset);
      info.data_size = chunk_size;
    } else {
      // Skipped chunk (e.g. LIST, INFO, JUNK, fact)
      LOADER_LOG("[68.1 RIFF CHUNK] Skipped chunk '%s' size=%u at offset=%zu",
                 fourcc, chunk_size, cur_offset);
    }

    // Word padding: each RIFF chunk is padded to 2-byte boundary
    size_t padded_size = chunk_size + (chunk_size & 1);
    cur_offset += 8 + padded_size;
  }

  fclose(fp);

  if (!found_fmt) {
    info.rejection_reason = "Missing 'fmt ' chunk";
  } else if (!found_data) {
    info.rejection_reason = "Missing 'data' chunk";
  } else if (info.channels == 0 || info.sample_rate == 0 || info.bits_per_sample == 0) {
    info.rejection_reason = "Invalid audio parameters in fmt chunk";
  } else {
    // 68.5: Duration validation: Reject < 1.0s
    uint64_t bytes_per_sec = static_cast<uint64_t>(info.sample_rate) * info.channels * (info.bits_per_sample / 8);
    if (bytes_per_sec > 0 && info.data_size < bytes_per_sec) {
      info.rejection_reason = "Audio duration less than 1.0 second";
    }
  }

  if (info.rejection_reason.empty()) {
    info.is_valid = true;
    LOADER_LOG("[68.2 WAV PARSER] Accepted '%s': size=%zu, format_tag=0x%04X, ch=%u, rate=%u Hz, bits=%u, data_offset=%u, data_size=%u",
               filepath.c_str(), info.file_size, info.format_tag, info.channels,
               info.sample_rate, info.bits_per_sample, info.data_offset, info.data_size);
  } else {
    info.is_valid = false;
    LOADER_LOG("[68.2 WAV PARSER] Rejected '%s': %s (format_tag=0x%04X, ch=%u, rate=%u Hz, bits=%u)",
               filepath.c_str(), info.rejection_reason.c_str(),
               info.format_tag, info.channels, info.sample_rate, info.bits_per_sample);
  }

  return info;
}

struct IncrementalAudioDecoder::Impl {
  AVFormatContext* format_ctx = nullptr;
  AVCodecContext* codec_ctx = nullptr;
  SwrContext* swr_ctx = nullptr;
  int audio_stream_idx = -1;
  AVPacket* pkt = nullptr;
  AVFrame* frame = nullptr;

  std::vector<uint8_t> staging_buffer;
  size_t staging_head = 0;
  bool stream_eof = false;

  void CleanUp() {
    if (frame) { av_frame_free(&frame); frame = nullptr; }
    if (pkt) { av_packet_free(&pkt); pkt = nullptr; }
    if (swr_ctx) { swr_free(&swr_ctx); swr_ctx = nullptr; }
    if (codec_ctx) { avcodec_free_context(&codec_ctx); codec_ctx = nullptr; }
    if (format_ctx) { avformat_close_input(&format_ctx); format_ctx = nullptr; }
    audio_stream_idx = -1;
    staging_buffer.clear();
    staging_head = 0;
    stream_eof = false;
  }
};

IncrementalAudioDecoder::IncrementalAudioDecoder() : impl_(new Impl()) {}

IncrementalAudioDecoder::~IncrementalAudioDecoder() {
  Close();
  delete impl_;
}

void IncrementalAudioDecoder::Close() {
  if (impl_) {
    impl_->CleanUp();
  }
  total_bytes_fed_ = 0;
}

bool IncrementalAudioDecoder::IsOpen() const {
  return impl_ && impl_->format_ctx != nullptr;
}

bool IncrementalAudioDecoder::Open(const std::string& filepath) {
  Close();

  std::string ext = std::filesystem::path(filepath).extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
  if (ext == ".wav") {
    RiffWavInfo wav_info = ParseRiffWav(filepath);
    if (!wav_info.is_valid) {
      LOADER_LOG("[68.5 REJECTION] File '%s' rejected by RIFF WAV parser: %s",
                 filepath.c_str(), wav_info.rejection_reason.c_str());
      return false;
    }
  }

  if (avformat_open_input(&impl_->format_ctx, filepath.c_str(), nullptr, nullptr) < 0) {
    LOADER_LOG("[69.1 AUDIO DECODER] Could not open input file: '%s'", filepath.c_str());
    return false;
  }

  if (avformat_find_stream_info(impl_->format_ctx, nullptr) < 0) {
    LOADER_LOG("[69.1 AUDIO DECODER] Could not find stream info: '%s'", filepath.c_str());
    Close();
    return false;
  }

  // 68.5: Duration validation: Reject < 1.0s
  if (impl_->format_ctx->duration > 0 && impl_->format_ctx->duration < AV_TIME_BASE) {
    LOADER_LOG("[68.5 REJECTION] File '%s' rejected: duration < 1.0s (%lld us)",
               filepath.c_str(), static_cast<long long>(impl_->format_ctx->duration));
    Close();
    return false;
  }

#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVCodec* decoder = nullptr;
#else
  AVCodec* decoder = nullptr;
#endif
  impl_->audio_stream_idx = av_find_best_stream(impl_->format_ctx, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
  if (impl_->audio_stream_idx < 0 || !decoder) {
    LOADER_LOG("[69.1 AUDIO DECODER] No audio stream found in: '%s'", filepath.c_str());
    Close();
    return false;
  }

  impl_->codec_ctx = avcodec_alloc_context3(decoder);
  if (!impl_->codec_ctx) {
    Close();
    return false;
  }

  if (avcodec_parameters_to_context(impl_->codec_ctx, impl_->format_ctx->streams[impl_->audio_stream_idx]->codecpar) < 0) {
    Close();
    return false;
  }

  if (avcodec_open2(impl_->codec_ctx, decoder, nullptr) < 0) {
    LOADER_LOG("[69.1 AUDIO DECODER] Failed to open codec for: '%s'", filepath.c_str());
    Close();
    return false;
  }

  // Setup resampler to 48000 Hz, Stereo, AV_SAMPLE_FMT_S16 (compatible with FFmpeg 4.4 and 5.1+/6/7/8)
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100)
  AVChannelLayout out_layout;
  av_channel_layout_default(&out_layout, 2);

  int ret = swr_alloc_set_opts2(&impl_->swr_ctx,
                                &out_layout,
                                AV_SAMPLE_FMT_S16,
                                48000,
                                &impl_->codec_ctx->ch_layout,
                                impl_->codec_ctx->sample_fmt,
                                impl_->codec_ctx->sample_rate,
                                0, nullptr);
  if (ret < 0 || swr_init(impl_->swr_ctx) < 0) {
    LOADER_LOG("[69.1 AUDIO DECODER] Failed to initialize SwrContext for: '%s'", filepath.c_str());
    Close();
    return false;
  }
  const int in_channels = impl_->codec_ctx->ch_layout.nb_channels;
#else
  int64_t in_ch_layout = impl_->codec_ctx->channel_layout
                             ? static_cast<int64_t>(impl_->codec_ctx->channel_layout)
                             : av_get_default_channel_layout(impl_->codec_ctx->channels);
  impl_->swr_ctx = swr_alloc_set_opts(nullptr,
                                      AV_CH_LAYOUT_STEREO,
                                      AV_SAMPLE_FMT_S16,
                                      48000,
                                      in_ch_layout,
                                      impl_->codec_ctx->sample_fmt,
                                      impl_->codec_ctx->sample_rate,
                                      0, nullptr);
  if (!impl_->swr_ctx || swr_init(impl_->swr_ctx) < 0) {
    LOADER_LOG("[69.1 AUDIO DECODER] Failed to initialize SwrContext for: '%s'", filepath.c_str());
    Close();
    return false;
  }
  const int in_channels = impl_->codec_ctx->channels;
#endif

  impl_->pkt = av_packet_alloc();
  impl_->frame = av_frame_alloc();
  impl_->staging_buffer.reserve(65536);
  total_bytes_fed_ = 0;

  LOADER_LOG("[69.1 AUDIO DECODER] Successfully opened '%s' (%s, in_rate=%d, in_ch=%d -> 48000 Hz stereo s16)",
             filepath.c_str(), decoder->name, impl_->codec_ctx->sample_rate, in_channels);
  return true;
}

size_t IncrementalAudioDecoder::ReadPcm(uint8_t* out_buffer, size_t max_bytes, bool* out_eof) {
  if (!IsOpen()) {
    if (out_eof) *out_eof = true;
    return 0;
  }

  // Ensure staging buffer has enough data
  while (impl_->staging_buffer.size() - impl_->staging_head < max_bytes && !impl_->stream_eof) {
    int ret = av_read_frame(impl_->format_ctx, impl_->pkt);
    if (ret < 0) {
      impl_->stream_eof = true;
      avcodec_send_packet(impl_->codec_ctx, nullptr); // Flush decoder
    } else if (impl_->pkt->stream_index == impl_->audio_stream_idx) {
      avcodec_send_packet(impl_->codec_ctx, impl_->pkt);
      av_packet_unref(impl_->pkt);
    } else {
      av_packet_unref(impl_->pkt);
      continue;
    }

    while (true) {
      int recv_ret = avcodec_receive_frame(impl_->codec_ctx, impl_->frame);
      if (recv_ret < 0) {
        break; // Need more packets or EOF
      }

      int out_samples = swr_get_out_samples(impl_->swr_ctx, impl_->frame->nb_samples);
      if (out_samples > 0) {
        std::vector<int16_t> temp_s16(out_samples * 2);
        uint8_t* out_data[1] = { reinterpret_cast<uint8_t*>(temp_s16.data()) };
        int converted = swr_convert(impl_->swr_ctx, out_data, out_samples,
                                    const_cast<const uint8_t**>(impl_->frame->data),
                                    impl_->frame->nb_samples);
        if (converted > 0) {
          // Convert to Big-Endian stereo
          size_t start_idx = impl_->staging_buffer.size();
          impl_->staging_buffer.resize(start_idx + converted * 4);
          uint8_t* dest = impl_->staging_buffer.data() + start_idx;
          for (int s = 0; s < converted * 2; ++s) {
            uint16_t v = static_cast<uint16_t>(temp_s16[s]);
            dest[s * 2 + 0] = static_cast<uint8_t>(v >> 8);
            dest[s * 2 + 1] = static_cast<uint8_t>(v & 0xFF);
          }
        }
      }
    }
  }

  size_t available = impl_->staging_buffer.size() - impl_->staging_head;
  if (available < 256 && impl_->stream_eof) {
    // Trailing bytes less than a block (0.65ms) -> discard and signal EOF
    impl_->staging_head = impl_->staging_buffer.size();
    if (out_eof) *out_eof = true;
    return 0;
  }

  size_t to_copy = std::min(max_bytes, available);
  to_copy = (to_copy / 256) * 256;

  if (to_copy > 0) {
    memcpy(out_buffer, impl_->staging_buffer.data() + impl_->staging_head, to_copy);
    impl_->staging_head += to_copy;
    total_bytes_fed_ += to_copy;

    // Compact staging buffer if head gets large
    if (impl_->staging_head >= 32768) {
      impl_->staging_buffer.erase(impl_->staging_buffer.begin(),
                                  impl_->staging_buffer.begin() + impl_->staging_head);
      impl_->staging_head = 0;
    }
  }

  available = impl_->staging_buffer.size() - impl_->staging_head;
  if (available < 256 && impl_->stream_eof) {
    impl_->staging_head = impl_->staging_buffer.size();
    if (out_eof) *out_eof = true;
  } else {
    if (out_eof) *out_eof = false;
  }

  return to_copy;
}

std::vector<TrackMetadata> DiscoverAndAssignMusicSlots(const std::string& mods_dir,
                                                      const std::string& fallback_dir) {
  std::string target_dir = mods_dir;

  if (!std::filesystem::exists(target_dir)) {
    if (std::filesystem::exists(fallback_dir)) {
      target_dir = fallback_dir;
    } else {
      std::error_code ec;
      std::filesystem::create_directories(target_dir, ec);
    }
  }

  std::vector<std::string> audio_files;
  std::set<std::string> disk_files_set;
  const std::set<std::string> valid_exts = {
    ".wav", ".mp3", ".ogg", ".flac", ".aac", ".m4a", ".opus", ".wma"
  };

  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(target_dir, ec)) {
    if (!entry.is_regular_file()) continue;
    std::string ext = entry.path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (valid_exts.count(ext) > 0) {
      std::string fname = entry.path().filename().string();
      audio_files.push_back(fname);
      disk_files_set.insert(fname);
    }
  }

  // 79.5 Startup log: files found
  LOADER_LOG("[79.5 STARTUP] Audio discovery in '%s': found %zu audio files on disk.",
             target_dir.c_str(), audio_files.size());

  // 80.3: Folder empty -> 100% vanilla game (63 tracks)
  if (audio_files.empty()) {
    LOADER_LOG("[80.3 USER MUSIC] No audio files found in '%s'. Game running 100%% VANILLA (63 tracks).",
               target_dir.c_str());
    return {};
  }

  // Sort files for deterministic assignment
  std::sort(audio_files.begin(), audio_files.end());

  // Expanded v3: Support up to 449 custom tracks (slots 00..448 -> 512 total tracks)
  constexpr int kMaxSlots = kMaxCustomSlots;

  // 80.2: Warning if more than kMaxSlots files on disk
  if (audio_files.size() > static_cast<size_t>(kMaxSlots)) {
    LOADER_LOG("[80.2 USER MUSIC WARNING] Found %zu audio files, max %d custom slots (00..%03d). First %d assigned.",
               audio_files.size(), kMaxSlots, kMaxSlots - 1, kMaxSlots);
  }

  // Auto-compacting slot assignment via slots.toml (zero empty gaps, save-safe)
  std::string toml_path = target_dir + "/slots.toml";
  bool toml_existed = std::filesystem::exists(toml_path);
  bool modified_toml = false;

  struct SlotEntry {
    std::string filename;
    bool is_active = false;
    bool in_manifest = false;
    bool was_previously_active = false; // true only if same file stayed at same slot index
  };

  // Read existing slots.toml in ascending slot order
  std::vector<std::pair<int, std::string>> manifest_entries;
  if (toml_existed) {
    std::ifstream toml_in(toml_path);
    std::string line;
    while (std::getline(toml_in, line)) {
      size_t eq_pos = line.find('=');
      if (eq_pos != std::string::npos) {
        std::string key = line.substr(0, eq_pos);
        std::string val = line.substr(eq_pos + 1);
        size_t ks = key.find_first_not_of(" \t\r\n");
        size_t ke = key.find_last_not_of(" \t\r\n");
        size_t vs = val.find_first_not_of(" \t\r\n\"");
        size_t ve = val.find_last_not_of(" \t\r\n\"");
        if (ks == std::string::npos || vs == std::string::npos) continue;
        key = key.substr(ks, ke - ks + 1);
        val = val.substr(vs, ve - vs + 1);

        if (key.rfind("slot_", 0) == 0 && key.length() >= 7) {
          try {
            int s = std::stoi(key.substr(5));
            if (s >= 0 && s < kMaxSlots && !val.empty()) {
              manifest_entries.emplace_back(s, val);
            }
          } catch (...) {
            // Ignore parse errors
          }
        }
      }
    }
    std::sort(manifest_entries.begin(), manifest_entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
  } else {
    modified_toml = true;
  }

  std::vector<SlotEntry> slots;
  slots.reserve(kMaxSlots);
  std::set<std::string> assigned_disk_files;

  // Compact existing active files in their original order, dropping deleted files
  for (const auto& [old_idx, fname] : manifest_entries) {
    if (disk_files_set.count(fname) > 0 && assigned_disk_files.count(fname) == 0) {
      if (static_cast<int>(slots.size()) >= kMaxSlots) break;
      int new_idx = static_cast<int>(slots.size());
      SlotEntry entry;
      entry.filename = fname;
      entry.is_active = true;
      entry.in_manifest = true;
      entry.was_previously_active = (new_idx == old_idx);
      if (new_idx != old_idx) {
        modified_toml = true;
        LOADER_LOG("[AUTO-COMPACT] Moved '%s' from slot %02d -> slot %02d (csum=0x%08X).",
                   fname.c_str(), old_idx, new_idx, ComputeCustomSlotChecksum(new_idx));
      } else {
        LOADER_LOG("[79.1 MANIFEST HIT] Slot %02d: '%s' exists on disk -> Active (csum=0x%08X).",
                   new_idx, fname.c_str(), ComputeCustomSlotChecksum(new_idx));
      }
      slots.push_back(std::move(entry));
      assigned_disk_files.insert(fname);
    } else {
      modified_toml = true;
      LOADER_LOG("[AUTO-COMPACT] Removed missing file '%s' (was slot %02d).", fname.c_str(), old_idx);
    }
  }

  // Append any new audio files found on disk
  for (const auto& fname : audio_files) {
    if (assigned_disk_files.count(fname) == 0) {
      if (static_cast<int>(slots.size()) < kMaxSlots) {
        int new_idx = static_cast<int>(slots.size());
        SlotEntry entry;
        entry.filename = fname;
        entry.is_active = true;
        entry.in_manifest = true;
        entry.was_previously_active = false;
        slots.push_back(std::move(entry));
        assigned_disk_files.insert(fname);
        modified_toml = true;
        LOADER_LOG("[79.2 NEW FILE] Assigned '%s' to slot %02d (csum=0x%08X).",
                   fname.c_str(), new_idx, ComputeCustomSlotChecksum(new_idx));
      } else {
        LOADER_LOG("[80.2 USER MUSIC WARNING] No free custom slots available for '%s' (max %d reached).",
                   fname.c_str(), kMaxSlots);
      }
    }
  }

  // Rewrite slots.toml cleanly whenever compacted or updated
  if (modified_toml) {
    std::ofstream toml_out(toml_path);
    toml_out << "# THAW Native Soundtrack Mod - Auto-Compacted Slot Assignment\n";
    toml_out << "# Slots 00..448 correspond to native custom track IDs (up to 512 total tracks)\n[slots]\n";
    for (int s = 0; s < static_cast<int>(slots.size()); ++s) {
      char buf[32];
      if (s < 100) snprintf(buf, sizeof(buf), "slot_%02d", s);
      else snprintf(buf, sizeof(buf), "slot_%03d", s);
      toml_out << buf << " = \"" << slots[s].filename << "\"\n";
    }
    LOADER_LOG("[79.4 TOML SAVED] slots.toml compacted and saved (%zu active tracks).", slots.size());
  } else {
    LOADER_LOG("[79.4 TOML UNCHANGED] slots.toml up to date (%zu active tracks).", slots.size());
  }

  if (slots.empty()) {
    LOADER_LOG("[80.3 USER MUSIC] All custom slots empty. Game running 100%% VANILLA (63 tracks).");
    return {};
  }

  const int max_slot = static_cast<int>(slots.size()) - 1;

  // Build metadata vector of size max_slot + 1
  std::vector<TrackMetadata> tracks(max_slot + 1);
  for (int s = 0; s <= max_slot; ++s) {
    TrackMetadata& meta = tracks[s];
    meta.slot_idx = s;
    meta.checksum = ComputeCustomSlotChecksum(s);
    meta.is_active = slots[s].is_active;
    // 86.2: Newly activated if it is active now but was not active in manifest on disk
    meta.was_newly_activated = slots[s].is_active && !slots[s].was_previously_active;

    if (slots[s].is_active) {
      meta.filepath = target_dir + "/" + slots[s].filename;

      // Read tags via FFmpeg
      AVFormatContext* fmt = nullptr;
      if (avformat_open_input(&fmt, meta.filepath.c_str(), nullptr, nullptr) == 0) {
        avformat_find_stream_info(fmt, nullptr);
        AVDictionaryEntry* tag_artist = av_dict_get(fmt->metadata, "artist", nullptr, 0);
        AVDictionaryEntry* tag_title = av_dict_get(fmt->metadata, "title", nullptr, 0);

        if (tag_artist && tag_artist->value && strlen(tag_artist->value) > 0) {
          meta.artist = tag_artist->value;
        }
        if (tag_title && tag_title->value && strlen(tag_title->value) > 0) {
          meta.title = tag_title->value;
        }
        avformat_close_input(&fmt);
      }

      // Fallback: parse "Artist - Title.ext"
      if (meta.title.empty()) {
        std::string stem = std::filesystem::path(slots[s].filename).stem().string();
        size_t sep = stem.find(" - ");
        if (sep != std::string::npos) {
          if (meta.artist.empty()) {
            meta.artist = stem.substr(0, sep);
          }
          meta.title = stem.substr(sep + 3);
        } else {
          if (meta.artist.empty()) {
            char art_buf[32];
            snprintf(art_buf, sizeof(art_buf), "Custom Artist %02d", s);
            meta.artist = art_buf;
          }
          meta.title = stem;
        }
      }

      meta.artist = TruncateString(meta.artist, 99);
      meta.title = TruncateString(meta.title, 99);

      LOADER_LOG("[69.2 METADATA] Slot %02d (csum=0x%08X): '%s' - '%s' [%s]%s",
                 meta.slot_idx, meta.checksum, meta.artist.c_str(), meta.title.c_str(),
                 meta.filepath.c_str(), meta.was_newly_activated ? " [NEWLY ACTIVATED]" : "");
    } else {
      // F1 / 86.3: Pure ASCII placeholder text: artist="-", title="(vacio)"
      meta.artist = "-";
      meta.title = "(vacio)";
      meta.filepath = "";
      LOADER_LOG("[79.3 EMPTY SLOT METADATA] Slot %02d (csum=0x%08X): '-: (vacio)' (inactive/forbidden)",
                 meta.slot_idx, meta.checksum);
    }
  }

  return tracks;
}

} // namespace thaw::audio
