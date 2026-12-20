#include "core/zip_codec.h"
#include "core/utf8_util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <intrin.h>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace lsm {

namespace {

// ---------- Slicing-by-8 CRC32 ----------
static constexpr uint32_t kCrcPoly = 0xEDB88320u;

struct CrcTables {
    uint32_t t[8][256]{};
    CrcTables() {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (kCrcPoly ^ (c >> 1)) : (c >> 1);
            t[0][i] = c;
        }
        for (uint32_t s = 1; s < 8; ++s) {
            for (uint32_t i = 0; i < 256; ++i) {
                t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xFF];
            }
        }
    }
};

const CrcTables& crc_tables() noexcept {
    static const CrcTables tbl;
    return tbl;
}

inline uint32_t reverse_bits(uint32_t code, int bits) noexcept {
    uint32_t r = 0;
    for (int i = 0; i < bits; ++i) {
        r = (r << 1) | (code & 1u);
        code >>= 1;
    }
    return r;
}

// Precomputed reversed fixed Huffman codes for symbols 0..287
struct FixedHuffTables {
    uint16_t lit_code[288]{};
    uint8_t  lit_bits[288]{};
    uint8_t  len_sym[259]{};
    uint8_t  len_extra[259]{};
    uint16_t len_base[29]{};
    uint16_t dist_base[30]{};
    uint8_t  dist_extra[30]{};
    uint8_t  dist_code_rev[30]{};
    uint8_t  dist_lut_lo[256]{};
    uint8_t  dist_lut_hi[256]{};

    FixedHuffTables() {
        for (int i = 0; i <= 143; ++i) { lit_code[i] = static_cast<uint16_t>(reverse_bits(0x30 + i, 8)); lit_bits[i] = 8; }
        for (int i = 144; i <= 255; ++i) { lit_code[i] = static_cast<uint16_t>(reverse_bits(0x190 + (i - 144), 9)); lit_bits[i] = 9; }
        for (int i = 256; i <= 279; ++i) { lit_code[i] = static_cast<uint16_t>(reverse_bits(i - 256, 7)); lit_bits[i] = 7; }
        for (int i = 280; i <= 287; ++i) { lit_code[i] = static_cast<uint16_t>(reverse_bits(0xC0 + (i - 280), 8)); lit_bits[i] = 8; }

        static constexpr uint16_t lb[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
        static constexpr uint8_t  le[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
        for (int i = 0; i < 29; ++i) {
            len_base[i] = lb[i];
            len_extra[i] = le[i];
            int next = (i == 28) ? 259 : lb[i + 1];
            for (int l = lb[i]; l < next && l <= 258; ++l) {
                len_sym[l] = static_cast<uint8_t>(i);
            }
        }
        static constexpr uint16_t db[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
        static constexpr uint8_t  de[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
        for (int i = 0; i < 30; ++i) {
            dist_base[i] = db[i];
            dist_extra[i] = de[i];
            dist_code_rev[i] = static_cast<uint8_t>(reverse_bits(static_cast<uint32_t>(i), 5));
        }
        for (int d = 1; d <= 256; ++d) {
            int s = 0;
            while (s + 1 < 30 && dist_base[s + 1] <= d) ++s;
            dist_lut_lo[d - 1] = static_cast<uint8_t>(s);
        }
        for (int q = 0; q < 256; ++q) {
            int d = (q << 7) + 1;
            int s = 0;
            while (s + 1 < 30 && dist_base[s + 1] <= d) ++s;
            dist_lut_hi[q] = static_cast<uint8_t>(s);
        }
    }
};

const FixedHuffTables& fixed_huff() noexcept {
    static const FixedHuffTables f;
    return f;
}

inline int dist_to_sym(uint32_t dist) noexcept {
    const auto& f = fixed_huff();
    int lo = 0, hi = 29;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (f.dist_base[mid] <= dist) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

inline uint32_t hash3(const uint8_t* p) noexcept {
    uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16);
    return (v * 2654435761u) >> (32 - 15);
}

constexpr size_t kOutBufSize = 256 * 1024;
constexpr size_t kMaxDist = 32768;
constexpr size_t kParallelChunkSize = 512 * 1024;
constexpr size_t kFastHashBits = 14;
constexpr size_t kFastHashSize = 1u << kFastHashBits;

inline uint32_t gf2_matrix_times(const uint32_t mat[32], uint32_t vec) noexcept {
    uint32_t sum = 0;
    while (vec) {
        if (vec & 1u) sum ^= *mat;
        vec >>= 1;
        ++mat;
    }
    return sum;
}
inline void gf2_matrix_square(uint32_t square[32], const uint32_t mat[32]) noexcept {
    for (int n = 0; n < 32; ++n) square[n] = gf2_matrix_times(mat, mat[n]);
}

// Fast single-chunk RFC 1951 fixed-Huffman LZ77 encoder producing a byte-aligned non-final sync block.
void deflate_chunk_sync(const uint8_t* src, size_t len, std::vector<uint8_t>& dst, uint32_t& crc_out, bool is_final_single) {
    crc_out = crc32_bytes(src, len);
    dst.resize(len + (len >> 2) + 256);
    uint8_t* out = dst.data();
    uint64_t bit_buf = 0;
    int bit_count = 0;

    auto emit = [&](uint64_t code, int nbits) {
        bit_buf |= (code << bit_count);
        bit_count += nbits;
        if (bit_count >= 32) {
            uint32_t lo = static_cast<uint32_t>(bit_buf);
            std::memcpy(out, &lo, 4);
            out += 4;
            bit_buf >>= 32;
            bit_count -= 32;
        }
    };

    const auto& f = fixed_huff();
    // Header: BFINAL = is_final_single ? 1 : 0, BTYPE = 01 (fixed Huffman)
    emit(is_final_single ? 3u : 2u, 3);

    int32_t head[kFastHashSize];
    std::memset(head, -1, sizeof(head));

    size_t pos = 0;
    size_t anchor_limit = (len > 12) ? (len - 12) : 0;
    while (pos < anchor_limit) {
        uint32_t v;
        std::memcpy(&v, src + pos, 4);
        uint32_t h = (v * 2654435761u) >> (32 - kFastHashBits);
        int32_t prev = head[h];
        head[h] = static_cast<int32_t>(pos);
        if (prev >= 0) {
            size_t dist = pos - static_cast<size_t>(prev);
            if (dist <= kMaxDist) {
                uint32_t pv;
                std::memcpy(&pv, src + prev, 4);
                if (pv == v) {
                    const uint8_t* a = src + prev + 4;
                    const uint8_t* b = src + pos + 4;
                    size_t max_len = std::min<size_t>(258, len - pos);
                    size_t mlen = 4;
                    while (mlen + 8 <= max_len) {
                        uint64_t wa, wb;
                        std::memcpy(&wa, a + mlen - 4, 8);
                        std::memcpy(&wb, b + mlen - 4, 8);
                        if (wa != wb) {
                            unsigned long idx = 0;
                            _BitScanForward64(&idx, wa ^ wb);
                            mlen += (idx >> 3);
                            goto match_done;
                        }
                        mlen += 8;
                    }
                    while (mlen < max_len && src[prev + mlen] == src[pos + mlen]) ++mlen;
                match_done:
                    uint8_t lsym = f.len_sym[mlen];
                    emit(f.lit_code[257 + lsym], f.lit_bits[257 + lsym]);
                    int lex = f.len_extra[lsym];
                    if (lex) emit(mlen - f.len_base[lsym], lex);
                    uint8_t dsym = (dist <= 256) ? f.dist_lut_lo[dist - 1] : f.dist_lut_hi[(dist - 1) >> 7];
                    emit(f.dist_code_rev[dsym], 5);
                    int dex = f.dist_extra[dsym];
                    if (dex) emit(dist - f.dist_base[dsym], dex);
                    pos += mlen;
                    if (pos < anchor_limit) {
                        uint32_t tv;
                        std::memcpy(&tv, src + pos - 1, 4);
                        head[(tv * 2654435761u) >> (32 - kFastHashBits)] = static_cast<int32_t>(pos - 1);
                    }
                    continue;
                }
            }
        }
        uint8_t c = src[pos++];
        emit(f.lit_code[c], f.lit_bits[c]);
    }
    while (pos < len) {
        uint8_t c = src[pos++];
        emit(f.lit_code[c], f.lit_bits[c]);
    }
    // End of fixed block
    emit(f.lit_code[256], f.lit_bits[256]);
    if (!is_final_single) {
        // Append 0-length stored sync block (BFINAL=0, BTYPE=00) to align cleanly to byte boundary
        emit(0u, 3);
        while (bit_count >= 8) {
            *out++ = static_cast<uint8_t>(bit_buf & 0xFF);
            bit_buf >>= 8;
            bit_count -= 8;
        }
        if (bit_count > 0) {
            *out++ = static_cast<uint8_t>(bit_buf & 0xFF);
            bit_buf = 0;
            bit_count = 0;
        }
        *out++ = 0x00; *out++ = 0x00; *out++ = 0xFF; *out++ = 0xFF;
    } else {
        while (bit_count > 0) {
            *out++ = static_cast<uint8_t>(bit_buf & 0xFF);
            bit_buf >>= 8;
            bit_count -= 8;
        }
    }
    dst.resize(static_cast<size_t>(out - dst.data()));
}

inline uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) noexcept {
    const auto& T = crc_tables().t;
    uint32_t c = ~crc;
    while (len >= 8) {
        uint32_t lo, hi;
        std::memcpy(&lo, data, 4);
        std::memcpy(&hi, data + 4, 4);
        lo ^= c;
        c = T[7][lo & 0xFF] ^ T[6][(lo >> 8) & 0xFF] ^ T[5][(lo >> 16) & 0xFF] ^ T[4][lo >> 24] ^
            T[3][hi & 0xFF] ^ T[2][(hi >> 8) & 0xFF] ^ T[1][(hi >> 16) & 0xFF] ^ T[0][hi >> 24];
        data += 8;
        len -= 8;
    }
    while (len-- > 0) {
        c = (c >> 8) ^ T[0][(c ^ *data++) & 0xFF];
    }
    return ~c;
}

uint32_t crc32_bytes(const uint8_t* data, size_t len) noexcept {
    return crc32_update(0, data, len);
}

uint32_t crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2) noexcept {
    if (len2 == 0) return crc1;
    uint32_t odd[32], even[32];
    odd[0] = kCrcPoly;
    uint32_t row = 1;
    for (int n = 1; n < 32; ++n) {
        odd[n] = row;
        row <<= 1;
    }
    gf2_matrix_square(even, odd);
    gf2_matrix_square(odd, even);
    do {
        gf2_matrix_square(even, odd);
        if (len2 & 1ULL) crc1 = gf2_matrix_times(even, crc1);
        len2 >>= 1;
        if (len2 == 0) break;
        gf2_matrix_square(odd, even);
        if (len2 & 1ULL) crc1 = gf2_matrix_times(odd, crc1);
        len2 >>= 1;
    } while (len2 != 0);
    return crc1 ^ crc2;
}

// ---------- ZipWriter Parallel Chunk Pool ----------

struct ZipWriter::ParallelDeflate {
    struct Job {
        uint64_t seq = 0;
        std::vector<uint8_t> src;
        std::vector<uint8_t> dst;
        uint32_t crc = 0;
        bool done = false;
    };

    std::mutex mu;
    std::condition_variable cv_work;
    std::condition_variable cv_done;
    std::deque<std::shared_ptr<Job>> pending;
    std::map<uint64_t, std::shared_ptr<Job>> completed;
    std::vector<std::thread> workers;
    bool stopping = false;
    uint64_t next_seq = 0;
    uint64_t emit_seq = 0;
    size_t max_in_flight = 16;
    std::string worker_error;

    explicit ParallelDeflate(size_t num_threads = 0) {
        if (num_threads == 0) {
            unsigned hc = std::thread::hardware_concurrency();
            num_threads = std::min<size_t>(8, std::max<size_t>(2, hc ? hc : 4));
        }
        max_in_flight = num_threads * 2;
        workers.reserve(num_threads);
        for (size_t i = 0; i < num_threads; ++i) {
            workers.emplace_back([this]() { worker_loop(); });
        }
    }

    ~ParallelDeflate() {
        {
            std::lock_guard<std::mutex> lk(mu);
            stopping = true;
        }
        cv_work.notify_all();
        for (auto& t : workers) {
            if (t.joinable()) t.join();
        }
    }

    void worker_loop() {
        while (true) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv_work.wait(lk, [this]() { return stopping || !pending.empty(); });
                if (stopping && pending.empty()) return;
                job = std::move(pending.front());
                pending.pop_front();
            }
            try {
                deflate_chunk_sync(job->src.data(), job->src.size(), job->dst, job->crc, false);
                job->done = true;
            } catch (const std::exception& ex) {
                std::lock_guard<std::mutex> lk(mu);
                if (worker_error.empty()) worker_error = ex.what();
                job->done = true;
            }
            {
                std::lock_guard<std::mutex> lk(mu);
                completed.emplace(job->seq, std::move(job));
            }
            cv_done.notify_one();
        }
    }

    template <typename EmitFn>
    void submit(std::vector<uint8_t>&& chunk, EmitFn&& emit_fn) {
        auto job = std::make_shared<Job>();
        job->seq = next_seq++;
        job->src = std::move(chunk);
        {
            std::lock_guard<std::mutex> lk(mu);
            pending.push_back(std::move(job));
        }
        cv_work.notify_one();
        drain_ready(false, emit_fn);
        // Backpressure to bound peak memory
        while (true) {
            size_t in_flight = 0;
            {
                std::lock_guard<std::mutex> lk(mu);
                in_flight = static_cast<size_t>(next_seq - emit_seq);
            }
            if (in_flight < max_in_flight) break;
            drain_ready(true, emit_fn);
        }
    }

    template <typename EmitFn>
    void drain_ready(bool wait_one, EmitFn&& emit_fn) {
        while (true) {
            std::shared_ptr<Job> ready;
            {
                std::unique_lock<std::mutex> lk(mu);
                if (wait_one) {
                    cv_done.wait(lk, [this]() {
                        return completed.find(emit_seq) != completed.end() || !worker_error.empty();
                    });
                    wait_one = false;
                }
                if (!worker_error.empty()) throw std::runtime_error(worker_error);
                auto it = completed.find(emit_seq);
                if (it == completed.end()) break;
                ready = std::move(it->second);
                completed.erase(it);
                ++emit_seq;
            }
            emit_fn(ready->dst.data(), ready->dst.size(), ready->crc, ready->src.size());
        }
    }

    template <typename EmitFn>
    void drain_all(EmitFn&& emit_fn) {
        while (true) {
            bool more = false;
            {
                std::lock_guard<std::mutex> lk(mu);
                more = (emit_seq < next_seq);
            }
            if (!more) break;
            drain_ready(true, emit_fn);
        }
        next_seq = 0;
        emit_seq = 0;
    }
};

// ---------- ZipWriter ----------

ZipWriter::ZipWriter(const std::wstring& path) {
    ensure_dir_w(path_parent_w(path));
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("无法创建 ZIP 文件: " + wide_to_utf8(path));
    }
    file_handle_ = h;
    out_buf_.reserve(kOutBufSize);
}

ZipWriter::~ZipWriter() {
    delete pd_;
    pd_ = nullptr;
    if (file_handle_) {
        CloseHandle(static_cast<HANDLE>(file_handle_));
        file_handle_ = nullptr;
    }
}

void ZipWriter::raw_flush() {
    if (out_buf_.empty() || !file_handle_) return;
    DWORD written = 0;
    if (!WriteFile(static_cast<HANDLE>(file_handle_), out_buf_.data(), static_cast<DWORD>(out_buf_.size()), &written, nullptr) ||
        written != out_buf_.size()) {
        throw std::runtime_error("写入 ZIP 文件失败");
    }
    out_buf_.clear();
}

void ZipWriter::raw_write(const uint8_t* data, size_t len) {
    file_pos_ += len;
    if (out_buf_.size() + len <= kOutBufSize) {
        out_buf_.insert(out_buf_.end(), data, data + len);
        return;
    }
    raw_flush();
    if (len >= kOutBufSize) {
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(file_handle_), data, static_cast<DWORD>(len), &written, nullptr) ||
            written != len) {
            throw std::runtime_error("写入 ZIP 文件失败");
        }
    } else {
        out_buf_.insert(out_buf_.end(), data, data + len);
    }
}

void ZipWriter::put_u16(uint16_t v) {
    uint8_t b[2] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF)};
    raw_write(b, 2);
}

void ZipWriter::put_u32(uint32_t v) {
    uint8_t b[4] = {
        static_cast<uint8_t>(v & 0xFF),
        static_cast<uint8_t>((v >> 8) & 0xFF),
        static_cast<uint8_t>((v >> 16) & 0xFF),
        static_cast<uint8_t>((v >> 24) & 0xFF)
    };
    raw_write(b, 4);
}

void ZipWriter::deflate_start() {
    small_buf_.clear();
    cur_use_parallel_ = false;
}

void ZipWriter::deflate_feed(const uint8_t* data, size_t len) {
    auto emit_chunk = [this](const uint8_t* cdata, size_t clen, uint32_t ccrc, size_t ulen) {
        raw_write(cdata, clen);
        cur_comp_ += clen;
        cur_crc_ = crc32_combine(cur_crc_, ccrc, ulen);
    };

    while (len > 0) {
        size_t space = kParallelChunkSize - small_buf_.size();
        size_t take = std::min(space, len);
        small_buf_.insert(small_buf_.end(), data, data + take);
        data += take;
        len -= take;
        if (small_buf_.size() >= kParallelChunkSize) {
            if (!pd_) pd_ = new ParallelDeflate();
            cur_use_parallel_ = true;
            std::vector<uint8_t> chunk;
            chunk.swap(small_buf_);
            small_buf_.reserve(kParallelChunkSize);
            pd_->submit(std::move(chunk), emit_chunk);
        }
    }
}

void ZipWriter::deflate_end() {
    auto emit_chunk = [this](const uint8_t* cdata, size_t clen, uint32_t ccrc, size_t ulen) {
        raw_write(cdata, clen);
        cur_comp_ += clen;
        cur_crc_ = crc32_combine(cur_crc_, ccrc, ulen);
    };

    if (!cur_use_parallel_) {
        std::vector<uint8_t> comp;
        uint32_t crc = 0;
        deflate_chunk_sync(small_buf_.data(), small_buf_.size(), comp, crc, true);
        small_buf_.clear();
        raw_write(comp.data(), comp.size());
        cur_comp_ += comp.size();
        cur_crc_ = crc;
        return;
    }

    if (!small_buf_.empty()) {
        std::vector<uint8_t> tail;
        tail.swap(small_buf_);
        pd_->submit(std::move(tail), emit_chunk);
    }
    pd_->drain_all(emit_chunk);
    // Final empty fixed-Huffman block: BFINAL=1, BTYPE=01, EOB=256 -> {0x03, 0x00}
    static constexpr uint8_t kFinalBlock[2] = {0x03, 0x00};
    raw_write(kFinalBlock, 2);
    cur_comp_ += 2;
}

void ZipWriter::begin_entry(std::string_view name_utf8, bool deflate) {
    if (in_entry_) end_entry();
    cur_ = {};
    cur_.name = std::string(name_utf8);
    cur_.method = deflate ? 8 : 0;
    cur_.local_offset = static_cast<uint32_t>(file_pos_);
    cur_deflate_ = deflate;
    cur_crc_ = 0;
    cur_uncomp_ = 0;
    cur_comp_ = 0;

    // Local file header with data descriptor flag (bit 3 = 0x0008) + UTF-8 flag (bit 11 = 0x0800)
    put_u32(0x04034B50u);
    put_u16(20); // version needed 2.0
    put_u16(0x0808); // UTF-8 + data descriptor
    put_u16(cur_.method);
    put_u16(0); // mod time
    put_u16(0x5821); // mod date
    put_u32(0); // crc (in descriptor)
    put_u32(0); // comp size
    put_u32(0); // uncomp size
    put_u16(static_cast<uint16_t>(cur_.name.size()));
    put_u16(0); // extra length
    raw_write(reinterpret_cast<const uint8_t*>(cur_.name.data()), cur_.name.size());

    if (cur_deflate_) deflate_start();
    in_entry_ = true;
}

void ZipWriter::write_entry_data(const uint8_t* data, size_t len) {
    if (!in_entry_ || len == 0) return;
    cur_uncomp_ += len;
    if (cur_deflate_) {
        deflate_feed(data, len);
    } else {
        cur_crc_ = crc32_update(cur_crc_, data, len);
        raw_write(data, len);
        cur_comp_ += len;
    }
}

void ZipWriter::end_entry() {
    if (!in_entry_) return;
    if (cur_deflate_) deflate_end();
    cur_.crc = cur_crc_;
    cur_.comp_size = static_cast<uint32_t>(cur_comp_);
    cur_.uncomp_size = static_cast<uint32_t>(cur_uncomp_);
    // Data descriptor signature + fields
    put_u32(0x08074B50u);
    put_u32(cur_.crc);
    put_u32(cur_.comp_size);
    put_u32(cur_.uncomp_size);
    entries_.push_back(std::move(cur_));
    in_entry_ = false;
}

void ZipWriter::add_entry(std::string_view name_utf8, const uint8_t* data, size_t len, bool deflate) {
    begin_entry(name_utf8, deflate);
    write_entry_data(data, len);
    end_entry();
}

void ZipWriter::add_entry_str(std::string_view name_utf8, std::string_view s, bool deflate) {
    add_entry(name_utf8, reinterpret_cast<const uint8_t*>(s.data()), s.size(), deflate);
}

void ZipWriter::add_file(std::string_view name_utf8, const std::wstring& src_path, bool deflate) {
    HANDLE h = CreateFileW(src_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("无法打开待压缩文件: " + wide_to_utf8(src_path));
    }
    begin_entry(name_utf8, deflate);
    std::vector<uint8_t> buf(65536);
    DWORD read = 0;
    while (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) && read > 0) {
        write_entry_data(buf.data(), read);
    }
    CloseHandle(h);
    end_entry();
}

void ZipWriter::finish() {
    if (finished_) return;
    if (in_entry_) end_entry();
    uint32_t cd_offset = static_cast<uint32_t>(file_pos_);
    for (const auto& e : entries_) {
        put_u32(0x02014B50u); // CD file header sig
        put_u16(20); // version made by
        put_u16(20); // version needed
        put_u16(0x0808); // UTF-8 + data descriptor
        put_u16(e.method);
        put_u16(0);
        put_u16(0x5821);
        put_u32(e.crc);
        put_u32(e.comp_size);
        put_u32(e.uncomp_size);
        put_u16(static_cast<uint16_t>(e.name.size()));
        put_u16(0); // extra
        put_u16(0); // comment
        put_u16(0); // disk
        put_u16(0); // internal attr
        put_u32(0); // external attr
        put_u32(e.local_offset);
        raw_write(reinterpret_cast<const uint8_t*>(e.name.data()), e.name.size());
    }
    uint32_t cd_size = static_cast<uint32_t>(file_pos_) - cd_offset;
    put_u32(0x06054B50u); // EOCD sig
    put_u16(0); // disk
    put_u16(0); // cd disk
    put_u16(static_cast<uint16_t>(entries_.size()));
    put_u16(static_cast<uint16_t>(entries_.size()));
    put_u32(cd_size);
    put_u32(cd_offset);
    put_u16(0); // comment len
    raw_flush();
    CloseHandle(static_cast<HANDLE>(file_handle_));
    file_handle_ = nullptr;
    finished_ = true;
}

// ---------- RFC 1951 Inflater ----------

namespace {

struct BitReader {
    const uint8_t* data;
    size_t len;
    size_t pos = 0;
    uint64_t buf = 0;
    int count = 0;

    void fill() noexcept {
        while (count <= 56 && pos < len) {
            buf |= static_cast<uint64_t>(data[pos++]) << count;
            count += 8;
        }
    }

    uint32_t read_bits(int n) {
        if (count < n) fill();
        if (count < n) throw std::runtime_error("DEFLATE 数据意外结束");
        uint32_t v = static_cast<uint32_t>(buf & ((1ULL << n) - 1));
        buf >>= n;
        count -= n;
        return v;
    }

    void align_byte() noexcept {
        int drop = count & 7;
        buf >>= drop;
        count -= drop;
    }

    void read_bytes(uint8_t* dst, size_t n) {
        align_byte();
        while (n > 0 && count >= 8) {
            *dst++ = static_cast<uint8_t>(buf & 0xFF);
            buf >>= 8;
            count -= 8;
            --n;
        }
        if (pos + n > len) throw std::runtime_error("DEFLATE 未压缩块越界");
        std::memcpy(dst, data + pos, n);
        pos += n;
    }
};

struct HuffDecode {
    static constexpr int kMaxBits = 15;
    int counts[kMaxBits + 1]{};
    int symbols[320]{};

    void build(const uint8_t* lengths, int num_syms) {
        std::memset(counts, 0, sizeof(counts));
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) throw std::runtime_error("Huffman 码长超限");
            counts[lengths[i]]++;
        }
        int offsets[kMaxBits + 1]{};
        for (int i = 1; i < kMaxBits; ++i) offsets[i + 1] = offsets[i] + counts[i];
        for (int i = 0; i < num_syms; ++i) {
            int l = lengths[i];
            if (l > 0) symbols[offsets[l]++] = i;
        }
    }

    int decode(BitReader& br) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code |= static_cast<int>(br.read_bits(1));
            int count = counts[len];
            if (code - count < first) return symbols[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        throw std::runtime_error("Huffman 解码失败");
    }
};

} // namespace

std::vector<uint8_t> inflate_raw(const uint8_t* data, size_t len, size_t expected_size) {
    BitReader br{data, len};
    std::vector<uint8_t> out;
    if (expected_size > 0 && expected_size < 256 * 1024 * 1024) out.reserve(expected_size);
    const auto& fh = fixed_huff();

    static const HuffDecode kFixedLit = []() {
        uint8_t l[288];
        for (int i = 0; i <= 143; ++i) l[i] = 8;
        for (int i = 144; i <= 255; ++i) l[i] = 9;
        for (int i = 256; i <= 279; ++i) l[i] = 7;
        for (int i = 280; i <= 287; ++i) l[i] = 8;
        HuffDecode d; d.build(l, 288); return d;
    }();
    static const HuffDecode kFixedDist = []() {
        uint8_t l[32]; std::memset(l, 5, sizeof(l));
        HuffDecode d; d.build(l, 32); return d;
    }();

    bool bfinal = false;
    while (!bfinal) {
        bfinal = br.read_bits(1) != 0;
        uint32_t btype = br.read_bits(2);
        if (btype == 0) {
            uint8_t hdr[4]{};
            br.read_bytes(hdr, 4);
            uint16_t blen = read_u16_le(hdr);
            uint16_t bnlen = read_u16_le(hdr + 2);
            if ((blen ^ 0xFFFFu) != bnlen) throw std::runtime_error("DEFLATE 未压缩块校验失败");
            size_t old = out.size();
            out.resize(old + blen);
            br.read_bytes(out.data() + old, blen);
        } else if (btype == 1 || btype == 2) {
            HuffDecode dyn_lit, dyn_dist;
            const HuffDecode* lit_tab = &kFixedLit;
            const HuffDecode* dist_tab = &kFixedDist;
            if (btype == 2) {
                int hlit = static_cast<int>(br.read_bits(5)) + 257;
                int hdist = static_cast<int>(br.read_bits(5)) + 1;
                int hclen = static_cast<int>(br.read_bits(4)) + 4;
                static constexpr int kOrder[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
                uint8_t cl[19]{};
                for (int i = 0; i < hclen; ++i) cl[kOrder[i]] = static_cast<uint8_t>(br.read_bits(3));
                HuffDecode cl_tab;
                cl_tab.build(cl, 19);
                uint8_t lengths[320]{};
                int total = hlit + hdist;
                if (total > 320) throw std::runtime_error("DEFLATE 动态树过长");
                int idx = 0;
                while (idx < total) {
                    int sym = cl_tab.decode(br);
                    if (sym < 16) {
                        lengths[idx++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) throw std::runtime_error("DEFLATE 重复码无效");
                        int rep = static_cast<int>(br.read_bits(2)) + 3;
                        uint8_t val = lengths[idx - 1];
                        while (rep-- > 0 && idx < total) lengths[idx++] = val;
                    } else if (sym == 17) {
                        int rep = static_cast<int>(br.read_bits(3)) + 3;
                        while (rep-- > 0 && idx < total) lengths[idx++] = 0;
                    } else if (sym == 18) {
                        int rep = static_cast<int>(br.read_bits(7)) + 11;
                        while (rep-- > 0 && idx < total) lengths[idx++] = 0;
                    } else {
                        throw std::runtime_error("DEFLATE 码长符号无效");
                    }
                }
                dyn_lit.build(lengths, hlit);
                dyn_dist.build(lengths + hlit, hdist);
                lit_tab = &dyn_lit;
                dist_tab = &dyn_dist;
            }
            while (true) {
                int sym = lit_tab->decode(br);
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int lidx = sym - 257;
                    if (lidx < 0 || lidx >= 29) throw std::runtime_error("DEFLATE 长度符号无效");
                    uint32_t mlen = fh.len_base[lidx] + (fh.len_extra[lidx] ? br.read_bits(fh.len_extra[lidx]) : 0);
                    int didx = dist_tab->decode(br);
                    if (didx < 0 || didx >= 30) throw std::runtime_error("DEFLATE 距离符号无效");
                    uint32_t dist = fh.dist_base[didx] + (fh.dist_extra[didx] ? br.read_bits(fh.dist_extra[didx]) : 0);
                    if (dist == 0 || dist > out.size()) throw std::runtime_error("DEFLATE 回溯距离越界");
                    size_t start = out.size() - dist;
                    for (uint32_t i = 0; i < mlen; ++i) out.push_back(out[start + i]);
                }
            }
        } else {
            throw std::runtime_error("DEFLATE 块类型无效");
        }
    }
    return out;
}

// ---------- ZipReader ----------

ZipReader::ZipReader(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("无法打开备份压缩包: " + wide_to_utf8(path));
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 22) {
        CloseHandle(h);
        throw std::runtime_error("压缩包格式无效");
    }
    file_handle_ = h;
    file_size_ = static_cast<uint64_t>(sz.QuadPart);

    // Search EOCD from end (up to 65557 bytes)
    size_t tail_len = static_cast<size_t>(std::min<uint64_t>(file_size_, 65557));
    std::vector<uint8_t> tail(tail_len);
    read_at(file_size_ - tail_len, tail.data(), tail_len);
    int64_t eocd_pos = -1;
    for (int64_t i = static_cast<int64_t>(tail_len) - 22; i >= 0; --i) {
        if (read_u32_le(tail.data() + i) == 0x06054B50u) {
            eocd_pos = i;
            break;
        }
    }
    if (eocd_pos < 0) {
        CloseHandle(h); file_handle_ = nullptr;
        throw std::runtime_error("压缩包缺少中央目录");
    }
    uint16_t count = read_u16_le(tail.data() + eocd_pos + 10);
    uint32_t cd_size = read_u32_le(tail.data() + eocd_pos + 12);
    uint32_t cd_off = read_u32_le(tail.data() + eocd_pos + 16);
    if (static_cast<uint64_t>(cd_off) + cd_size > file_size_) {
        CloseHandle(h); file_handle_ = nullptr;
        throw std::runtime_error("压缩包中央目录损坏");
    }
    std::vector<uint8_t> cd(cd_size);
    if (cd_size > 0) read_at(cd_off, cd.data(), cd_size);
    size_t p = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (p + 46 > cd.size() || read_u32_le(cd.data() + p) != 0x02014B50u) {
            CloseHandle(h); file_handle_ = nullptr;
            throw std::runtime_error("压缩包目录项损坏");
        }
        ZipEntryInfo e;
        e.method = read_u16_le(cd.data() + p + 10);
        e.crc = read_u32_le(cd.data() + p + 16);
        e.comp_size = read_u32_le(cd.data() + p + 20);
        e.uncomp_size = read_u32_le(cd.data() + p + 24);
        uint16_t nlen = read_u16_le(cd.data() + p + 28);
        uint16_t elen = read_u16_le(cd.data() + p + 30);
        uint16_t clen = read_u16_le(cd.data() + p + 32);
        e.local_header_offset = read_u32_le(cd.data() + p + 42);
        if (p + 46 + nlen + elen + clen > cd.size()) {
            CloseHandle(h); file_handle_ = nullptr;
            throw std::runtime_error("压缩包目录项越界");
        }
        e.name.assign(reinterpret_cast<const char*>(cd.data() + p + 46), nlen);
        std::replace(e.name.begin(), e.name.end(), '\\', '/');
        entries_.push_back(std::move(e));
        p += 46 + nlen + elen + clen;
    }
}

ZipReader::~ZipReader() {
    if (file_handle_) {
        CloseHandle(static_cast<HANDLE>(file_handle_));
        file_handle_ = nullptr;
    }
}

void ZipReader::read_at(uint64_t offset, uint8_t* buf, size_t len) const {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(static_cast<HANDLE>(file_handle_), li, nullptr, FILE_BEGIN)) {
        throw std::runtime_error("ZIP 文件定位失败");
    }
    size_t got = 0;
    while (got < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - got, 64 * 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(static_cast<HANDLE>(file_handle_), buf + got, chunk, &read, nullptr) || read == 0) {
            throw std::runtime_error("ZIP 文件读取失败");
        }
        got += read;
    }
}

std::vector<uint8_t> ZipReader::read_entry(const ZipEntryInfo& info) const {
    uint8_t lhdr[30]{};
    read_at(info.local_header_offset, lhdr, 30);
    if (read_u32_le(lhdr) != 0x04034B50u) throw std::runtime_error("ZIP 局部头损坏");
    uint16_t nlen = read_u16_le(lhdr + 26);
    uint16_t elen = read_u16_le(lhdr + 28);
    uint64_t data_off = static_cast<uint64_t>(info.local_header_offset) + 30 + nlen + elen;
    std::vector<uint8_t> comp(info.comp_size);
    if (info.comp_size > 0) read_at(data_off, comp.data(), info.comp_size);
    std::vector<uint8_t> out;
    if (info.method == 0) {
        out = std::move(comp);
    } else if (info.method == 8) {
        out = inflate_raw(comp.data(), comp.size(), info.uncomp_size);
    } else {
        throw std::runtime_error("不支持的 ZIP 压缩算法");
    }
    if (crc32_bytes(out.data(), out.size()) != info.crc) {
        throw std::runtime_error("ZIP 条目 CRC 校验失败: " + info.name);
    }
    return out;
}

std::vector<uint8_t> ZipReader::read_entry_by_name(std::string_view name) const {
    for (const auto& e : entries_) {
        if (e.name == name) return read_entry(e);
    }
    throw std::runtime_error("ZIP 缺少条目: " + std::string(name));
}

bool ZipReader::has_entry(std::string_view name) const noexcept {
    for (const auto& e : entries_) {
        if (e.name == name) return true;
    }
    return false;
}

void ZipReader::extract_all_safe(const std::wstring& dest_dir) const {
    auto root = trim_trailing_sep_w(path_full_w(dest_dir));
    ensure_dir_w(root);
    auto root_prefix = to_lower_invariant(wide_to_utf8(root + L"\\"));

    for (const auto& e : entries_) {
        auto rel_w = utf8_to_wide(e.name);
        std::replace(rel_w.begin(), rel_w.end(), L'/', L'\\');
        if (is_path_rooted_w(rel_w)) {
            throw std::runtime_error("备份中包含越界文件路径，已拒绝恢复。");
        }
        auto target = path_full_w(path_combine_w(root, rel_w));
        auto target_low = to_lower_invariant(wide_to_utf8(target));
        if (!starts_with(target_low, root_prefix) && target_low != to_lower_invariant(wide_to_utf8(root))) {
            throw std::runtime_error("备份中包含越界文件路径，已拒绝恢复。");
        }
        if (ends_with(e.name, "/")) {
            ensure_dir_w(target);
            continue;
        }
        auto data = read_entry(e);
        ensure_dir_w(path_parent_w(target));
        HANDLE h = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("解压文件失败: " + e.name);
        size_t off = 0;
        while (off < data.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - off, 64 * 1024 * 1024));
            DWORD written = 0;
            if (!WriteFile(h, data.data() + off, chunk, &written, nullptr) || written != chunk) {
                CloseHandle(h);
                throw std::runtime_error("解压写入失败: " + e.name);
            }
            off += written;
        }
        CloseHandle(h);
    }
}

void zip_directory(const std::wstring& src_dir, const std::wstring& dest_zip, bool deflate) {
    auto full_src = trim_trailing_sep_w(path_full_w(src_dir));
    ZipWriter zw(dest_zip);
    for (const auto& f : list_files_recursive_w(full_src)) {
        auto rel = wide_to_utf8(path_relative_slash_w(full_src, f));
        zw.add_file(rel, f, deflate);
    }
    zw.finish();
}

} // namespace lsm
