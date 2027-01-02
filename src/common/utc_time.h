#ifndef COMMON_UTC_TIME_H_
#define COMMON_UTC_TIME_H_

#include <chrono>
#include <cstdint>

inline int64_t UtcMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

#endif // COMMON_UTC_TIME_H_
