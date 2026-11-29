// Build-time self test for the THAW save-safety layer.
//
// This TU has no guest code and only pulls in the save-safety module, so it
// can be linked and run headlessly:
//
//   cmake -S . -B build-selftest -DTHAW_BUILD_SELFTEST_ONLY=ON
//   cmake --build build-selftest --target thaw_save_selftest
//   ./build-selftest/thaw_save_selftest
//
// The actual checks live in thaw_save_safe.cpp (thaw_save::SelfTest) so the
// same code path is exercised. It only ever works on a scratch directory.

#include <cstdio>
#include <filesystem>

#include "thaw_save_safe.h"

int main(int argc, char** argv) {
  std::filesystem::path scratch = std::filesystem::temp_directory_path() / "thaw-save-selftest";
  if (argc > 1) {
    scratch = argv[1];
  }
  std::printf("THAW save-safety self test (scratch: %s)\n", scratch.c_str());
  const int failures = thaw_save::SelfTest(scratch);
  return failures == 0 ? 0 : 1;
}
