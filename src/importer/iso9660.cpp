#include "iso9660.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace sdw::importer {

namespace {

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

std::string CleanIsoName(const uint8_t *id, uint8_t len) {
    std::string name(reinterpret_cast<const char *>(id), len);
    /* Strip ISO9660 version suffix ";1" */
    size_t semi = name.find(';');
    if (semi != std::string::npos)
        name.resize(semi);
    /* Strip trailing dot if present */
    if (!name.empty() && name.back() == '.')
        name.pop_back();
    return name;
}

} // namespace

bool Iso9660::Mount(DiscImage *disc, std::string *errOut) {
    m_disc = nullptr;
    if (!disc || !disc->IsOpen()) {
        if (errOut)
            *errOut = "Disc image is not open.";
        return false;
    }

    uint8_t pvd[2048];
    if (!disc->ReadSector(16, pvd)) {
        if (errOut)
            *errOut = "Failed to read ISO9660 Primary Volume Descriptor (sector 16).";
        return false;
    }
    if (pvd[0] != 0x01 || std::memcmp(pvd + 1, "CD001", 5) != 0) {
        if (errOut)
            *errOut = "Invalid ISO9660 Primary Volume Descriptor signature.";
        return false;
    }

    /* Root directory record is 34 bytes starting at offset 156 */
    const uint8_t *rootRec = pvd + 156;
    if (rootRec[0] < 34) {
        if (errOut)
            *errOut = "Malformed ISO9660 root directory record.";
        return false;
    }

    m_root.name = "/";
    m_root.lba = ReadLE32(rootRec + 2);
    m_root.size = ReadLE32(rootRec + 10);
    m_root.isDir = (rootRec[25] & 0x02) != 0;
    m_disc = disc;
    return true;
}

bool Iso9660::ListDirectory(const IsoEntry &dir, std::vector<IsoEntry> &out, std::string *errOut) {
    out.clear();
    if (!m_disc || !dir.isDir) {
        if (errOut)
            *errOut = "Target entry is not a directory.";
        return false;
    }

    uint32_t sectors = (dir.size + 2047U) / 2048U;
    uint8_t sec[2048];
    for (uint32_t s = 0; s < sectors; ++s) {
        if (!m_disc->ReadSector(dir.lba + s, sec)) {
            if (errOut)
                *errOut = "Failed to read directory sector.";
            return false;
        }
        uint32_t pos = 0;
        while (pos < 2048) {
            uint8_t recLen = sec[pos];
            if (recLen == 0)
                break; /* padding to end of sector */
            if (pos + recLen > 2048 || recLen < 33)
                break;

            uint8_t nameLen = sec[pos + 32];
            if (33U + nameLen <= recLen) {
                /* Skip "." (0x00) and ".." (0x01) */
                if (!(nameLen == 1 && (sec[pos + 33] == 0x00 || sec[pos + 33] == 0x01))) {
                    IsoEntry e;
                    e.lba = ReadLE32(sec + pos + 2);
                    e.size = ReadLE32(sec + pos + 10);
                    e.isDir = (sec[pos + 25] & 0x02) != 0;
                    e.name = CleanIsoName(sec + pos + 33, nameLen);
                    if (!e.name.empty())
                        out.push_back(std::move(e));
                }
            }
            pos += recLen;
        }
    }
    return true;
}

bool Iso9660::ListRoot(std::vector<IsoEntry> &out, std::string *errOut) {
    return ListDirectory(m_root, out, errOut);
}

bool Iso9660::FindPath(const std::string &path, IsoEntry &out, std::string *errOut) {
    if (!m_disc) {
        if (errOut)
            *errOut = "ISO9660 is not mounted.";
        return false;
    }

    std::vector<std::string> parts;
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && (path[i] == '/' || path[i] == '\\'))
            ++i;
        size_t start = i;
        while (i < path.size() && path[i] != '/' && path[i] != '\\')
            ++i;
        if (i > start)
            parts.push_back(ToLowerAscii(path.substr(start, i - start)));
    }
    if (parts.empty()) {
        out = m_root;
        return true;
    }

    IsoEntry cur = m_root;
    std::vector<IsoEntry> entries;
    for (const auto &part : parts) {
        if (!cur.isDir) {
            if (errOut)
                *errOut = "Path not found in ISO: " + path;
            return false;
        }
        if (!ListDirectory(cur, entries, errOut))
            return false;
        bool found = false;
        for (const auto &e : entries) {
            if (ToLowerAscii(e.name) == part) {
                cur = e;
                found = true;
                break;
            }
        }
        if (!found) {
            if (errOut)
                *errOut = "Path not found in ISO: " + path;
            return false;
        }
    }

    out = cur;
    return true;
}

IsoFileReader::IsoFileReader(DiscImage *disc, uint32_t startLba, uint32_t fileSize)
    : m_disc(disc), m_startLba(startLba), m_size(fileSize) {}

size_t IsoFileReader::ReadAt(uint64_t offset, void *dst, size_t len) {
    if (!m_disc || offset >= m_size || len == 0)
        return 0;
    uint64_t avail = m_size - offset;
    if (len > avail)
        len = static_cast<size_t>(avail);

    uint8_t *out = static_cast<uint8_t *>(dst);
    size_t done = 0;
    while (done < len) {
        uint64_t curOff = offset + done;
        uint32_t secIdx = static_cast<uint32_t>(curOff / 2048ULL);
        uint32_t secOff = static_cast<uint32_t>(curOff % 2048ULL);
        uint32_t lba = m_startLba + secIdx;

        if (m_cachedLba != lba) {
            if (!m_disc->ReadSector(lba, m_sectorBuf))
                break;
            m_cachedLba = lba;
        }
        size_t chunk = std::min<size_t>(len - done, 2048U - secOff);
        std::memcpy(out + done, m_sectorBuf + secOff, chunk);
        done += chunk;
    }
    return done;
}

} // namespace sdw::importer
