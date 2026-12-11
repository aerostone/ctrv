#include "ctrv/file_transfer.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <limits>
#include <set>
#include <system_error>

namespace ctrv {
namespace {

constexpr std::size_t kChunkBytes = 1024;
constexpr std::size_t kMaxFiles = 128;

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}
std::uint16_t read_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}
std::uint32_t read_u32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}
std::uint64_t read_u64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) value = (value << 8) | p[i];
    return value;
}

bool safe_name(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.size() > 1024) return false;
    if (name.back() == '.' || name.back() == ' ') return false;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == 0 || c < 32) return false;
    }
    std::string base = name.substr(0, name.find('.'));
    std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") return false;
    if (base.size() == 4 && (base.rfind("COM", 0) == 0 || base.rfind("LPT", 0) == 0) &&
        base[3] >= '1' && base[3] <= '9') return false;
    return true;
}

bool valid_utf8(const std::string& value) {
    std::size_t i = 0;
    while (i < value.size()) {
        const auto first = static_cast<unsigned char>(value[i]);
        if (first <= 0x7F) { ++i; continue; }
        std::size_t count = 0;
        std::uint32_t code = 0;
        if (first >= 0xC2 && first <= 0xDF) { count = 1; code = first & 0x1F; }
        else if (first >= 0xE0 && first <= 0xEF) { count = 2; code = first & 0x0F; }
        else if (first >= 0xF0 && first <= 0xF4) { count = 3; code = first & 0x07; }
        else return false;
        if (i + count >= value.size()) return false;
        for (std::size_t j = 1; j <= count; ++j) {
            const auto next = static_cast<unsigned char>(value[i + j]);
            if ((next & 0xC0) != 0x80) return false;
            code = (code << 6) | (next & 0x3F);
        }
        if ((count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
            code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return false;
        i += count + 1;
    }
    return true;
}

std::string unique_path(const std::filesystem::path& directory, const std::string& name,
                        std::set<std::string>& reserved) {
    auto candidate = directory / std::filesystem::u8path(name);
    if (!std::filesystem::exists(candidate) && reserved.insert(candidate.u8string()).second)
        return candidate.u8string();
    const std::filesystem::path source = std::filesystem::u8path(name);
    for (unsigned int suffix = 1; suffix < std::numeric_limits<unsigned int>::max(); ++suffix) {
        const auto next = directory / (source.stem().u8string() + " (" +
                                      std::to_string(suffix) + ")" + source.extension().u8string());
        if (!std::filesystem::exists(next) && reserved.insert(next.u8string()).second)
            return next.u8string();
    }
    return {};
}

} // namespace

bool FileTransferSender::begin(const std::vector<std::string>& paths, const Frame& identity,
                               std::uint64_t event_id, std::string& error) {
    if (active_) {
        error = "A file transfer is already active";
        return false;
    }
    if (paths.empty() || paths.size() > kMaxFiles) {
        error = "File clipboard list must contain between 1 and 128 files";
        return false;
    }

    files_.clear();
    std::error_code ec;
    for (const auto& value : paths) {
        const auto source_path = std::filesystem::u8path(value);
        const auto source_status = std::filesystem::symlink_status(source_path, ec);
        if (ec || std::filesystem::is_symlink(source_status) ||
            !std::filesystem::is_regular_file(source_status)) {
            error = "Only regular files can be synchronized: " + value;
            files_.clear();
            return false;
        }
        const auto name = source_path.filename().u8string();
        if (!safe_name(name) || !valid_utf8(name) ||
            name.size() > std::numeric_limits<std::uint16_t>::max()) {
            error = "Unsupported file name: " + name;
            files_.clear();
            return false;
        }
        const auto size = std::filesystem::file_size(source_path, ec);
        if (ec) {
            error = "Cannot determine file size: " + value;
            files_.clear();
            return false;
        }
        Source source;
        source.path = value;
        source.name = name;
        source.size = size;
        source.stream.open(source_path, std::ios::binary);
        if (!source.stream) {
            error = "Cannot open source file: " + value;
            files_.clear();
            return false;
        }
        files_.push_back(std::move(source));
    }

    std::vector<std::uint8_t> payload;
    append_u16(payload, static_cast<std::uint16_t>(files_.size()));
    for (const auto& file : files_) {
        append_u16(payload, static_cast<std::uint16_t>(file.name.size()));
        payload.insert(payload.end(), file.name.begin(), file.name.end());
        append_u64(payload, file.size);
    }
    if (payload.size() > kMaxPayloadSize) {
        error = "File manifest exceeds protocol frame size";
        files_.clear();
        return false;
    }

    identity_ = identity;
    identity_.type = MessageType::FileManifest;
    identity_.event_id = event_id;
    identity_.sequence = 0;
    identity_.payload = std::move(payload);
    event_id_ = event_id;
    current_file_ = 0;
    chunk_sequence_ = 0;
    active_ = true;
    manifest_pending_ = true;
    done_pending_ = false;
    return true;
}

bool FileTransferSender::next_frame(Frame& frame, bool& finished, std::string& error) {
    finished = false;
    if (!active_) { finished = true; return true; }
    if (manifest_pending_) {
        frame = identity_;
        manifest_pending_ = false;
        return true;
    }

    while (current_file_ < files_.size() && files_[current_file_].sent == files_[current_file_].size) {
        ++current_file_;
    }
    if (current_file_ < files_.size()) {
        auto& file = files_[current_file_];
        std::vector<std::uint8_t> chunk(kChunkBytes);
        file.stream.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto count = static_cast<std::size_t>(file.stream.gcount());
        if (count == 0 || count > file.size - file.sent) {
            error = "Source file changed or ended during transfer: " + file.path;
            files_.clear();
            active_ = false;
            return false;
        }
        chunk.resize(count);
        file.checksum = crc32(chunk.data(), chunk.size(), file.checksum);
        std::vector<std::uint8_t> payload;
        append_u16(payload, static_cast<std::uint16_t>(current_file_));
        append_u64(payload, file.sent);
        payload.insert(payload.end(), chunk.begin(), chunk.end());
        frame = identity_;
        frame.type = MessageType::FileChunk;
        frame.event_id = event_id_;
        frame.sequence = chunk_sequence_++;
        frame.payload = std::move(payload);
        file.sent += count;
        return true;
    }

    if (done_pending_) {
        std::vector<std::uint8_t> payload;
        append_u16(payload, static_cast<std::uint16_t>(files_.size()));
        for (const auto& file : files_) append_u32(payload, file.checksum);
        frame = identity_;
        frame.type = MessageType::TransferDone;
        frame.event_id = event_id_;
        frame.sequence = chunk_sequence_;
        frame.payload = std::move(payload);
        done_pending_ = false;
        active_ = false;
        files_.clear();
        finished = true;
        return true;
    }

    done_pending_ = true;
    return next_frame(frame, finished, error);
}

void FileTransferSender::cancel() noexcept {
    files_.clear();
    active_ = false;
    manifest_pending_ = false;
    done_pending_ = false;
    current_file_ = 0;
    chunk_sequence_ = 0;
}

bool FileTransferReceiver::begin(const Frame& manifest, const std::string& cache_dir,
                                 std::uint64_t local_revision, std::string& error) {
    cancel();
    if (manifest.type != MessageType::FileManifest || manifest.payload.size() < 2) {
        error = "Invalid file manifest";
        return false;
    }
    const auto* data = manifest.payload.data();
    const auto count = read_u16(data);
    if (count == 0 || count > kMaxFiles) {
        error = "File manifest has an invalid file count";
        return false;
    }

    std::size_t offset = 2;
    std::vector<Target> targets;
    targets.reserve(count);
    const std::filesystem::path directory = std::filesystem::u8path(cache_dir);
    std::error_code ec;
    const std::string transfer_tag = std::to_string(manifest.event_id);
    for (std::uint16_t i = 0; i < count; ++i) {
        if (manifest.payload.size() - offset < 2) { error = "Truncated file manifest"; return false; }
        const auto name_length = read_u16(data + offset);
        offset += 2;
        if (name_length == 0 || manifest.payload.size() - offset < static_cast<std::size_t>(name_length) + 8) {
            error = "Truncated file manifest entry";
            return false;
        }
        const std::string name(reinterpret_cast<const char*>(data + offset), name_length);
        offset += name_length;
        const auto size = read_u64(data + offset);
        offset += 8;
        if (!safe_name(name) || !valid_utf8(name)) {
            error = "Unsafe or invalid UTF-8 file name in manifest";
            return false;
        }
        Target target;
        target.name = name;
        target.expected_size = size;
        target.temporary_path = (directory / (".ctrv-" + transfer_tag + "-" + std::to_string(i) + ".part")).u8string();
        targets.push_back(std::move(target));
    }
    if (offset != manifest.payload.size()) {
        error = "File manifest has trailing bytes";
        return false;
    }

    std::filesystem::create_directories(directory, ec);
    if (ec) {
        error = "Cannot create receive cache: " + ec.message();
        return false;
    }
    std::set<std::string> reserved;
    for (auto& target : targets) {
        target.final_path = unique_path(directory, target.name, reserved);
        if (target.final_path.empty()) {
            error = "Cannot choose a destination file name";
            for (auto& created : targets) {
                if (created.stream.is_open()) created.stream.close();
                if (!created.temporary_path.empty()) std::filesystem::remove(
                    std::filesystem::u8path(created.temporary_path), ec);
            }
            return false;
        }
        target.stream.open(std::filesystem::u8path(target.temporary_path),
                           std::ios::binary | std::ios::trunc);
        if (!target.stream) {
            error = "Cannot create temporary receive file";
            for (auto& created : targets) {
                if (created.stream.is_open()) created.stream.close();
                if (!created.temporary_path.empty()) std::filesystem::remove(
                    std::filesystem::u8path(created.temporary_path), ec);
            }
            return false;
        }
    }

    files_ = std::move(targets);
    event_id_ = manifest.event_id;
    local_revision_ = local_revision;
    current_file_ = 0;
    next_sequence_ = 0;
    active_ = true;
    return true;
}

bool FileTransferReceiver::append(const Frame& chunk, std::string& error) {
    if (!active_ || chunk.type != MessageType::FileChunk || chunk.event_id != event_id_ ||
        chunk.payload.size() < 10) {
        error = "Unexpected file chunk";
        return false;
    }
    if (chunk.sequence < next_sequence_) return true;
    if (chunk.sequence != next_sequence_) {
        error = "File chunk sequence is out of order";
        return false;
    }
    const auto index = read_u16(chunk.payload.data());
    const auto offset = read_u64(chunk.payload.data() + 2);
    if (index >= files_.size()) { error = "File chunk index is out of range"; return false; }
    while (current_file_ < index && files_[current_file_].received_size == files_[current_file_].expected_size) {
        ++current_file_;
    }
    auto& file = files_[index];
    const std::size_t size = chunk.payload.size() - 10;
    if (index != current_file_ || offset != file.received_size ||
        size == 0 || size > file.expected_size - file.received_size) {
        error = "File chunk is out of order or exceeds the declared size";
        return false;
    }
    file.stream.write(reinterpret_cast<const char*>(chunk.payload.data() + 10),
                      static_cast<std::streamsize>(size));
    if (!file.stream) { error = "Cannot write received file data"; return false; }
    file.checksum = crc32(chunk.payload.data() + 10, size, file.checksum);
    file.received_size += size;
    ++next_sequence_;
    return true;
}

bool FileTransferReceiver::finish(const Frame& done, std::vector<std::string>& completed_paths,
                                  bool& should_update_clipboard, std::string& error) {
    should_update_clipboard = false;
    if (!active_ || done.type != MessageType::TransferDone || done.event_id != event_id_ ||
        done.payload.size() != 2 + files_.size() * 4 || read_u16(done.payload.data()) != files_.size()) {
        error = "Invalid file transfer completion";
        return false;
    }
    for (std::size_t i = 0; i < files_.size(); ++i) {
        auto& file = files_[i];
        if (file.received_size != file.expected_size ||
            file.checksum != read_u32(done.payload.data() + 2 + i * 4)) {
            error = "Received file size or checksum does not match";
            cancel();
            return false;
        }
        file.stream.close();
    }

    completed_paths.clear();
    std::vector<std::string> committed;
    for (auto& file : files_) {
        std::error_code ec;
        std::filesystem::rename(std::filesystem::u8path(file.temporary_path),
                                 std::filesystem::u8path(file.final_path), ec);
        if (ec) {
            error = "Cannot finalize received file: " + ec.message();
            cancel();
            for (const auto& path : committed) std::filesystem::remove(std::filesystem::u8path(path), ec);
            return false;
        }
        committed.push_back(file.final_path);
        completed_paths.push_back(file.final_path);
    }
    should_update_clipboard = true;
    active_ = false;
    files_.clear();
    return true;
}

void FileTransferReceiver::cancel() noexcept {
    for (auto& file : files_) {
        if (file.stream.is_open()) file.stream.close();
        std::error_code ec;
        if (!file.temporary_path.empty()) std::filesystem::remove(
            std::filesystem::u8path(file.temporary_path), ec);
    }
    files_.clear();
    active_ = false;
    current_file_ = 0;
    next_sequence_ = 0;
}

} // namespace ctrv
