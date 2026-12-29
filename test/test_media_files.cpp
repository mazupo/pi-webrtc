#include "recorder/media_files.h"

#include <algorithm>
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
    auto base = fs::temp_directory_path() / "test-media-files";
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

    Check(media_files::FileInside(a, dirs) == fs::canonical(a).string(), "a file in a folder");
    Check(!media_files::FileInside((base / "ondemand" / "b.mp4").string(), dirs).empty(),
          "a file in the second folder");
    Check(!media_files::FileInside(rec + "/2026/../2026/a.mp4", dirs).empty(),
          "dots that stay inside");
    Check(media_files::FileInside(rec + "/../secret", dirs).empty(), "dots that leave");
    Check(media_files::FileInside((base / "rec2" / "c.mp4").string(), dirs).empty(),
          "a folder that only starts the same");
    Check(media_files::FileInside(rec + "/link", dirs).empty(), "a link to a file outside");
    Check(media_files::FileInside(rec + "/2026", dirs).empty(), "a folder");
    Check(media_files::FileInside(rec + "/missing.mp4", dirs).empty(), "a missing file");
    Check(media_files::FileInside(a, {}).empty(), "no folders");
    Check(media_files::FileInside(a, {"", (base / "missing").string()}).empty(),
          "unusable folders");

    // The oldest of all the folders.
    const std::vector<std::string> cameras{(base / "a").string(), (base / "b").string()};
    const auto oldest = [&](const fs::path &expected, size_t count) {
        auto found = media_files::FindOldest(cameras);
        return found.size() == count &&
               std::all_of(found.begin(), found.end(), [&](const fs::path &path) {
                   return path.parent_path() / path.stem() == base / expected;
               });
    };
    Check(media_files::FindOldest(cameras).empty(), "nothing recorded");
    Touch(base / "a" / "notes" / "old.mp4");
    Touch(base / "a" / "20250101");
    Check(media_files::FindOldest(cameras).empty(), "only other files");
    Touch(base / "a" / "20260102" / "08" / "20260102_080000.mp4");
    Touch(base / "b" / "20260101" / "09" / "20260101_090000.mp4");
    Touch(base / "b" / "20260101" / "09" / "20260101_090000.jpg");
    Check(oldest("b/20260101/09/20260101_090000", 2), "a recording and its JPEG");
    fs::create_directories(base / "a" / "20260101" / "08");
    Check(oldest("a/20260101/08", 1), "an hour without a recording");
    fs::create_directories(base / "a" / "20251231");
    Check(oldest("a/20251231", 1), "a day without a recording");

    fs::remove_all(base);
    std::cout << (g_failures ? "FAILED: " + std::to_string(g_failures) : "all passed") << std::endl;
    return g_failures ? 1 : 0;
}
