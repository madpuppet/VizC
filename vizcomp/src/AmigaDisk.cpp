// AmigaDOS's old file system, which every Kickstart can boot from. A disk is 1760 blocks of 512 bytes, made of big endian
// 32-bit numbers. Files and folders each have a header block, found through the hash of their name in the table of the folder
// they're in. A file's data blocks hold 488 bytes each; its header lists the first 72, and extension blocks 72 more each.
#include "AmigaDisk.h"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <stdexcept>
#include <vector>

namespace {

constexpr int kBlock = 512, kBlocks = 1760, kRoot = 880, kBitmap = 881, kTable = 72, kData = 488;
constexpr uint32_t kHeader = 2, kDataBlock = 8, kList = 16;                         // a block's type, its first number
constexpr uint32_t kRootType = 1, kFolderType = 2, kFileType = static_cast<uint32_t>(-3); // what a header is for, its last

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }

class Disk {
public:
    Disk() : bytes_(kBlock * kBlocks, '\0') {
        std::time_t seconds = std::max<std::time_t>(std::time(nullptr) - 252460800, 0); // since the start of 1978
        date_[0] = static_cast<uint32_t>(seconds / 86400);
        date_[1] = static_cast<uint32_t>(seconds % 86400 / 60);
        date_[2] = static_cast<uint32_t>(seconds % 60 * 50);
        put(kRoot, 12, kTable);
        put(kRoot, 312, 0xffffffff); // the bitmap is right
        put(kRoot, 316, kBitmap);
        date(kRoot, 472);
        date(kRoot, 484);
        header(kRoot, "VizC", 0, kRootType);
        put(kRoot, 4, 0); // only the root doesn't say where it is
    }

    int folder(const std::string& name, int parent) {
        const int b = take();
        header(b, name, parent, kFolderType);
        return b;
    }

    void file(const std::string& name, const std::string& data, int parent) {
        const int first = take();
        header(first, name, parent, kFileType);
        put(first, 324, static_cast<uint32_t>(data.size()));
        int list = first, entries = 0, last = 0;
        uint32_t count = 0;
        for (size_t at = 0; at < data.size(); at += kData) {
            if (entries == kTable) { // the list is full: another one goes on from it
                const int more = take();
                put(more, 0, kList);
                put(more, 4, more);
                put(more, 500, first);
                put(more, 508, kFileType);
                put(list, 504, more);
                list = more;
                entries = 0;
            }
            const int b = take();
            const size_t size = std::min<size_t>(kData, data.size() - at);
            put(b, 0, kDataBlock);
            put(b, 4, first);
            put(b, 8, ++count);
            put(b, 12, static_cast<uint32_t>(size));
            bytes_.replace(b * kBlock + 24, size, data, at, size);
            put(last ? last : first, 16, b); // the one before points at it
            last = b;
            put(list, 24 + (kTable - ++entries) * 4, b); // listed from the end
            put(list, 8, entries);
        }
    }

    std::string finish() {
        for (int b = next_; b < kBlocks + kRoot - 2; ++b) { // the bitmap has a 1 for each free block, from block 2
            const int bit = place(b) - 2, at = 4 + bit / 32 * 4;
            put(kBitmap, at, get(kBitmap * kBlock + at) | 1u << bit % 32);
        }
        for (int b = kRoot; b < next_; ++b) checksum(place(b), b == kBitmap ? 0 : 20);

        // The boot block's code finds dos.library and gives Kickstart the address that starts it.
        static const unsigned char boot[] = {0x43, 0xfa, 0x00, 0x18,  //       lea     name(pc),a1
                                             0x4e, 0xae, 0xff, 0xa0,  //       jsr     -96(a6)         ; FindResident
                                             0x4a, 0x80,              //       tst.l   d0
                                             0x67, 0x0a,              //       beq.s   failed
                                             0x20, 0x40,              //       move.l  d0,a0
                                             0x20, 0x68, 0x00, 0x16,  //       move.l  22(a0),a0       ; its start
                                             0x70, 0x00,              //       moveq   #0,d0
                                             0x4e, 0x75,              //       rts
                                             0x70, 0xff,              // failed: moveq #-1,d0
                                             0x4e, 0x75,              //       rts
                                             'd', 'o', 's', '.', 'l', 'i', 'b', 'r', 'a', 'r', 'y', 0};
        bytes_.replace(0, 3, "DOS");
        put(0, 8, kRoot);
        bytes_.replace(12, sizeof boot, reinterpret_cast<const char*>(boot), sizeof boot);
        uint32_t sum = 0; // with each carry added back
        for (int at = 0; at < 2 * kBlock; at += 4) {
            const uint32_t n = get(at);
            sum += n;
            sum += sum < n;
        }
        put(0, 4, ~sum);
        return bytes_;
    }

private:
    std::string bytes_;
    uint32_t date_[3];
    int next_ = kRoot + 2; // blocks are used from the middle of the disk to its end, then from its start

    static int place(int b) { return b < kBlocks ? b : b - kBlocks + 2; }
    int take() {
        if (next_ == kBlocks + kRoot - 2) throw std::runtime_error("the program doesn't fit on a floppy disk");
        return place(next_++);
    }

    void put(int block, int at, uint32_t n) {
        for (int i = 0; i < 4; ++i) bytes_[block * kBlock + at + i] = static_cast<char>(n >> (24 - 8 * i));
    }
    uint32_t get(int at) const {
        uint32_t n = 0;
        for (int i = 0; i < 4; ++i) n = n << 8 | static_cast<unsigned char>(bytes_[at + i]);
        return n;
    }
    void date(int b, int at) {
        for (int i = 0; i < 3; ++i) put(b, at + i * 4, date_[i]);
    }
    void checksum(int b, int at) { // makes the block's numbers add up to 0
        uint32_t sum = 0;
        for (int i = 0; i < kBlock; i += 4) sum += get(b * kBlock + i);
        put(b, at, 0 - sum);
    }

    void header(int b, const std::string& name, int parent, uint32_t type) {
        put(b, 0, kHeader);
        put(b, 4, b);
        date(b, 420);
        bytes_[b * kBlock + 432] = static_cast<char>(name.size());
        bytes_.replace(b * kBlock + 433, name.size(), name);
        put(b, 500, parent);
        put(b, 508, type);
        if (!parent) return;
        uint32_t hash = static_cast<uint32_t>(name.size());
        for (char c : name) hash = (hash * 13 + static_cast<unsigned char>(upper(c))) & 0x7ff;
        const int entry = 24 + static_cast<int>(hash % kTable) * 4;
        put(b, 496, get(parent * kBlock + entry)); // the next with the same hash
        put(parent, entry, b);
    }
};

} // namespace

std::string amigaDisk(const std::string& program, std::string name) {
    // A name AmigaDOS can't have, or that the folder s needs, becomes "program".
    const bool plain = std::all_of(name.begin(), name.end(), [](char c) { return c >= ' ' && c <= '~'; });
    if (!plain || name.empty() || name.size() > 30 || name == "s" || name == "S") name = "program";
    Disk disk;
    disk.file("startup-sequence", "\"" + name + "\"\n", disk.folder("s", kRoot));
    disk.file(name, program, kRoot);
    return disk.finish();
}
