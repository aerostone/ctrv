#include "ctrv/file_transfer.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::string read_all(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

int main() {
    const auto root = fs::temp_directory_path() / fs::u8path("ctrv-file-transfer-test");
    fs::remove_all(root);
    fs::create_directories(root / "source-a");
    fs::create_directories(root / "source-b");
    fs::create_directories(root / "cache");
    const std::string payload(30017, '\0');
    std::string content = payload;
    for (std::size_t i = 0; i < content.size(); ++i) content[i] = static_cast<char>((i * 31) & 0xFF);
    {
        std::ofstream first(root / "source-a" / "same.bin", std::ios::binary);
        first.write(content.data(), static_cast<std::streamsize>(content.size()));
        std::ofstream second(root / "source-b" / "same.bin", std::ios::binary);
        second << "second";
        std::ofstream empty(root / "source-b" / "empty.dat", std::ios::binary);
    }

    ctrv::Frame identity;
    identity.device_id[0] = 9;
    ctrv::FileTransferSender sender;
    std::string error;
    const std::vector<std::string> sources = {
        (root / "source-a" / "same.bin").u8string(),
        (root / "source-b" / "same.bin").u8string(),
        (root / "source-b" / "empty.dat").u8string(),
    };
    assert(sender.begin(sources, identity, 77, error));

    ctrv::FileTransferReceiver receiver;
    bool have_manifest = false;
    bool finished = false;
    while (!finished) {
        ctrv::Frame frame;
        assert(sender.next_frame(frame, finished, error));
        if (frame.type == ctrv::MessageType::FileManifest) {
            assert(receiver.begin(frame, (root / "cache").u8string(), 5, error));
            have_manifest = true;
        } else if (frame.type == ctrv::MessageType::FileChunk) {
            assert(receiver.append(frame, error));
        } else if (frame.type == ctrv::MessageType::TransferDone) {
            std::vector<std::string> received;
            bool update_clipboard = false;
            assert(receiver.finish(frame, received, update_clipboard, error));
            assert(update_clipboard && received.size() == sources.size());
            assert(read_all(fs::u8path(received[0])) == content);
            assert(read_all(fs::u8path(received[1])) == "second");
            assert(read_all(fs::u8path(received[2])).empty());
            assert(received[0] != received[1]);
        }
    }
    assert(have_manifest);
    fs::remove_all(root);
    return 0;
}
