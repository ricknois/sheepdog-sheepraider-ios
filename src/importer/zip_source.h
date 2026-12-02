#pragma once

#include "disc_image.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sdw::importer {

struct ZipEntry {
    std::string name;
    uint16_t compressionMethod = 0; /* 0 = stored, 8 = deflate */
    uint32_t crc32 = 0;
    uint64_t compressedSize = 0;
    uint64_t uncompressedSize = 0;
    uint64_t localHeaderOffset = 0;
    bool isDir = false;
};

/* Minimal streaming ZIP reader backed by zlib (no third-party dependencies). */
class ZipArchive {
public:
    bool Open(const std::string &path, std::string *errOut = nullptr);
    void Close();

    const std::vector<ZipEntry> &Entries() const { return m_entries; }

    /* Streams a single entry directly to destPath while verifying CRC32 and size. */
    bool ExtractEntryToFile(const ZipEntry &entry, const std::string &destPath,
                            const std::atomic<bool> *cancelFlag,
                            std::function<void(uint64_t done, uint64_t total)> onBytes,
                            std::string *errOut = nullptr);

private:
    FileByteReader m_file;
    std::vector<ZipEntry> m_entries;
};

} // namespace sdw::importer
