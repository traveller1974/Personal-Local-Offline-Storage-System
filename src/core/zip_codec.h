#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lsm {

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) noexcept;
uint32_t crc32_bytes(const uint8_t* data, size_t len) noexcept;
uint32_t crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2) noexcept;

// Fast streaming ZIP writer (supports Store or fast DEFLATE fixed-Huffman LZ77)
// Used for both .xlsx export (zero-alloc streaming) and .stockbackup / diagnostic zips.
class ZipWriter {
public:
    explicit ZipWriter(const std::wstring& path);
    ~ZipWriter();

    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

    // Begin a new entry (deflate=true uses fast streaming DEFLATE, false uses STORE)
    void begin_entry(std::string_view name_utf8, bool deflate = true);
    void write_entry_data(const uint8_t* data, size_t len);
    void write_entry_str(std::string_view s) {
        write_entry_data(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }
    void end_entry();

    // Convenience helpers
    void add_entry(std::string_view name_utf8, const uint8_t* data, size_t len, bool deflate = true);
    void add_entry_str(std::string_view name_utf8, std::string_view s, bool deflate = true);
    void add_file(std::string_view name_utf8, const std::wstring& src_path, bool deflate = true);

    void finish();

private:
    struct CentralEntry {
        std::string name;
        uint16_t method = 0;
        uint32_t crc = 0;
        uint32_t comp_size = 0;
        uint32_t uncomp_size = 0;
        uint32_t local_offset = 0;
    };

    void* file_handle_ = nullptr; // HANDLE
    std::vector<uint8_t> out_buf_;
    uint64_t file_pos_ = 0;
    std::vector<CentralEntry> entries_;
    bool finished_ = false;
    bool in_entry_ = false;

    // Current entry state
    CentralEntry cur_;
    bool cur_deflate_ = false;
    uint32_t cur_crc_ = 0;
    uint64_t cur_uncomp_ = 0;
    uint64_t cur_comp_ = 0;

    // Parallel / fast chunked DEFLATE state (opaque pointer, lazy init for large entries)
    struct ParallelDeflate;
    ParallelDeflate* pd_ = nullptr;
    std::vector<uint8_t> small_buf_;
    bool cur_use_parallel_ = false;

    void raw_write(const uint8_t* data, size_t len);
    void raw_flush();
    void put_u16(uint16_t v);
    void put_u32(uint32_t v);
    void deflate_start();
    void deflate_feed(const uint8_t* data, size_t len);
    void deflate_end();
};

// ZIP reader (supports STORE and full RFC 1951 DEFLATE including dynamic Huffman)
struct ZipEntryInfo {
    std::string name;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint32_t local_header_offset = 0;
};

class ZipReader {
public:
    explicit ZipReader(const std::wstring& path);
    ~ZipReader();

    ZipReader(const ZipReader&) = delete;
    ZipReader& operator=(const ZipReader&) = delete;

    const std::vector<ZipEntryInfo>& entries() const noexcept { return entries_; }
    std::vector<uint8_t> read_entry(const ZipEntryInfo& info) const;
    std::vector<uint8_t> read_entry_by_name(std::string_view name) const;
    bool has_entry(std::string_view name) const noexcept;
    void extract_all_safe(const std::wstring& dest_dir) const;

private:
    void* file_handle_ = nullptr;
    uint64_t file_size_ = 0;
    std::vector<ZipEntryInfo> entries_;

    void read_at(uint64_t offset, uint8_t* buf, size_t len) const;
};

// Low-level inflate helper (exposed for tests)
std::vector<uint8_t> inflate_raw(const uint8_t* data, size_t len, size_t expected_size = 0);

// Create a ZIP archive from all files under src_dir (recursive, forward slashes)
void zip_directory(const std::wstring& src_dir, const std::wstring& dest_zip, bool deflate = true);

} // namespace lsm
