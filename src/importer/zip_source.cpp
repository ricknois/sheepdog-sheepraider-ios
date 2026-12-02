#include "zip_source.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace sdw::importer {

namespace {

uint16_t ReadLE16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLE32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLE64(const uint8_t *p) {
    return static_cast<uint64_t>(ReadLE32(p)) |
           (static_cast<uint64_t>(ReadLE32(p + 4)) << 32);
}

} // namespace

bool ZipArchive::Open(const std::string &path, std::string *errOut) {
    Close();
    if (!m_file.Open(path, errOut))
        return false;

    const uint64_t fsize = m_file.Size();
    if (fsize < 22) {
        if (errOut)
            *errOut = "File is too small to be a ZIP archive.";
        Close();
        return false;
    }

    /* Search backwards for End of Central Directory (0x06054b50) in last 64 KB + 22 bytes */
    const size_t tailLen = static_cast<size_t>(std::min<uint64_t>(fsize, 65557ULL));
    const uint64_t tailStart = fsize - tailLen;
    std::vector<uint8_t> tail(tailLen);
    if (m_file.ReadAt(tailStart, tail.data(), tailLen) != tailLen) {
        if (errOut)
            *errOut = "Failed to read ZIP trailer.";
        Close();
        return false;
    }

    int eocdIdx = -1;
    for (int i = static_cast<int>(tailLen) - 22; i >= 0; --i) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4B && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            uint16_t commentLen = ReadLE16(tail.data() + i + 20);
            if (static_cast<size_t>(i) + 22 + commentLen == tailLen) {
                eocdIdx = i;
                break;
            }
        }
    }
    if (eocdIdx < 0) {
        if (errOut)
            *errOut = "Invalid ZIP file: End of Central Directory not found.";
        Close();
        return false;
    }

    const uint8_t *eocd = tail.data() + eocdIdx;
    uint64_t cdEntries = ReadLE16(eocd + 10);
    uint64_t cdSize = ReadLE32(eocd + 12);
    uint64_t cdOffset = ReadLE32(eocd + 16);

    /* Optional ZIP64 EOCD locator right before EOCD (20 bytes, sig 0x07064b50) */
    if (eocdIdx >= 20 &&
        ReadLE32(tail.data() + eocdIdx - 20) == 0x07064B50U) {
        uint64_t z64Off = ReadLE64(tail.data() + eocdIdx - 12);
        uint8_t z64[56];
        if (m_file.ReadAt(z64Off, z64, sizeof(z64)) == sizeof(z64) &&
            ReadLE32(z64) == 0x06064B50U) {
            cdEntries = ReadLE64(z64 + 32);
            cdSize = ReadLE64(z64 + 40);
            cdOffset = ReadLE64(z64 + 48);
        }
    }

    if (cdOffset + cdSize > fsize || cdSize > 64 * 1024 * 1024) {
        if (errOut)
            *errOut = "Corrupt ZIP Central Directory.";
        Close();
        return false;
    }

    std::vector<uint8_t> cd(static_cast<size_t>(cdSize));
    if (m_file.ReadAt(cdOffset, cd.data(), cd.size()) != cd.size()) {
        if (errOut)
            *errOut = "Failed to read ZIP Central Directory.";
        Close();
        return false;
    }

    m_entries.reserve(static_cast<size_t>(std::min<uint64_t>(cdEntries, 65536ULL)));
    size_t pos = 0;
    for (uint64_t idx = 0; idx < cdEntries && pos + 46 <= cd.size(); ++idx) {
        const uint8_t *h = cd.data() + pos;
        if (ReadLE32(h) != 0x02014B50U)
            break;
        uint16_t method = ReadLE16(h + 10);
        uint32_t crc = ReadLE32(h + 16);
        uint64_t compSz = ReadLE32(h + 20);
        uint64_t uncompSz = ReadLE32(h + 24);
        uint16_t nameLen = ReadLE16(h + 28);
        uint16_t extraLen = ReadLE16(h + 30);
        uint16_t commentLen = ReadLE16(h + 32);
        uint64_t localOff = ReadLE32(h + 42);

        if (pos + 46 + nameLen + extraLen + commentLen > cd.size())
            break;

        /* Parse ZIP64 extra field (header id 0x0001) if needed */
        const uint8_t *extra = h + 46 + nameLen;
        size_t epos = 0;
        while (epos + 4 <= extraLen) {
            uint16_t eid = ReadLE16(extra + epos);
            uint16_t esz = ReadLE16(extra + epos + 2);
            epos += 4;
            if (epos + esz > extraLen)
                break;
            if (eid == 0x0001) {
                size_t p64 = 0;
                if (uncompSz == 0xFFFFFFFFU && p64 + 8 <= esz) {
                    uncompSz = ReadLE64(extra + epos + p64);
                    p64 += 8;
                }
                if (compSz == 0xFFFFFFFFU && p64 + 8 <= esz) {
                    compSz = ReadLE64(extra + epos + p64);
                    p64 += 8;
                }
                if (localOff == 0xFFFFFFFFU && p64 + 8 <= esz) {
                    localOff = ReadLE64(extra + epos + p64);
                    p64 += 8;
                }
            }
            epos += esz;
        }

        std::string name(reinterpret_cast<const char *>(h + 46), nameLen);
        for (char &c : name) {
            if (c == '\\')
                c = '/';
        }

        ZipEntry e;
        e.name = std::move(name);
        e.compressionMethod = method;
        e.crc32 = crc;
        e.compressedSize = compSz;
        e.uncompressedSize = uncompSz;
        e.localHeaderOffset = localOff;
        e.isDir = (!e.name.empty() && e.name.back() == '/');
        m_entries.push_back(std::move(e));

        pos += 46 + nameLen + extraLen + commentLen;
    }

    return true;
}

void ZipArchive::Close() {
    m_file.Close();
    m_entries.clear();
}

bool ZipArchive::ExtractEntryToFile(const ZipEntry &entry, const std::string &destPath,
                                    const std::atomic<bool> *cancelFlag,
                                    std::function<void(uint64_t done, uint64_t total)> onBytes,
                                    std::string *errOut) {
    if (!m_file.IsOpen()) {
        if (errOut)
            *errOut = "ZIP archive is not open.";
        return false;
    }
    if (entry.compressionMethod != 0 && entry.compressionMethod != 8) {
        if (errOut)
            *errOut = "Unsupported ZIP compression method (" + std::to_string(entry.compressionMethod) +
                      ") for " + entry.name;
        return false;
    }

    uint8_t lfh[30];
    if (m_file.ReadAt(entry.localHeaderOffset, lfh, sizeof(lfh)) != sizeof(lfh) ||
        ReadLE32(lfh) != 0x04034B50U) {
        if (errOut)
            *errOut = "Corrupt ZIP local file header for " + entry.name;
        return false;
    }
    uint16_t lfhNameLen = ReadLE16(lfh + 26);
    uint16_t lfhExtraLen = ReadLE16(lfh + 28);
    uint64_t dataOff = entry.localHeaderOffset + 30ULL + lfhNameLen + lfhExtraLen;

    if (dataOff + entry.compressedSize > m_file.Size()) {
        if (errOut)
            *errOut = "Truncated ZIP entry: " + entry.name;
        return false;
    }

    std::error_code ec;
    fs::path outPath(destPath);
    if (!outPath.parent_path().empty())
        fs::create_directories(outPath.parent_path(), ec);

    FILE *fp = std::fopen(destPath.c_str(), "wb");
    if (!fp) {
        if (errOut)
            *errOut = "Cannot create file: " + destPath;
        return false;
    }

    constexpr size_t kChunk = 256 * 1024;
    std::vector<uint8_t> inBuf(kChunk);
    uLong crc = crc32(0L, Z_NULL, 0);
    uint64_t totalOut = 0;

    if (entry.compressionMethod == 0) {
        uint64_t remaining = entry.uncompressedSize;
        uint64_t curOff = dataOff;
        while (remaining > 0) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                std::fclose(fp);
                if (errOut)
                    *errOut = "Cancelled by user.";
                return false;
            }
            size_t toRead = static_cast<size_t>(std::min<uint64_t>(kChunk, remaining));
            size_t got = m_file.ReadAt(curOff, inBuf.data(), toRead);
            if (got == 0) {
                std::fclose(fp);
                if (errOut)
                    *errOut = "Read error inside ZIP for " + entry.name;
                return false;
            }
            if (std::fwrite(inBuf.data(), 1, got, fp) != got) {
                std::fclose(fp);
                if (errOut)
                    *errOut = "Write error for " + destPath;
                return false;
            }
            crc = crc32(crc, inBuf.data(), static_cast<uInt>(got));
            curOff += got;
            remaining -= got;
            totalOut += got;
            if (onBytes)
                onBytes(totalOut, entry.uncompressedSize);
        }
    } else {
        std::vector<uint8_t> outBuf(kChunk);
        z_stream strm{};
        if (inflateInit2(&strm, -15) != Z_OK) {
            std::fclose(fp);
            if (errOut)
                *errOut = "zlib inflateInit2 failed.";
            return false;
        }
        uint64_t remaining = entry.compressedSize;
        uint64_t curOff = dataOff;
        int ret = Z_OK;
        while (ret != Z_STREAM_END) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                inflateEnd(&strm);
                std::fclose(fp);
                if (errOut)
                    *errOut = "Cancelled by user.";
                return false;
            }
            if (strm.avail_in == 0) {
                if (remaining == 0) {
                    ret = Z_DATA_ERROR;
                    break;
                }
                size_t toRead = static_cast<size_t>(std::min<uint64_t>(kChunk, remaining));
                size_t got = m_file.ReadAt(curOff, inBuf.data(), toRead);
                if (got == 0) {
                    ret = Z_DATA_ERROR;
                    break;
                }
                curOff += got;
                remaining -= got;
                strm.next_in = inBuf.data();
                strm.avail_in = static_cast<uInt>(got);
            }
            strm.next_out = outBuf.data();
            strm.avail_out = static_cast<uInt>(outBuf.size());
            ret = inflate(&strm, Z_NO_FLUSH);
            if (ret != Z_OK && ret != Z_STREAM_END)
                break;
            size_t produced = outBuf.size() - strm.avail_out;
            if (produced > 0) {
                if (std::fwrite(outBuf.data(), 1, produced, fp) != produced) {
                    inflateEnd(&strm);
                    std::fclose(fp);
                    if (errOut)
                        *errOut = "Write error for " + destPath;
                    return false;
                }
                crc = crc32(crc, outBuf.data(), static_cast<uInt>(produced));
                totalOut += produced;
                if (onBytes)
                    onBytes(totalOut, entry.uncompressedSize);
            }
        }
        inflateEnd(&strm);
        if (ret != Z_STREAM_END) {
            std::fclose(fp);
            if (errOut)
                *errOut = "ZIP deflate corruption in " + entry.name;
            return false;
        }
    }

    std::fclose(fp);
    if (totalOut != entry.uncompressedSize || static_cast<uint32_t>(crc) != entry.crc32) {
        if (errOut)
            *errOut = "ZIP CRC32 or size mismatch for " + entry.name;
        return false;
    }
    return true;
}

} // namespace sdw::importer
