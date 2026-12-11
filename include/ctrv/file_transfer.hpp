#pragma once

#include "ctrv/protocol.hpp"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace ctrv {

class FileTransferSender {
public:
    bool begin(const std::vector<std::string>& paths, const Frame& identity,
               std::uint64_t event_id, std::string& error);
    bool next_frame(Frame& frame, bool& finished, std::string& error);
    void cancel() noexcept;
    bool active() const noexcept { return active_; }
    std::uint64_t event_id() const noexcept { return event_id_; }

private:
    struct Source {
        std::string path;
        std::string name;
        std::uint64_t size = 0;
        std::uint64_t sent = 0;
        std::uint32_t checksum = 0;
        std::ifstream stream;
    };

    Frame identity_;
    std::uint64_t event_id_ = 0;
    std::vector<Source> files_;
    std::size_t current_file_ = 0;
    std::uint32_t chunk_sequence_ = 0;
    bool active_ = false;
    bool manifest_pending_ = false;
    bool done_pending_ = false;
};

class FileTransferReceiver {
public:
    bool begin(const Frame& manifest, const std::string& cache_dir,
               std::uint64_t local_revision, std::string& error);
    bool append(const Frame& chunk, std::string& error);
    bool finish(const Frame& done, std::vector<std::string>& completed_paths,
                bool& should_update_clipboard, std::string& error);
    void cancel() noexcept;
    bool active() const noexcept { return active_; }
    std::uint64_t event_id() const noexcept { return event_id_; }
    std::uint64_t local_revision() const noexcept { return local_revision_; }

private:
    struct Target {
        std::string name;
        std::string temporary_path;
        std::string final_path;
        std::uint64_t expected_size = 0;
        std::uint64_t received_size = 0;
        std::uint32_t checksum = 0;
        std::ofstream stream;
    };

    bool active_ = false;
    std::uint64_t event_id_ = 0;
    std::uint64_t local_revision_ = 0;
    std::uint32_t next_sequence_ = 0;
    std::size_t current_file_ = 0;
    std::vector<Target> files_;
};

} // namespace ctrv
