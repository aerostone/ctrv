#include "ctrv/file_transfer.hpp"

#include "test_check.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::string read_all(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

int main() {
    std::cerr << "create files" << std::endl;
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
    std::cerr << "begin sender" << std::endl;
    CHECK(sender.begin(sources, identity, 77, error));
    std::cerr << "sender ready" << std::endl;

    ctrv::FileTransferReceiver receiver;
    bool have_manifest = false;
    bool finished = false;
    for (std::size_t iteration = 0; !finished; ++iteration) {
        CHECK(iteration < 1000);
        ctrv::Frame frame;
        std::cerr << "request frame " << iteration << std::endl;
        CHECK(sender.next_frame(frame, finished, error));
        std::cerr << "frame " << iteration << " type " << static_cast<int>(frame.type)
                  << " sequence " << frame.sequence << std::endl;
        if (frame.type == ctrv::MessageType::FileManifest) {
            std::cerr << "begin receiver" << std::endl;
            CHECK(receiver.begin(frame, (root / "cache").u8string(), 5, error));
            std::cerr << "receiver ready" << std::endl;
            have_manifest = true;
        } else if (frame.type == ctrv::MessageType::FileChunk) {
            CHECK(receiver.append(frame, error));
        } else if (frame.type == ctrv::MessageType::TransferDone) {
            std::cerr << "finish receiver" << std::endl;
            std::vector<std::string> received;
            bool update_clipboard = false;
            CHECK(receiver.finish(frame, received, update_clipboard, error));
            std::cerr << "receiver finished" << std::endl;
            CHECK(update_clipboard && received.size() == sources.size());
            std::cerr << "read first" << std::endl;
            CHECK(read_all(fs::u8path(received[0])) == content);
            std::cerr << "read second" << std::endl;
            CHECK(read_all(fs::u8path(received[1])) == "second");
            std::cerr << "read third" << std::endl;
            CHECK(read_all(fs::u8path(received[2])).empty());
            std::cerr << "all files read" << std::endl;
            CHECK(received[0] != received[1]);
        }
    }
    CHECK(have_manifest);
    fs::remove_all(root);
    return 0;
}
