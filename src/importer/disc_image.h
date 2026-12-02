#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace sdw::importer {

/* Abstract random-access byte reader used across DiscImage, ISO9660 and WiseExtractor. */
class ByteReader {
public:
    virtual ~ByteReader() = default;
    virtual uint64_t Size() const = 0;
    virtual size_t ReadAt(uint64_t offset, void *dst, size_t len) = 0;
};

/* File-backed ByteReader using 64-bit file offsets (fseeko / _fseeki64). */
class FileByteReader final : public ByteReader {
public:
    FileByteReader() = default;
    ~FileByteReader() override;

    FileByteReader(const FileByteReader &) = delete;
    FileByteReader &operator=(const FileByteReader &) = delete;

    bool Open(const std::string &path, std::string *errOut = nullptr);
    void Close();
    bool IsOpen() const { return m_fp != nullptr; }

    uint64_t Size() const override { return m_size; }
    size_t ReadAt(uint64_t offset, void *dst, size_t len) override;

private:
    void *m_fp = nullptr;
    uint64_t m_size = 0;
};

enum class DiscSectorFormat {
    Unknown,
    Iso2048,      /* standard 2048 bytes/sector */
    Raw2352Mode1, /* 2352 bytes/sector, Mode 1 (payload at +16) */
    Raw2352Mode2, /* 2352 bytes/sector, Mode 2 Form 1 (payload at +24) */
};

/* Reads 2048-byte logical sectors from .iso, .mdf, .mds, .bin or .cue images. */
class DiscImage {
public:
    bool Open(const std::string &path, std::string *errOut = nullptr);
    void Close();

    bool IsOpen() const { return m_file.IsOpen(); }
    DiscSectorFormat Format() const { return m_format; }
    uint32_t SectorCount() const { return m_sectorCount; }
    const std::string &ResolvedImagePath() const { return m_imagePath; }

    bool ReadSector(uint32_t lba, uint8_t out2048[2048]);

private:
    static std::string ResolveDescriptorPath(const std::string &path, std::string *errOut);
    bool DetectFormat(std::string *errOut);

    FileByteReader m_file;
    std::string m_imagePath;
    DiscSectorFormat m_format = DiscSectorFormat::Unknown;
    uint32_t m_sectorStride = 2048;
    uint32_t m_payloadOffset = 0;
    uint32_t m_sectorCount = 0;
};

} // namespace sdw::importer
