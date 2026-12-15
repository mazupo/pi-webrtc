// Build and run:
//   g++ -std=c++17 -I src -o /tmp/t test/test_file_inside.cpp src/common/utils.cpp -luuid && /tmp/t

#include "common/utils.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

void Touch(const fs::path &path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "x";
}

} // namespace

int main() {
    auto base = fs::temp_directory_path() / "test-file-inside";
    fs::remove_all(base);
    auto rec = (base / "rec").string();
    auto ondemand = (base / "ondemand").string();
    Touch(base / "rec" / "2026" / "a.mp4");
    Touch(base / "ondemand" / "b.mp4");
    Touch(base / "rec2" / "c.mp4");
    Touch(base / "secret");
    fs::create_symlink(base / "secret", base / "rec" / "link");

    std::vector<std::string> dirs{rec, ondemand};
    auto a = (base / "rec" / "2026" / "a.mp4").string();

    Check(utils::FileInside(a, dirs) == fs::canonical(a).string(), "a file in a folder");
    Check(!utils::FileInside((base / "ondemand" / "b.mp4").string(), dirs).empty(),
          "a file in the second folder");
    Check(!utils::FileInside(rec + "/2026/../2026/a.mp4", dirs).empty(), "dots that stay inside");
    Check(utils::FileInside(rec + "/../secret", dirs).empty(), "dots that leave");
    Check(utils::FileInside((base / "rec2" / "c.mp4").string(), dirs).empty(),
          "a folder that only starts the same");
    Check(utils::FileInside(rec + "/link", dirs).empty(), "a link to a file outside");
    Check(utils::FileInside(rec + "/2026", dirs).empty(), "a folder");
    Check(utils::FileInside(rec + "/missing.mp4", dirs).empty(), "a missing file");
    Check(utils::FileInside(a, {}).empty(), "no folders");
    Check(utils::FileInside(a, {"", (base / "missing").string()}).empty(), "unusable folders");

    fs::remove_all(base);
    std::cout << (g_failures ? "FAILED: " + std::to_string(g_failures) : "all passed") << std::endl;
    return g_failures ? 1 : 0;
}
