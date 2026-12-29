#ifndef RECORDER_MEDIA_FILES_H_
#define RECORDER_MEDIA_FILES_H_

#include <cstdint>
#include <string>
#include <vector>

namespace media_files {

// Recordings are in <root>/<date>/<hour>/<YYYYMMDD_HHMMSS>.<extension>. This one starts now.
std::string NewFilePath(const std::string &root, const std::string &extension);
bool CreateFolder(const std::string &folder_path);
// The real path if `path` is a file inside one of `folders`, otherwise empty.
std::string FileInside(const std::string &path, const std::vector<std::string> &folders);

// These search all the folders, e.g. one for each camera.
std::string FindLatestCompleteFile(const std::vector<std::string> &folders,
                                   const std::string &extension);
std::string FindFilesFromDatetime(const std::vector<std::string> &folders,
                                  const std::string &datetime);
// The ones before this file, newest first.
std::vector<std::string> FindOlderFiles(const std::vector<std::string> &folders,
                                        const std::string &file_path, size_t count);
// The oldest recording and its JPEG, or the oldest folder without one.
std::vector<std::string> FindOldest(const std::vector<std::string> &folders);

uint32_t GetVideoDuration(const std::string &file_path);
std::string GetThumbnailBase64(const std::string &file_path, int scale_denom = 8, int quality = 75);

} // namespace media_files

#endif // RECORDER_MEDIA_FILES_H_
