#pragma once

#include <filesystem>
#include <random>
#include <string>
#include <system_error>

namespace wattdb::testing {

// A new, empty directory under the system's temp directory. It is deleted,
// with everything inside, when the TempDir is destroyed.
class TempDir {
 public:
  TempDir() : path_(create_unique()) {}
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;
  ~TempDir() {
    std::error_code ignored;  // WHY: a destructor must not throw
    std::filesystem::remove_all(path_, ignored);
  }

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

 private:
  static std::filesystem::path create_unique() {
    std::random_device random;
    while (true) {
      const auto candidate = std::filesystem::temp_directory_path() /
                             ("wattdb-test-" + std::to_string(random()) + std::to_string(random()));
      // create_directory returns false if the name already exists; then try another.
      if (std::filesystem::create_directory(candidate)) {
        return candidate;
      }
    }
  }

  std::filesystem::path path_;
};

}  // namespace wattdb::testing
