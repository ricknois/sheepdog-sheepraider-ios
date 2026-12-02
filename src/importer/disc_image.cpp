#include "disc_image.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace sdw::importer {

namespace {

std::string ToLowerAscii(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool Seek64(FILE *fp, uint64_t offset) {
#if defined(_WIN32)
    return _fseeki64(fp, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
    return fseeko(fp, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

uint64_t Tell64(FILE *fp) {
#if defined(_WIN32)
    __int64 pos = _ftelli64(fp);
    return pos < 0 ? 0 : static_cast<uint64_t>(pos);
#else
    off_t pos = ftello(fp);
    return pos < 0 ? 0 : static_cast<uint64_t>(pos);
#endif
}

bool HasCd001At(const uint8_t sector[2048]) {
    return sector[0] == 0x01 && std::memcmp(sector + 1, "CD001", 5) == 0;
}

bool HasRawSync(const uint8_t header[16]) {
    static const uint8_t kSync[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    return std::memcmp(header, kSync, 12) == 0;
}

} // namespace

FileByteReader::~FileByteReader() {
    Close();
}

bool FileByteReader::Open(const std::string &path, std::string *errOut) {
    Close();
    FILE *fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        if (errOut)
            *errOut = "Cannot open file: " + path;
        return false;
    }
#if defined(_WIN32)
    if (_fseeki64(fp, 0, SEEK_END) != 0)
#else
    if (fseeko(fp, 0, SEEK_END) != 0)
#endif
    {
        std::fclose(fp);
        if (errOut)
            *errOut = "Cannot determine file size: " + path;
        return false;
    }
    m_size = Tell64(fp);
    Seek64(fp, 0);
    m_fp = fp;
    return true;
}

void FileByteReader::Close() {
    if (m_fp) {
        std::fclose(static_cast<FILE *>(m_fp));
        m_fp = nullptr;
    }
    m_size = 0;
}

size_t FileByteReader::ReadAt(uint64_t offset, void *dst, size_t len) {
    if (!m_fp || offset >= m_size || len == 0)
        return 0;
    uint64_t avail = m_size - offset;
    if (len > avail)
        len = static_cast<size_t>(avail);
    FILE *fp = static_cast<FILE *>(m_fp);
    if (!Seek64(fp, offset))
        return 0;
    return std::fread(dst, 1, len, fp);
}

std::string DiscImage::ResolveDescriptorPath(const std::string &path, std::string *errOut) {
    fs::path p(path);
    std::string ext = ToLowerAscii(p.extension().string());

    if (ext == ".mds") {
        /* Alcohol 120%: look for sibling .mdf (case-insensitive) */
        fs::path mdf = p;
        mdf.replace_extension(".mdf");
        if (fs::exists(mdf))
            return mdf.string();
        fs::path dir = p.parent_path();
        std::string stemLow = ToLowerAscii(p.stem().string());
        if (!dir.empty() && fs::exists(dir)) {
            for (const auto &entry : fs::directory_iterator(dir)) {
                if (!entry.is_regular_file())
                    continue;
                if (ToLowerAscii(entry.path().extension().string()) == ".mdf" &&
                    ToLowerAscii(entry.path().stem().string()) == stemLow) {
                    return entry.path().string();
                }
            }
        }
        if (errOut)
            *errOut = "Could not find matching .mdf next to " + path;
        return {};
    }

    if (ext == ".cue") {
        std::ifstream in(path);
        if (!in) {
            if (errOut)
                *errOut = "Cannot open .cue file: " + path;
            return {};
        }
        std::string line;
        while (std::getline(in, line)) {
            std::string low = ToLowerAscii(line);
            size_t pos = low.find("file");
            if (pos == std::string::npos)
                continue;
            size_t q1 = line.find('"', pos);
            std::string target;
            if (q1 != std::string::npos) {
                size_t q2 = line.find('"', q1 + 1);
                if (q2 != std::string::npos)
                    target = line.substr(q1 + 1, q2 - q1 - 1);
            } else {
                size_t sp = line.find_first_not_of(" \t", pos + 4);
                if (sp != std::string::npos) {
                    size_t end = line.find_first_of(" \t\r\n", sp);
                    target = line.substr(sp, end - sp);
                }
            }
            if (target.empty())
                continue;
            fs::path resolved = p.parent_path() / target;
            if (fs::exists(resolved))
                return resolved.string();
            /* Case-insensitive fallback in same directory */
            std::string targetLow = ToLowerAscii(fs::path(target).filename().string());
            fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
            if (fs::exists(dir)) {
                for (const auto &entry : fs::directory_iterator(dir)) {
                    if (entry.is_regular_file() &&
                        ToLowerAscii(entry.path().filename().string()) == targetLow) {
                        return entry.path().string();
                    }
                }
            }
            if (errOut)
                *errOut = "Cue sheet references missing image: " + target;
            return {};
        }
        if (errOut)
            *errOut = "No FILE directive found in .cue: " + path;
        return {};
    }

    return path;
}

bool DiscImage::Open(const std::string &path, std::string *errOut) {
    Close();
    std::string resolved = ResolveDescriptorPath(path, errOut);
    if (resolved.empty())
        return false;
    if (!m_file.Open(resolved, errOut))
        return false;
    m_imagePath = resolved;
    if (!DetectFormat(errOut)) {
        Close();
        return false;
    }
    return true;
}

void DiscImage::Close() {
    m_file.Close();
    m_imagePath.clear();
    m_format = DiscSectorFormat::Unknown;
    m_sectorStride = 2048;
    m_payloadOffset = 0;
    m_sectorCount = 0;
}

bool DiscImage::DetectFormat(std::string *errOut) {
    if (m_file.Size() < 17 * 2048) {
        if (errOut)
            *errOut = "Disc image is too small to contain an ISO9660 volume.";
        return false;
    }

    /* Check standard ISO (2048-byte sectors): PVD at sector 16 */
    uint8_t sec[2048];
    if (m_file.ReadAt(16ULL * 2048ULL, sec, sizeof(sec)) == sizeof(sec) && HasCd001At(sec)) {
        m_format = DiscSectorFormat::Iso2048;
        m_sectorStride = 2048;
        m_payloadOffset = 0;
        m_sectorCount = static_cast<uint32_t>(m_file.Size() / 2048ULL);
        return true;
    }

    /* Check RAW 2352-byte sectors (MDF / BIN): sync header at sector 0 or sector 16 */
    uint8_t hdr[24];
    if (m_file.Size() >= 17ULL * 2352ULL &&
        m_file.ReadAt(16ULL * 2352ULL, hdr, sizeof(hdr)) == sizeof(hdr) && HasRawSync(hdr)) {
        uint8_t mode = hdr[15];
        uint32_t payloadOff = (mode == 1) ? 16U : 24U;
        if (m_file.ReadAt(16ULL * 2352ULL + payloadOff, sec, sizeof(sec)) == sizeof(sec) &&
            HasCd001At(sec)) {
            m_format = (mode == 1) ? DiscSectorFormat::Raw2352Mode1 : DiscSectorFormat::Raw2352Mode2;
            m_sectorStride = 2352;
            m_payloadOffset = payloadOff;
            m_sectorCount = static_cast<uint32_t>(m_file.Size() / 2352ULL);
            return true;
        }
        /* Try alternate payload offset just in case mode byte differs */
        payloadOff = (payloadOff == 16U) ? 24U : 16U;
        if (m_file.ReadAt(16ULL * 2352ULL + payloadOff, sec, sizeof(sec)) == sizeof(sec) &&
            HasCd001At(sec)) {
            m_format = (payloadOff == 16U) ? DiscSectorFormat::Raw2352Mode1 : DiscSectorFormat::Raw2352Mode2;
            m_sectorStride = 2352;
            m_payloadOffset = payloadOff;
            m_sectorCount = static_cast<uint32_t>(m_file.Size() / 2352ULL);
            return true;
        }
    }

    if (errOut)
        *errOut = "Unsupported disc image: ISO9660 volume descriptor (CD001) not found.";
    return false;
}

bool DiscImage::ReadSector(uint32_t lba, uint8_t out2048[2048]) {
    if (!IsOpen() || lba >= m_sectorCount)
        return false;
    uint64_t off = static_cast<uint64_t>(lba) * m_sectorStride + m_payloadOffset;
    return m_file.ReadAt(off, out2048, 2048) == 2048;
}

} // namespace sdw::importer
