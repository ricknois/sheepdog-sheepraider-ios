#include "wise_extract.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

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

std::string ToLowerAscii(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/* Locate end of PE sections (start of PE overlay where Wise data begins). */
bool FindPeOverlayOffset(ByteReader &reader, uint64_t &overlayOut) {
    uint8_t dos[64];
    if (reader.ReadAt(0, dos, sizeof(dos)) != sizeof(dos))
        return false;
    if (dos[0] != 'M' || dos[1] != 'Z')
        return false;

    uint32_t peOff = ReadLE32(dos + 0x3C);
    uint8_t coff[24];
    if (reader.ReadAt(peOff, coff, sizeof(coff)) != sizeof(coff))
        return false;
    if (std::memcmp(coff, "PE\0\0", 4) != 0)
        return false;

    uint16_t numSections = ReadLE16(coff + 6);
    uint16_t optSize = ReadLE16(coff + 20);
    uint64_t secTable = static_cast<uint64_t>(peOff) + 24ULL + optSize;

    uint64_t maxEnd = secTable + static_cast<uint64_t>(numSections) * 40ULL;
    for (uint16_t i = 0; i < numSections; ++i) {
        uint8_t sec[40];
        if (reader.ReadAt(secTable + static_cast<uint64_t>(i) * 40ULL, sec, sizeof(sec)) != sizeof(sec))
            return false;
        uint32_t rawSize = ReadLE32(sec + 16);
        uint32_t rawPtr = ReadLE32(sec + 20);
        uint64_t end = static_cast<uint64_t>(rawPtr) + rawSize;
        if (end > maxEnd)
            maxEnd = end;
    }
    overlayOut = maxEnd;
    return maxEnd < reader.Size();
}

/* Attempt raw deflate decompression from a memory buffer. */
bool TryInflateBuffer(const uint8_t *src, size_t srcLen, std::vector<uint8_t> &out,
                      size_t *consumedOut, size_t maxOutBytes) {
    z_stream strm{};
    if (inflateInit2(&strm, -15) != Z_OK)
        return false;

    out.clear();
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(src));
    strm.avail_in = static_cast<uInt>(srcLen);

    uint8_t chunk[32768];
    int ret = Z_OK;
    while (ret == Z_OK) {
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        ret = inflate(&strm, Z_NO_FLUSH);
        size_t produced = sizeof(chunk) - strm.avail_out;
        if (produced > 0) {
            if (out.size() + produced > maxOutBytes) {
                inflateEnd(&strm);
                return false;
            }
            out.insert(out.end(), chunk, chunk + produced);
        }
    }
    size_t consumed = srcLen - strm.avail_in;
    inflateEnd(&strm);
    if (ret != Z_STREAM_END)
        return false;
    if (consumedOut)
        *consumedOut = consumed;
    return true;
}

/* Stream raw deflate from ByteReader directly to a FILE*, verifying size and CRC32. */
bool InflateStreamToFile(ByteReader &reader, uint64_t offset, uint64_t maxCompLen,
                         uint32_t expectedSize, uint32_t expectedCrc,
                         const fs::path &destPath, uint64_t &bytesOut, std::string &errOut) {
    z_stream strm{};
    if (inflateInit2(&strm, -15) != Z_OK) {
        errOut = "zlib inflateInit2 failed";
        return false;
    }

    std::error_code ec;
    fs::create_directories(destPath.parent_path(), ec);
    FILE *fp = std::fopen(destPath.string().c_str(), "wb");
    if (!fp) {
        inflateEnd(&strm);
        errOut = "Cannot create output file: " + destPath.string();
        return false;
    }

    uint8_t inBuf[65536];
    uint8_t outBuf[65536];
    uint64_t remaining = maxCompLen;
    uint64_t curOff = offset;
    uint64_t totalOut = 0;
    uLong crc = crc32(0L, Z_NULL, 0);
    int ret = Z_OK;

    while (ret != Z_STREAM_END) {
        if (strm.avail_in == 0) {
            if (remaining == 0) {
                ret = Z_DATA_ERROR;
                break;
            }
            size_t toRead = static_cast<size_t>(std::min<uint64_t>(sizeof(inBuf), remaining));
            size_t got = reader.ReadAt(curOff, inBuf, toRead);
            if (got == 0) {
                ret = Z_DATA_ERROR;
                break;
            }
            curOff += got;
            remaining -= got;
            strm.next_in = inBuf;
            strm.avail_in = static_cast<uInt>(got);
        }

        strm.next_out = outBuf;
        strm.avail_out = sizeof(outBuf);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END)
            break;

        size_t produced = sizeof(outBuf) - strm.avail_out;
        if (produced > 0) {
            if (std::fwrite(outBuf, 1, produced, fp) != produced) {
                std::fclose(fp);
                inflateEnd(&strm);
                errOut = "Write error on: " + destPath.string();
                return false;
            }
            crc = crc32(crc, outBuf, static_cast<uInt>(produced));
            totalOut += produced;
        }
    }

    std::fclose(fp);
    inflateEnd(&strm);

    if (ret != Z_STREAM_END) {
        errOut = "Deflate corruption while extracting: " + destPath.string();
        return false;
    }
    if (totalOut != expectedSize) {
        errOut = "Size mismatch on " + destPath.string() +
                 " (got " + std::to_string(totalOut) + ", expected " + std::to_string(expectedSize) + ")";
        return false;
    }
    if (static_cast<uint32_t>(crc) != expectedCrc) {
        errOut = "CRC32 mismatch on " + destPath.string();
        return false;
    }

    bytesOut = totalOut;
    return true;
}

/* Inflate stream into memory only to verify size and CRC32 (used to locate base offset). */
bool VerifyStreamAt(ByteReader &reader, uint64_t offset, uint64_t maxCompLen,
                    uint32_t expectedSize, uint32_t expectedCrc) {
    if (offset + maxCompLen > reader.Size() || maxCompLen == 0)
        return false;

    z_stream strm{};
    if (inflateInit2(&strm, -15) != Z_OK)
        return false;

    uint8_t inBuf[32768];
    uint8_t outBuf[32768];
    uint64_t remaining = maxCompLen;
    uint64_t curOff = offset;
    uint64_t totalOut = 0;
    uLong crc = crc32(0L, Z_NULL, 0);
    int ret = Z_OK;

    while (ret != Z_STREAM_END) {
        if (strm.avail_in == 0) {
            if (remaining == 0) {
                ret = Z_DATA_ERROR;
                break;
            }
            size_t toRead = static_cast<size_t>(std::min<uint64_t>(sizeof(inBuf), remaining));
            size_t got = reader.ReadAt(curOff, inBuf, toRead);
            if (got == 0) {
                ret = Z_DATA_ERROR;
                break;
            }
            curOff += got;
            remaining -= got;
            strm.next_in = inBuf;
            strm.avail_in = static_cast<uInt>(got);
        }
        strm.next_out = outBuf;
        strm.avail_out = sizeof(outBuf);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END)
            break;
        size_t produced = sizeof(outBuf) - strm.avail_out;
        if (produced > 0) {
            totalOut += produced;
            if (totalOut > expectedSize) {
                ret = Z_DATA_ERROR;
                break;
            }
            crc = crc32(crc, outBuf, static_cast<uInt>(produced));
        }
    }

    inflateEnd(&strm);
    return ret == Z_STREAM_END && totalOut == expectedSize &&
           static_cast<uint32_t>(crc) == expectedCrc;
}

struct WiseFileEntry {
    std::string relPath; /* normalized forward-slash relative path */
    uint32_t deflateStart = 0;
    uint32_t deflateEnd = 0;
    uint32_t uncompressedSize = 0;
    uint32_t crc32 = 0;
};

/* Parse WiseScript for all %MAINDIR%\... file records. */
std::vector<WiseFileEntry> ParseWiseScript(const std::vector<uint8_t> &script, uint64_t fileSize) {
    static const char kNeedle[] = "%MAINDIR%\\";
    constexpr size_t kNeedleLen = sizeof(kNeedle) - 1;

    std::vector<WiseFileEntry> entries;
    size_t pos = 0;
    while (pos + kNeedleLen < script.size()) {
        const uint8_t *found = static_cast<const uint8_t *>(
            std::memchr(script.data() + pos, '%', script.size() - pos));
        if (!found)
            break;
        size_t p = static_cast<size_t>(found - script.data());
        if (p + kNeedleLen >= script.size() ||
            std::memcmp(script.data() + p, kNeedle, kNeedleLen) != 0) {
            pos = p + 1;
            continue;
        }
        const uint8_t *nul = static_cast<const uint8_t *>(
            std::memchr(script.data() + p, 0, script.size() - p));
        if (!nul)
            break;
        size_t endStr = static_cast<size_t>(nul - script.data());
        pos = endStr + 1;

        if (p < 40)
            continue;

        uint32_t dstart = ReadLE32(script.data() + p - 40);
        uint32_t dend = ReadLE32(script.data() + p - 36);
        uint32_t usize = ReadLE32(script.data() + p - 28);
        uint32_t crc = ReadLE32(script.data() + p - 4);

        if (dend <= dstart || usize == 0 || dend >= fileSize)
            continue;

        std::string rel(reinterpret_cast<const char *>(script.data() + p + kNeedleLen),
                        endStr - (p + kNeedleLen));
        /* Normalize backslashes and reject path traversal */
        for (char &c : rel) {
            if (c == '\\')
                c = '/';
        }
        if (rel.empty() || rel.find("..") != std::string::npos || rel.front() == '/')
            continue;

        WiseFileEntry e;
        e.relPath = std::move(rel);
        e.deflateStart = dstart;
        e.deflateEnd = dend;
        e.uncompressedSize = usize;
        e.crc32 = crc;
        entries.push_back(std::move(e));
    }
    return entries;
}

bool IsGameDataPath(const std::string &relPath) {
    std::string low = ToLowerAscii(relPath);
    return low.rfind("levels/", 0) == 0 ||
           low.rfind("musics/", 0) == 0 ||
           low.rfind("voices/", 0) == 0 ||
           low.rfind("references/", 0) == 0 ||
           low.rfind("bonus/", 0) == 0;
}

/* Find the WiseScript deflate stream in the first ~256 KB after PE overlay. */
bool FindWiseScript(ByteReader &reader, uint64_t overlayOff,
                    std::vector<uint8_t> &scriptOut, uint64_t &scriptEndOut) {
    constexpr size_t kScanWindow = 262144;
    size_t readLen = static_cast<size_t>(std::min<uint64_t>(kScanWindow, reader.Size() - overlayOff));
    std::vector<uint8_t> buf(readLen);
    if (reader.ReadAt(overlayOff, buf.data(), readLen) != readLen)
        return false;

    std::vector<uint8_t> inflated;
    for (size_t off = 0; off + 16 < readLen; ++off) {
        size_t consumed = 0;
        if (!TryInflateBuffer(buf.data() + off, readLen - off, inflated, &consumed, 4 * 1024 * 1024))
            continue;
        if (inflated.size() < 1024 || off + consumed + 4 > readLen)
            continue;
        uint32_t expectedCrc = ReadLE32(buf.data() + off + consumed);
        uLong gotCrc = crc32(0L, inflated.data(), static_cast<uInt>(inflated.size()));
        if (static_cast<uint32_t>(gotCrc) != expectedCrc)
            continue;

        /* Check if this stream is the WiseScript (contains "%MAINDIR%\\") */
        static const char kMarker[] = "%MAINDIR%\\";
        auto it = std::search(inflated.begin(), inflated.end(),
                              kMarker, kMarker + sizeof(kMarker) - 1);
        if (it != inflated.end()) {
            scriptOut = std::move(inflated);
            scriptEndOut = overlayOff + off + consumed + 4;
            return true;
        }
    }
    return false;
}

/* Locate the base offset added to WiseScript's deflate_start values.
 * Walks deflate streams sequentially after the WiseScript and tests each boundary as a candidate base,
 * with a fallback byte-scan around the expected region. */
bool FindWiseDataBase(ByteReader &reader, uint64_t afterScriptOff,
                      const WiseFileEntry &probe, uint64_t &baseOut) {
    /* Method 1: walk consecutive bootstrap deflate+CRC32 streams after WiseScript.
     * In Wise installers, the data base is right at the start of one of the bootstrap streams
     * (typically 4..10 streams after WiseScript, within 256 KB). */
    constexpr size_t kBootWindow = 512 * 1024;
    size_t readLen = static_cast<size_t>(std::min<uint64_t>(kBootWindow, reader.Size() - afterScriptOff));
    std::vector<uint8_t> buf(readLen);
    if (reader.ReadAt(afterScriptOff, buf.data(), readLen) == readLen) {
        size_t pos = 0;
        std::vector<uint8_t> tmp;
        for (int step = 0; step < 32 && pos + 8 < readLen; ++step) {
            uint64_t candidateBase = afterScriptOff + pos;
            if (VerifyStreamAt(reader, candidateBase + probe.deflateStart,
                               probe.deflateEnd - probe.deflateStart,
                               probe.uncompressedSize, probe.crc32)) {
                baseOut = candidateBase;
                return true;
            }
            size_t consumed = 0;
            bool ok = TryInflateBuffer(buf.data() + pos, readLen - pos, tmp, &consumed, 4 * 1024 * 1024);
            if (ok && pos + consumed + 4 <= readLen) {
                uint32_t fileCrc = ReadLE32(buf.data() + pos + consumed);
                uLong gotCrc = crc32(0L, tmp.data(), static_cast<uInt>(tmp.size()));
                if (static_cast<uint32_t>(gotCrc) == fileCrc) {
                    pos += consumed + 4;
                    continue;
                }
            }
            break;
        }
    }

    /* Method 2: scan for the probe stream's trailing 4-byte CRC32 inside the file.
     * In Wise, every file entry's compressed block ends with its 4-byte uncompressed CRC32 at
     * base + deflateEnd - 4! Searching for probe.crc32 gives exact base candidates in milliseconds. */
    uint8_t crcBytes[4] = {
        static_cast<uint8_t>(probe.crc32 & 0xFF),
        static_cast<uint8_t>((probe.crc32 >> 8) & 0xFF),
        static_cast<uint8_t>((probe.crc32 >> 16) & 0xFF),
        static_cast<uint8_t>((probe.crc32 >> 24) & 0xFF),
    };
    const uint64_t scanLimit = std::min<uint64_t>(reader.Size(), afterScriptOff + probe.deflateEnd + 2 * 1024 * 1024);
    uint64_t scanStart = afterScriptOff + probe.deflateEnd - 4;
    if (scanStart < afterScriptOff)
        scanStart = afterScriptOff;

    std::vector<uint8_t> chunk(131072);
    for (uint64_t pos = scanStart; pos < scanLimit; ) {
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(chunk.size(), scanLimit - pos));
        size_t got = reader.ReadAt(pos, chunk.data(), toRead);
        if (got < 4)
            break;
        for (size_t i = 0; i + 4 <= got; ++i) {
            if (std::memcmp(chunk.data() + i, crcBytes, 4) == 0) {
                uint64_t crcPos = pos + i;
                if (crcPos + 4 >= probe.deflateEnd) {
                    uint64_t candidateBase = crcPos + 4 - probe.deflateEnd;
                    if (candidateBase >= afterScriptOff &&
                        VerifyStreamAt(reader, candidateBase + probe.deflateStart,
                                       probe.deflateEnd - probe.deflateStart,
                                       probe.uncompressedSize, probe.crc32)) {
                        baseOut = candidateBase;
                        return true;
                    }
                }
            }
        }
        if (got < chunk.size())
            break;
        pos += got - 3; /* overlap 3 bytes for boundary matches */
    }

    return false;
}

} // namespace

WiseExtractResult WiseExtract(ByteReader &reader, const WiseExtractOptions &opts) {
    WiseExtractResult res;

    uint64_t overlayOff = 0;
    if (!FindPeOverlayOffset(reader, overlayOff)) {
        res.error = "Input is not a valid PE executable with installer overlay.";
        return res;
    }

    std::vector<uint8_t> script;
    uint64_t afterScriptOff = 0;
    if (!FindWiseScript(reader, overlayOff, script, afterScriptOff)) {
        res.error = "Could not locate Wise installer script inside setup.exe.";
        return res;
    }

    std::vector<WiseFileEntry> allEntries = ParseWiseScript(script, reader.Size());
    if (allEntries.empty()) {
        res.error = "No file entries found inside Wise installer script.";
        return res;
    }

    /* Select files to extract */
    std::vector<WiseFileEntry> selected;
    selected.reserve(allEntries.size());
    for (const auto &e : allEntries) {
        if (!opts.gameDataOnly || IsGameDataPath(e.relPath))
            selected.push_back(e);
        else
            res.filesSkipped++;
    }
    if (selected.empty()) {
        res.error = "Wise installer contains no Sheep, Dog 'n' Wolf game data files.";
        return res;
    }

    /* Pick the smallest entry as a fast probe to locate the base offset */
    const WiseFileEntry *probe = &selected[0];
    for (const auto &e : selected) {
        if (e.uncompressedSize < probe->uncompressedSize && e.uncompressedSize >= 64)
            probe = &e;
    }

    uint64_t dataBase = 0;
    if (!FindWiseDataBase(reader, afterScriptOff, *probe, dataBase)) {
        res.error = "Could not align Wise installer data offset.";
        return res;
    }

    /* Extract in ascending offset order for optimal sequential disc/file reads */
    std::sort(selected.begin(), selected.end(), [](const WiseFileEntry &a, const WiseFileEntry &b) {
        return a.deflateStart < b.deflateStart;
    });

    WiseProgress prog;
    prog.filesTotal = static_cast<int>(selected.size());

    fs::path outRoot(opts.outputDir);
    for (size_t i = 0; i < selected.size(); ++i) {
        if (opts.cancelFlag && opts.cancelFlag->load(std::memory_order_relaxed)) {
            res.cancelled = true;
            res.error = "Cancelled by user.";
            return res;
        }

        const auto &e = selected[i];
        prog.filesDone = static_cast<int>(i);
        prog.currentFile = e.relPath;
        if (opts.onProgress)
            opts.onProgress(prog);

        uint64_t compOff = dataBase + e.deflateStart;
        uint64_t compLen = e.deflateEnd - e.deflateStart;
        if (compOff + compLen > reader.Size()) {
            res.error = "Truncated installer while reading: " + e.relPath;
            return res;
        }

        uint64_t written = 0;
        if (!InflateStreamToFile(reader, compOff, compLen, e.uncompressedSize, e.crc32,
                                 outRoot / e.relPath, written, res.error)) {
            return res;
        }
        res.filesExtracted++;
        res.bytesWritten += written;
    }

    prog.filesDone = prog.filesTotal;
    prog.currentFile.clear();
    if (opts.onProgress)
        opts.onProgress(prog);

    res.ok = true;
    return res;
}

} // namespace sdw::importer
