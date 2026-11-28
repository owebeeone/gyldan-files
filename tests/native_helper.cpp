#include "native_helper_config.h"
#include <fstream>
#include <gyldan/files/files.h>
#include <iostream>
#include <thread>
namespace f = gyldan::files;
namespace b = gyldan::base;

int main(int argc, char **argv) {
    configure_native_helper();
    try {
        if (argc < 3) {
            return 90;
        }
        const std::string action = argv[1];
        if (action == "append-log") {
            auto output = f::AppendFile::open(f::FolderPath::from_native(argv[2]),
                                              f::FileName::from_native("concurrent.log"));
            const auto process = std::to_string(f::detail::NativeOperations::process_number());
            std::cout << "ready" << std::endl;
            std::string start;
            std::getline(std::cin, start);
            for (unsigned entry = 0; entry < 200; ++entry) {
                const auto prefix = process + ":" + std::to_string(entry) + ":";
                output.write(prefix + std::string(8192, static_cast<char>('a' + entry % 26)) +
                             "\n");
            }
            return 0;
        }
        if (action == "boot") {
            auto id = f::SystemBoot::current();
            std::ofstream out(argv[2], std::ios::binary);
            for (auto byte : id.bytes()) {
                out.put(static_cast<char>(byte));
            }
            return out ? 0 : 91;
        }
        f::DiskFolders folders;
        auto folder = folders.open(f::FolderPath::from_native(argv[2]));
        const auto name = f::FileName::from_native("shared");
        if (action == "lock" || action == "shared" || action == "read-shared") {
            f::DiskLock::name_type key(folder, name);
            f::DiskLock lock(
                key, f::LockOptions{.hold = action == "lock" ? f::LockHold::alone
                                                             : f::LockHold::shared,
                                    .offset = b::ByteOffset::at(argc == 4 ? std::stoull(argv[3]) : 0),
                                    .access = action == "read-shared" ? f::FileAccess::read_only
                                                                       : f::FileAccess::read_write});
            std::cout << "held" << std::endl;
            std::string input;
            std::getline(std::cin, input);
            return 0;
        }
        auto file = folder.open(name);
        if (action == "map-write") {
            auto mapping =
                f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
            mapping.base()[100] = std::byte{0x5a};
            mapping.make_durable();
            return 0;
        }
        if (action == "protect") {
            auto mapping =
                f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
            mapping.make_read_only();
            mapping.base()[100] = std::byte{0x5a};
            return 92;
        }
        if (action == "readonly") {
            auto mapping =
                f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_only);
            mapping.base()[100] = std::byte{0x5a};
            return 92;
        }
        if (action == "prepare") {
            return 93;
        }
        return 94;
    } catch (const f::LockBusy &) {
        return 23;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 95;
    }
}
