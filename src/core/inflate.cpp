#include "inflate.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace cw {
namespace {

[[noreturn]] void damaged() { throw std::runtime_error("The compressed file is damaged"); }

struct Bits {
    const std::vector<uint8_t>& d;
    size_t at;
    uint32_t held = 0;
    int count = 0;

    int take(int n) {
        while (count < n) {
            if (at >= d.size()) damaged();
            held |= uint32_t(d[at++]) << count;
            count += 8;
        }
        const int v = int(held & ((1u << n) - 1));
        held >>= n;
        count -= n;
        return v;
    }
};

struct Huffman {
    std::array<int, 16> counts{};  // codes of each length
    std::vector<int> symbols;      // in code order

    explicit Huffman(const std::vector<int>& lengths) : symbols(lengths.size()) {
        for (int l : lengths) ++counts[size_t(l)];
        counts[0] = 0;
        std::array<int, 17> first{};
        for (size_t l = 1; l < 16; ++l) first[l + 1] = first[l] + counts[l];
        for (size_t s = 0; s < lengths.size(); ++s)
            if (lengths[s]) symbols[size_t(first[size_t(lengths[s])]++)] = int(s);
    }
    int read(Bits& in) const {
        int code = 0, first = 0, index = 0;
        for (size_t l = 1; l < 16; ++l) {
            code |= in.take(1);
            if (code - first < counts[l]) {
                const int at = index + code - first;
                if (at < 0 || size_t(at) >= symbols.size()) damaged();
                return symbols[size_t(at)];
            }
            index += counts[l];
            first = (first + counts[l]) << 1;
            code <<= 1;
        }
        damaged();
    }
};

// Unpacks the deflated data that starts at `at`.
std::vector<uint8_t> inflate(const std::vector<uint8_t>& d, size_t at, size_t most) {
    static constexpr int kLength[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int kDistance[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                          1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    Bits in{d, at};
    std::vector<uint8_t> out;
    for (bool last = false; !last;) {
        last = in.take(1);
        const int kind = in.take(2);
        if (kind == 0) {  // stored as it is, from the next whole byte
            in.held = 0;
            in.count = 0;
            if (in.at + 4 > d.size()) damaged();
            const size_t n = size_t(d[in.at] | d[in.at + 1] << 8);
            in.at += 4;
            if (in.at + n > d.size() || out.size() + n > most) damaged();
            out.insert(out.end(), d.begin() + std::ptrdiff_t(in.at), d.begin() + std::ptrdiff_t(in.at + n));
            in.at += n;
            continue;
        }
        if (kind == 3) damaged();
        std::vector<int> lengths(288, 8), distances(30, 5);
        if (kind == 1) {
            std::fill(lengths.begin() + 144, lengths.begin() + 256, 9);
            std::fill(lengths.begin() + 256, lengths.begin() + 280, 7);
        } else {
            const int literals = in.take(5) + 257, apart = in.take(5) + 1, codes = in.take(4) + 4;
            static constexpr int kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            std::vector<int> small(19, 0), all;
            for (int i = 0; i < codes; ++i) small[size_t(kOrder[i])] = in.take(3);
            const Huffman reader(small);
            while (int(all.size()) < literals + apart) {
                const int s = reader.read(in);
                if (s == 16 && all.empty()) damaged();
                const int value = s < 16 ? s : s == 16 ? all.back() : 0;
                const int times = s < 16 ? 1 : s == 16 ? in.take(2) + 3 : s == 17 ? in.take(3) + 3 : in.take(7) + 11;
                all.insert(all.end(), size_t(times), value);
            }
            if (int(all.size()) != literals + apart) damaged();
            lengths.assign(all.begin(), all.begin() + literals);
            distances.assign(all.begin() + literals, all.end());
        }
        const Huffman literal(lengths), distance(distances);
        for (int s; (s = literal.read(in)) != 256;) {
            if (s < 256) {
                if (out.size() >= most) damaged();
                out.push_back(uint8_t(s));
                continue;
            }
            s -= 257;
            if (s >= 29) damaged();
            const int n = kLength[s] + in.take(s < 8 || s == 28 ? 0 : s / 4 - 1);
            const int k = distance.read(in);
            if (k >= 30) damaged();
            const size_t back = size_t(kDistance[k] + in.take(k < 4 ? 0 : k / 2 - 1));
            if (back > out.size() || out.size() + size_t(n) > most) damaged();
            for (int i = 0; i < n; ++i) out.push_back(out[out.size() - back]);
        }
    }
    return out;
}

uint32_t crc32(const std::vector<uint8_t>& data) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int bit = 0; bit < 8; ++bit) v = v & 1 ? v >> 1 ^ 0xEDB88320u : v >> 1;
            t[i] = v;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (uint8_t b : data) c = table[(c ^ b) & 255] ^ c >> 8;
    return ~c;
}

}  // namespace

std::vector<uint8_t> gunzip(const std::vector<uint8_t>& d, size_t most) {
    if (d.size() < 18 || d[0] != 0x1F || d[1] != 0x8B || d[2] != 8) damaged();
    size_t at = 10;
    if (d[3] & 4) at += 2 + size_t(d[10] | d[11] << 8);
    for (int flag : {8, 16})  // name and comment, each ending in zero
        if (d[3] & flag) {
            while (at < d.size() && d[at]) ++at;
            ++at;
        }
    if (d[3] & 2) at += 2;
    return inflate(d, at, most);
}

std::vector<ZipEntry> unzip(const std::vector<uint8_t>& d, size_t most) {
    auto le = [&d](size_t at, int bytes) {
        if (at > d.size() || d.size() - at < size_t(bytes)) damaged();
        uint32_t v = 0;
        for (int i = 0; i < bytes; ++i) v |= uint32_t(d[at + size_t(i)]) << (8 * i);
        return v;
    };
    // The list of files is found from the end, where only a comment may follow.
    if (d.size() < 22) damaged();
    size_t end = d.size() - 22;
    while (le(end, 4) != 0x06054B50) {
        if (!end || d.size() - end > 22 + 65535) damaged();
        --end;
    }
    size_t at = le(end + 16, 4);
    std::vector<ZipEntry> out;
    for (uint32_t left = le(end + 10, 2); left; --left) {
        if (le(at, 4) != 0x02014B50) damaged();
        const uint32_t flags = le(at + 8, 2), method = le(at + 10, 2), sum = le(at + 16, 4);
        const size_t packed = le(at + 20, 4), size = le(at + 24, 4), name = le(at + 28, 2), local = le(at + 42, 4);
        if (at + 46 + name > d.size() || (flags & 1) || size > most) damaged();
        ZipEntry entry;
        entry.name.assign(d.begin() + std::ptrdiff_t(at + 46), d.begin() + std::ptrdiff_t(at + 46 + name));
        at += 46 + name + le(at + 30, 2) + le(at + 32, 2);
        if (le(local, 4) != 0x04034B50) damaged();
        const size_t from = local + 30 + le(local + 26, 2) + le(local + 28, 2);
        if (from > d.size() || d.size() - from < packed) damaged();
        if (method == 8) entry.data = inflate(d, from, size);
        else if (method == 0) entry.data.assign(d.begin() + std::ptrdiff_t(from), d.begin() + std::ptrdiff_t(from + packed));
        else damaged();
        if (entry.data.size() != size || crc32(entry.data) != sum) damaged();
        most -= size;
        out.push_back(std::move(entry));
    }
    return out;
}

}  // namespace cw
