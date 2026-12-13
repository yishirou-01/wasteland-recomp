#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef __linux__
#include <unistd.h>
#endif

namespace thaw_paths {

inline std::filesystem::path RootDir() {
  static const std::filesystem::path s_root = []() -> std::filesystem::path {
    if (const char* env = std::getenv("THAW_DATA_DIR"); env && *env) {
      return std::filesystem::path(env);
    }
    if (const char* env = std::getenv("THAW_ROOT"); env && *env) {
      return std::filesystem::path(env);
    }
#ifdef __linux__
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !exe.empty()) {
      // Standard layout: <root>/thaw_rexglue/build/thaw
      auto build_dir = exe.parent_path();
      auto proj_dir = build_dir.parent_path();
      auto root_dir = proj_dir.parent_path();
      if (std::filesystem::exists(root_dir / "extracted_iso", ec) ||
          std::filesystem::exists(root_dir / "play_thaw_rexglue.sh", ec) ||
          std::filesystem::exists(root_dir / "thaw_rexglue", ec)) {
        return root_dir;
      }
      return build_dir;
    }
#endif
    return std::filesystem::current_path();
  }();
  return s_root;
}

inline std::string Path(const std::string& rel) {
  return (RootDir() / rel).string();
}

}  // namespace thaw_paths
