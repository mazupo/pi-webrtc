#include "common/utils.h"

#include <algorithm>
#include <filesystem>
#include <iostream>

#include <uuid/uuid.h>

#include "common/logging.h"

namespace fs = std::filesystem;

namespace utils {

bool CreateFolder(const std::string &folder_path) {
    if (folder_path.empty()) {
        return false;
    }

    try {
        fs::create_directories(fs::path(folder_path).parent_path());
        fs::create_directory(folder_path);
        DEBUG_PRINT("Directory created: %s", folder_path.c_str());
        return true;
    } catch (const fs::filesystem_error &e) {
        std::cerr << "Failed to create directory: " << folder_path << std::endl;
        std::cerr << e.what() << std::endl;
        return false;
    }
}

std::string GenerateUuid() {
    uuid_t uuid;
    char uuid_str[37];
    uuid_generate(uuid);
    uuid_unparse(uuid, uuid_str);
    return std::string(uuid_str);
}

std::string FileInside(const std::string &path, const std::vector<std::string> &dirs) {
    std::error_code ec;
    auto file = fs::canonical(path, ec);
    if (ec || !fs::is_regular_file(file, ec)) {
        return "";
    }
    for (const auto &dir : dirs) {
        if (dir.empty()) {
            continue;
        }
        auto root = fs::canonical(dir, ec);
        if (ec) {
            continue;
        }
        // Compare whole folder names, so /rec does not match /rec2.
        auto root_end = std::mismatch(root.begin(), root.end(), file.begin(), file.end()).first;
        if (root_end == root.end()) {
            return file.string();
        }
    }
    return "";
}

} // namespace utils
