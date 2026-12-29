#ifndef STREAM_ASSEMBLER_H_
#define STREAM_ASSEMBLER_H_

#include <chrono>
#include <cstddef>
#include <map>
#include <string>

#include "proto/packet.pb.h"

// Joins the chunks of IPC streams. Not thread-safe.
class StreamAssembler {
  public:
    // The whole body, or empty if not complete.
    std::string Add(const protocol::Stream &stream);

  private:
    struct Assembly {
        std::string buffer;
        size_t total_length = 0;
        size_t received = 0;
        std::chrono::steady_clock::time_point received_at;
    };

    void OnHeader(const std::string &stream_id, const protocol::Stream_Header &header);
    void OnChunk(const std::string &stream_id, const protocol::Stream_Chunk &chunk);
    std::string OnTrailer(const std::string &stream_id, const protocol::Stream_Trailer &trailer);

    std::map<std::string, Assembly> assemblies_;
};

#endif // STREAM_ASSEMBLER_H_
