#pragma once

#include "disc_image.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sdw::importer {

struct IsoEntry {
    std::string name;
    uint32_t lba = 0;
    uint32_t size = 0;
    bool isDir = false;
};

/* Lightweight ISO9660 reader operating directly over a DiscImage. */
class Iso9660 {
public:
    bool Mount(DiscImage *disc, std::string *errOut = nullptr);

    bool ListDirectory(const IsoEntry &dir, std::vector<IsoEntry> &out, std::string *errOut = nullptr);
    bool ListRoot(std::vector<IsoEntry> &out, std::string *errOut = nullptr);

    /* Case-insensitive path lookup (e.g. "setup.exe" or "Levels/Lvl-00/Lvl-00.WAR"). */
    bool FindPath(const std::string &path, IsoEntry &out, std::string *errOut = nullptr);

    const IsoEntry &Root() const { return m_root; }
    DiscImage *Disc() const { return m_disc; }

private:
    DiscImage *m_disc = nullptr;
    IsoEntry m_root;
};

/* Random-access ByteReader for a single file inside an ISO9660 disc image (zero temp copies). */
class IsoFileReader final : public ByteReader {
public:
    IsoFileReader(DiscImage *disc, uint32_t startLba, uint32_t fileSize);

    uint64_t Size() const override { return m_size; }
    size_t ReadAt(uint64_t offset, void *dst, size_t len) override;

private:
    DiscImage *m_disc = nullptr;
    uint32_t m_startLba = 0;
    uint32_t m_size = 0;
    uint32_t m_cachedLba = 0xFFFFFFFFu;
    uint8_t m_sectorBuf[2048]{};
};

} // namespace sdw::importer
