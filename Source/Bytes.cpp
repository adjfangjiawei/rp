#include "Bytes.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <queue>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rp {

    namespace {

        std::unordered_map<std::string, std::weak_ptr<Bytes>>& mappings() {
            static std::unordered_map<std::string, std::weak_ptr<Bytes>> all;
            return all;
        }

        std::string identityOf(const struct stat& info) { return std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino); }

    }  // namespace

    std::string fileIdentity(const std::string& path) {
        struct stat info {};
        return stat(path.c_str(), &info) == 0 ? identityOf(info) : "";
    }

    std::shared_ptr<Bytes> Bytes::mapped(const std::string& path) {
        auto it = mappings().find(fileIdentity(path));
        return it == mappings().end() ? nullptr : it->second.lock();
    }

    std::shared_ptr<Bytes> Bytes::map(const std::string& path) {
        if (auto existing = mapped(path)) return existing;
        const int file = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        if (file < 0) return nullptr;
        auto result = std::make_shared<Bytes>();
        result->file = file;  // 此后由析构函数关闭
        struct stat info {};
        if (fstat(file, &info) != 0) return nullptr;
        if (!S_ISREG(info.st_mode)) {
            errno = EINVAL;
            return nullptr;
        }
        result->length = static_cast<size_t>(info.st_size);
        try {
            result->reserve(result->length);
        } catch (const std::runtime_error&) {
            return nullptr;
        }
        result->identity = identityOf(info);
        mappings()[result->identity] = result;
        return result;
    }

    Bytes::~Bytes() {
        if (base) munmap(base, capacity);
        if (file >= 0) close(file);
        if (!identity.empty()) mappings().erase(identity);
    }

    // 映射可以超出文件的末尾，文件变长后多出的部分就能使用，不必每次重新映射
    void Bytes::reserve(size_t size) {
        if (base && size <= capacity) return;
        constexpr size_t page = 1 << 16;
        const size_t wanted = (size + size / 2 + page) / page * page;
        void* fresh = mmap(nullptr, wanted, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
        if (fresh == MAP_FAILED) throw std::runtime_error(std::strerror(errno));
        if (base) munmap(base, capacity);
        base = static_cast<char*>(fresh);
        capacity = wanted;
    }

    void Bytes::set(size_t position, unsigned char value) { (isMapped() ? base : memory.data())[position] = static_cast<char>(value); }

    void Bytes::splice(size_t position, size_t count, std::string_view content) {
        const std::string_view whole = view();
        std::string copy;
        if (!content.empty() && content.data() >= whole.data() && content.data() < whole.data() + whole.size()) {
            copy = content;
            content = copy;
        }
        if (!isMapped()) {
            memory.replace(position, count, content);
            return;
        }
        const size_t old = length;
        const size_t next = old - count + content.size();
        if (next > old) {
            reserve(next);
            // 立即分配磁盘空间，否则磁盘已满时写入映射会使程序崩溃
            const int failure = posix_fallocate(file, static_cast<off_t>(old), static_cast<off_t>(next - old));
            if (failure != 0) throw std::runtime_error(std::strerror(failure));
        }
        std::memmove(base + position + content.size(), base + position + count, old - position - count);
        if (!content.empty()) std::memcpy(base + position, content.data(), content.size());
        if (next < old && ftruncate(file, static_cast<off_t>(next)) != 0) throw std::runtime_error(std::strerror(errno));
        length = next;
    }

    // ---- 校验和 ----

    std::uint32_t crc32(std::string_view content, std::uint32_t seed) {
        // tables[k][b] 是字节 b 之后再有 k 个 0 时的结果，一次处理 8 个字节
        static const auto tables = [] {
            std::array<std::array<std::uint32_t, 256>, 8> result{};
            for (std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t value = i;
                for (int bit = 0; bit < 8; ++bit) value = value >> 1 ^ (value & 1 ? 0xEDB88320U : 0U);
                result[0][i] = value;
            }
            for (size_t k = 1; k < 8; ++k) {
                for (size_t i = 0; i < 256; ++i) result[k][i] = result[k - 1][i] >> 8 ^ result[0][result[k - 1][i] & 255];
            }
            return result;
        }();
        std::uint32_t crc = ~seed;
        auto* data = reinterpret_cast<const unsigned char*>(content.data());
        size_t size = content.size();
        for (; size >= 8; size -= 8, data += 8) {
            const std::uint32_t low = crc ^ (data[0] | data[1] << 8 | data[2] << 16 | static_cast<std::uint32_t>(data[3]) << 24);
            crc = tables[7][low & 255] ^ tables[6][low >> 8 & 255] ^ tables[5][low >> 16 & 255] ^ tables[4][low >> 24] ^
                  tables[3][data[4]] ^ tables[2][data[5]] ^ tables[1][data[6]] ^ tables[0][data[7]];
        }
        for (; size > 0; --size, ++data) crc = crc >> 8 ^ tables[0][(crc ^ *data) & 255];
        return ~crc;
    }

    // ---- DEFLATE（RFC 1951）----

    namespace {

        constexpr int maxBits = 15;
        constexpr std::array<int, 29> lengthBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        constexpr std::array<int, 29> lengthExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        constexpr std::array<int, 30> distanceBase{1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                                   193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        constexpr std::array<int, 30> distanceExtra{0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        constexpr std::array<int, 19> lengthOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

        // 由各个符号的位数得到编码，已按写入的次序反转。位数超过容量时返回空
        std::optional<std::vector<unsigned>> codesOf(const std::vector<int>& lengths) {
            std::array<unsigned, maxBits + 2> next{};
            for (int length : lengths) ++next[static_cast<size_t>(length) + 1];
            next[1] = 0;  // 位数为 0 的不使用
            unsigned code = 0;
            for (size_t bits = 1; bits <= maxBits; ++bits) {
                const unsigned count = next[bits + 1];
                next[bits] = code;
                if (code + count > 1U << bits) return std::nullopt;
                code = (code + count) << 1;
            }
            std::vector<unsigned> codes(lengths.size());
            for (size_t i = 0; i < lengths.size(); ++i) {
                if (lengths[i] == 0) continue;
                unsigned value = next[static_cast<size_t>(lengths[i])]++;
                for (int bit = 0; bit < lengths[i]; ++bit, value >>= 1) codes[i] = codes[i] << 1 | (value & 1);
            }
            return codes;
        }

        std::vector<int> fixedLengths() {
            std::vector<int> lengths(288, 8);
            std::fill(lengths.begin() + 144, lengths.begin() + 256, 9);
            std::fill(lengths.begin() + 256, lengths.begin() + 280, 7);
            return lengths;
        }

        struct Damaged {};

        class Reader {
          public:
            explicit Reader(std::string_view source) : source(source) {}

            unsigned bits(int count) {
                fill();
                if (available < count) throw Damaged{};
                const auto result = static_cast<unsigned>(buffer & ((1ULL << count) - 1));
                skip(count);
                return result;
            }

            // 接下来的 maxBits 位，不足时补 0
            unsigned peek() {
                fill();
                return static_cast<unsigned>(buffer & ((1U << maxBits) - 1));
            }

            void skip(int count) {
                if (available < count) throw Damaged{};
                buffer >>= count;
                available -= count;
            }

            void align() { skip(available & 7); }

            std::string_view take(size_t count) {
                position -= static_cast<size_t>(available / 8);
                buffer = 0;
                available = 0;
                if (source.size() - position < count) throw Damaged{};
                position += count;
                return source.substr(position - count, count);
            }

          private:
            std::string_view source;
            size_t position = 0;
            std::uint64_t buffer = 0;
            int available = 0;

            void fill() {
                while (available <= 56 && position < source.size()) {
                    buffer |= static_cast<std::uint64_t>(static_cast<unsigned char>(source[position++])) << available;
                    available += 8;
                }
            }
        };

        // 用接下来的若干位直接查出符号
        class Decoder {
          public:
            explicit Decoder(const std::vector<int>& lengths) {
                const auto codes = codesOf(lengths);
                if (!codes) throw Damaged{};
                const int longest = std::max(1, *std::max_element(lengths.begin(), lengths.end()));
                table.resize(size_t{1} << longest);
                for (size_t i = 0; i < lengths.size(); ++i) {
                    if (lengths[i] == 0) continue;
                    for (size_t k = (*codes)[i]; k < table.size(); k += size_t{1} << lengths[i]) {
                        table[k] = {static_cast<std::uint16_t>(i), static_cast<std::uint8_t>(lengths[i])};
                    }
                }
            }

            unsigned read(Reader& reader) const {
                const Entry entry = table[reader.peek() & (table.size() - 1)];
                if (entry.length == 0) throw Damaged{};
                reader.skip(entry.length);
                return entry.symbol;
            }

          private:
            struct Entry {
                std::uint16_t symbol = 0;
                std::uint8_t length = 0;
            };
            std::vector<Entry> table;
        };

        std::pair<Decoder, Decoder> readDecoders(Reader& reader) {
            const size_t literals = reader.bits(5) + 257;
            const size_t distances = reader.bits(5) + 1;
            const size_t count = reader.bits(4) + 4;
            std::vector<int> lengths(19);
            for (size_t i = 0; i < count; ++i) lengths[static_cast<size_t>(lengthOrder[i])] = static_cast<int>(reader.bits(3));
            const Decoder decoder(lengths);
            lengths.clear();
            while (lengths.size() < literals + distances) {
                const unsigned symbol = decoder.read(reader);
                if (symbol < 16) {
                    lengths.push_back(static_cast<int>(symbol));
                    continue;
                }
                if (symbol == 16 && lengths.empty()) throw Damaged{};
                const int value = symbol == 16 ? lengths.back() : 0;
                const unsigned repeat = symbol == 16 ? 3 + reader.bits(2) : symbol == 17 ? 3 + reader.bits(3) : 11 + reader.bits(7);
                lengths.insert(lengths.end(), repeat, value);
            }
            if (lengths.size() != literals + distances) throw Damaged{};
            const auto middle = lengths.begin() + static_cast<std::ptrdiff_t>(literals);
            return {Decoder({lengths.begin(), middle}), Decoder({middle, lengths.end()})};
        }

        void inflateBlock(Reader& reader, const Decoder& literals, const Decoder& distances, std::string& out) {
            while (true) {
                const unsigned symbol = literals.read(reader);
                if (symbol < 256) {
                    out += static_cast<char>(symbol);
                    continue;
                }
                if (symbol == 256) return;
                if (symbol > 285) throw Damaged{};
                const size_t length = static_cast<size_t>(lengthBase[symbol - 257]) + reader.bits(lengthExtra[symbol - 257]);
                const unsigned code = distances.read(reader);
                if (code > 29) throw Damaged{};
                const size_t distance = static_cast<size_t>(distanceBase[code]) + reader.bits(distanceExtra[code]);
                if (distance > out.size()) throw Damaged{};
                for (size_t i = 0; i < length; ++i) out += out[out.size() - distance];  // 可以与新写出的重叠
            }
        }

        class Writer {
          public:
            std::string out;

            void bits(unsigned value, int count) {
                buffer |= static_cast<std::uint64_t>(value) << used;
                for (used += count; used >= 8; used -= 8, buffer >>= 8) out += static_cast<char>(buffer & 255);
            }

            void finish() {
                if (used > 0) bits(0, 8 - used);
            }

          private:
            std::uint64_t buffer = 0;
            int used = 0;
        };

        // 哈夫曼编码的位数，不超过 limit
        std::vector<int> huffman(std::vector<unsigned> counts, int limit) {
            std::vector<int> lengths(counts.size());
            while (true) {
                struct Node {
                    unsigned long long count;
                    size_t index;
                    bool operator>(const Node& other) const { return std::pair(count, index) > std::pair(other.count, other.index); }
                };
                std::priority_queue<Node, std::vector<Node>, std::greater<>> queue;
                std::vector<size_t> parents(counts.size());
                for (size_t i = 0; i < counts.size(); ++i) {
                    if (counts[i] > 0) queue.push({counts[i], i});
                }
                if (queue.size() == 1) {  // 至少要有 1 位
                    lengths[queue.top().index] = 1;
                    return lengths;
                }
                while (queue.size() > 1) {
                    const Node first = queue.top();
                    queue.pop();
                    const Node second = queue.top();
                    queue.pop();
                    parents[first.index] = parents[second.index] = parents.size();
                    queue.push({first.count + second.count, parents.size()});
                    parents.push_back(0);
                }
                std::vector<int> depths(parents.size());
                for (size_t i = parents.size() - 1; i-- > 0;) {
                    if (parents[i] > 0) depths[i] = depths[parents[i]] + 1;
                }
                if (depths.empty() || *std::max_element(depths.begin(), depths.end()) <= limit) {
                    std::copy_n(depths.begin(), std::min(depths.size(), lengths.size()), lengths.begin());
                    return lengths;
                }
                for (unsigned& count : counts) count = (count + 1) / 2;  // 相差小一些，位数就更接近
            }
        }

        struct Token {
            std::uint16_t length;    // 0 表示单个字节
            std::uint16_t distance;  // 或者这个字节
        };

        template <size_t size>
        size_t symbolOf(const std::array<int, size>& bases, int value) {
            return static_cast<size_t>(std::upper_bound(bases.begin(), bases.end(), value) - bases.begin()) - 1;
        }

        void deflateBlock(Writer& writer, const std::vector<Token>& tokens, bool last) {
            std::vector<unsigned> literalCounts(286), distanceCounts(30);
            literalCounts[256] = 1;
            for (const Token& token : tokens) {
                if (token.length == 0) {
                    ++literalCounts[token.distance];
                } else {
                    ++literalCounts[257 + symbolOf(lengthBase, token.length)];
                    ++distanceCounts[symbolOf(distanceBase, token.distance)];
                }
            }
            distanceCounts[0] += distanceCounts == std::vector<unsigned>(30);
            const std::vector<int> literals = huffman(literalCounts, maxBits);
            const std::vector<int> distances = huffman(distanceCounts, maxBits);

            // 编码的位数本身也要压缩，这里只合并连续的 0
            std::vector<int> all = literals;
            all.insert(all.end(), distances.begin(), distances.end());
            std::vector<std::pair<int, int>> steps;  // 符号和附加的值
            std::vector<unsigned> counts(19);
            for (size_t i = 0; i < all.size();) {
                size_t zeros = 0;
                while (i + zeros < all.size() && zeros < 138 && all[i + zeros] == 0) ++zeros;
                if (zeros >= 11) {
                    steps.emplace_back(18, static_cast<int>(zeros) - 11);
                } else if (zeros >= 3) {
                    steps.emplace_back(17, static_cast<int>(zeros) - 3);
                } else {
                    steps.emplace_back(all[i], 0);
                    zeros = 1;
                }
                ++counts[static_cast<size_t>(steps.back().first)];
                i += zeros;
            }
            const std::vector<int> lengths = huffman(counts, 7);
            writer.bits(last ? 1 : 0, 1);
            writer.bits(2, 2);
            writer.bits(static_cast<unsigned>(literals.size()) - 257, 5);
            writer.bits(static_cast<unsigned>(distances.size()) - 1, 5);
            writer.bits(19 - 4, 4);
            for (int i : lengthOrder) writer.bits(static_cast<unsigned>(lengths[static_cast<size_t>(i)]), 3);
            const std::vector<unsigned> codes = *codesOf(lengths);
            for (const auto& [symbol, extra] : steps) {
                const auto i = static_cast<size_t>(symbol);
                writer.bits(codes[i], lengths[i]);
                if (symbol == 17) writer.bits(static_cast<unsigned>(extra), 3);
                if (symbol == 18) writer.bits(static_cast<unsigned>(extra), 7);
            }

            const std::vector<unsigned> literalCodes = *codesOf(literals);
            const std::vector<unsigned> distanceCodes = *codesOf(distances);
            for (const Token& token : tokens) {
                if (token.length == 0) {
                    writer.bits(literalCodes[token.distance], literals[token.distance]);
                    continue;
                }
                const size_t length = symbolOf(lengthBase, token.length);
                writer.bits(literalCodes[257 + length], literals[257 + length]);
                writer.bits(static_cast<unsigned>(token.length - lengthBase[length]), lengthExtra[length]);
                const size_t distance = symbolOf(distanceBase, token.distance);
                writer.bits(distanceCodes[distance], distances[distance]);
                writer.bits(static_cast<unsigned>(token.distance - distanceBase[distance]), distanceExtra[distance]);
            }
            writer.bits(literalCodes[256], literals[256]);
        }

    }  // namespace

    std::optional<std::string> inflate(std::string_view content) {
        std::string out;
        try {
            Reader reader(content);
            for (bool last = false; !last;) {
                last = reader.bits(1) != 0;
                const unsigned kind = reader.bits(2);
                if (kind == 0) {
                    reader.align();
                    const unsigned size = reader.bits(16);
                    if ((reader.bits(16) ^ 0xFFFFU) != size) return std::nullopt;
                    out += reader.take(size);
                } else if (kind == 1) {
                    static const Decoder literals(fixedLengths());
                    static const Decoder distances(std::vector<int>(30, 5));
                    inflateBlock(reader, literals, distances, out);
                } else if (kind == 2) {
                    const auto [literals, distances] = readDecoders(reader);
                    inflateBlock(reader, literals, distances, out);
                } else {
                    return std::nullopt;
                }
            }
        } catch (const Damaged&) {
            return std::nullopt;
        }
        return out;
    }

    std::string deflate(std::string_view content) {
        constexpr size_t window = 32768;
        constexpr size_t longest = 258;
        constexpr int maxTries = 32;  // 查找重复内容时最多比较的次数
        constexpr size_t blockSize = 1 << 16;
        Writer writer;
        std::vector<Token> tokens;
        std::vector<long long> heads(1 << 15, -1);  // 以这 3 个字节开头的最近位置
        std::vector<long long> previous(window, -1);
        const auto size = content.size();
        auto byte = [&](size_t i) { return static_cast<unsigned>(static_cast<unsigned char>(content[i])); };
        auto remember = [&](size_t i) {
            if (i + 3 > size) return;
            const size_t slot = ((byte(i) << 16 | byte(i + 1) << 8 | byte(i + 2)) * 2654435761U) >> 17;
            previous[i % window] = std::exchange(heads[slot], static_cast<long long>(i));
        };
        for (size_t i = 0; i < size;) {
            size_t best = 0;
            size_t distance = 0;
            const size_t most = std::min(longest, size - i);
            remember(i);
            long long candidate = i + 3 <= size ? previous[i % window] : -1;
            for (int tries = 0; tries < maxTries && candidate >= 0 && i - static_cast<size_t>(candidate) < window; ++tries) {
                const auto from = static_cast<size_t>(candidate);
                if (best < most && content[from + best] == content[i + best]) {
                    size_t length = 0;
                    while (length < most && content[from + length] == content[i + length]) ++length;
                    if (length > best) {
                        best = length;
                        distance = i - from;
                    }
                }
                const long long next = previous[from % window];
                if (next >= candidate) break;  // 已被覆盖
                candidate = next;
            }
            if (best >= 3) {
                tokens.push_back({static_cast<std::uint16_t>(best), static_cast<std::uint16_t>(distance)});
                for (size_t k = 1; k < best; ++k) remember(i + k);
                i += best;
            } else {
                tokens.push_back({0, static_cast<std::uint16_t>(byte(i))});
                ++i;
            }
            if (tokens.size() == blockSize) {
                deflateBlock(writer, tokens, false);
                tokens.clear();
            }
        }
        deflateBlock(writer, tokens, true);
        writer.finish();
        return std::move(writer.out);
    }

}  // namespace rp
