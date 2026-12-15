#ifndef COMMON_UTILS_H_
#define COMMON_UTILS_H_

#include <string>
#include <vector>

namespace utils {

bool CreateFolder(const std::string &folder_path);
std::string GenerateUuid();
// The real path if `path` is a file inside one of `dirs`, otherwise empty.
std::string FileInside(const std::string &path, const std::vector<std::string> &dirs);

} // namespace utils

#endif // COMMON_UTILS_H_
