#include "rtc/datachannel/stream_assembler.h"

#include <algorithm>
#include <utility>

#include "common/logging.h"

namespace {

constexpr uint64_t kMaxAssembling = 16 * 1024 * 1024;

constexpr auto kStalledStream = std::chrono::seconds(10);

} // namespace

std::string StreamAssembler::Add(const protocol::Stream &stream) {
    switch (stream.payload_case()) {
        case protocol::Stream::kHeader:
            OnHeader(stream.stream_id(), stream.header());
            return {};
        case protocol::Stream::kChunk:
            OnChunk(stream.stream_id(), stream.chunk());
            return {};
        case protocol::Stream::kTrailer:
            return OnTrailer(stream.stream_id(), stream.trailer());
        default:
            ERROR_PRINT("IPC stream packet without a payload");
            return {};
    }
}

void StreamAssembler::OnHeader(const std::string &stream_id,
                               const protocol::Stream_Header &header) {
    auto now = std::chrono::steady_clock::now();
    uint64_t held = 0;
    for (auto it = assemblies_.begin(); it != assemblies_.end();) {
        if (it->first == stream_id || now - it->second.received_at > kStalledStream) {
            it = assemblies_.erase(it);
        } else {
            held += it->second.total_length;
            ++it;
        }
    }
    if (header.total_length() > kMaxAssembling - held) {
        ERROR_PRINT("Dropping IPC stream %s: %llu bytes, %llu already held", stream_id.c_str(),
                    static_cast<unsigned long long>(header.total_length()),
                    static_cast<unsigned long long>(held));
        return;
    }

    auto &assembly = assemblies_[stream_id];
    assembly.buffer.reserve(header.total_length());
    assembly.total_length = header.total_length();
    assembly.received_at = now;
    DEBUG_PRINT("Receiving stream %s of %zu bytes", stream_id.c_str(),
                static_cast<size_t>(header.total_length()));
}

void StreamAssembler::OnChunk(const std::string &stream_id, const protocol::Stream_Chunk &chunk) {
    auto it = assemblies_.find(stream_id);
    if (it == assemblies_.end()) {
        DEBUG_PRINT("IPC chunk for unknown stream %s", stream_id.c_str());
        return;
    }

    auto &assembly = it->second;
    const auto &data = chunk.data();
    if (chunk.offset() > assembly.total_length ||
        data.size() > assembly.total_length - chunk.offset()) {
        ERROR_PRINT("IPC chunk overruns the declared length of stream %s", stream_id.c_str());
        assemblies_.erase(it);
        return;
    }

    assembly.buffer.resize(std::max<size_t>(assembly.buffer.size(), chunk.offset() + data.size()));
    assembly.buffer.replace(chunk.offset(), data.size(), data);
    assembly.received += data.size();
    assembly.received_at = std::chrono::steady_clock::now();
}

std::string StreamAssembler::OnTrailer(const std::string &stream_id,
                                       const protocol::Stream_Trailer &trailer) {
    auto it = assemblies_.find(stream_id);
    if (it == assemblies_.end()) {
        return {};
    }
    auto assembly = std::move(it->second);
    assemblies_.erase(it);

    if (!trailer.reason().empty()) {
        DEBUG_PRINT("IPC stream %s aborted: %s", stream_id.c_str(), trailer.reason().c_str());
        return {};
    }
    if (assembly.received != assembly.total_length) {
        ERROR_PRINT("IPC stream %s ended with %zu of %zu bytes", stream_id.c_str(),
                    assembly.received, assembly.total_length);
        return {};
    }
    return std::move(assembly.buffer);
}
