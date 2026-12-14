#include "updater.hpp"

#include <shellapi.h>

namespace luqri {

namespace {

struct SemVer {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;
    std::string prerelease;
};

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    return luqri::StartsWithIgnoreCase(a, b);
}

std::optional<uint32_t> ParseUint32Token(std::string_view tok) noexcept {
    if (tok.empty() || tok.size() > 9) return std::nullopt;
    uint64_t val = 0;
    for (char c : tok) {
        if (c < '0' || c > '9') return std::nullopt;
        val = val * 10 + static_cast<uint64_t>(c - '0');
    }
    if (val > 0xFFFFFFFFULL) return std::nullopt;
    return static_cast<uint32_t>(val);
}

std::optional<SemVer> ParseSemVer(std::string_view raw) noexcept {
    std::string_view s = TrimAscii(raw);
    if (!s.empty() && (s.front() == 'v' || s.front() == 'V')) {
        s.remove_prefix(1);
    }
    if (s.empty()) return std::nullopt;

    size_t plusPos = s.find('+');
    if (plusPos != std::string_view::npos) {
        s = s.substr(0, plusPos);
    }

    std::string_view core = s;
    std::string_view pre;
    size_t dashPos = s.find('-');
    if (dashPos != std::string_view::npos) {
        core = s.substr(0, dashPos);
        pre = s.substr(dashPos + 1);
        if (pre.empty()) return std::nullopt;
    }

    size_t d1 = core.find('.');
    if (d1 == std::string_view::npos) return std::nullopt;
    size_t d2 = core.find('.', d1 + 1);

    auto maj = ParseUint32Token(core.substr(0, d1));
    if (!maj) return std::nullopt;

    std::optional<uint32_t> min;
    std::optional<uint32_t> pat = 0u;
    if (d2 == std::string_view::npos) {
        min = ParseUint32Token(core.substr(d1 + 1));
    } else {
        size_t d3 = core.find('.', d2 + 1);
        min = ParseUint32Token(core.substr(d1 + 1, d2 - d1 - 1));
        std::string_view patchPart = (d3 == std::string_view::npos)
                                         ? core.substr(d2 + 1)
                                         : core.substr(d2 + 1, d3 - d2 - 1);
        pat = ParseUint32Token(patchPart);
    }
    if (!min || !pat) return std::nullopt;

    SemVer out;
    out.major = *maj;
    out.minor = *min;
    out.patch = *pat;
    out.prerelease.assign(pre);
    return out;
}

int ComparePrerelease(std::string_view a, std::string_view b) noexcept {
    if (a.empty() && b.empty()) return 0;
    if (a.empty()) return 1;  // Normal release > prerelease
    if (b.empty()) return -1;

    size_t ia = 0;
    size_t ib = 0;
    while (ia < a.size() && ib < b.size()) {
        size_t na = a.find('.', ia);
        size_t nb = b.find('.', ib);
        std::string_view ta = (na == std::string_view::npos) ? a.substr(ia) : a.substr(ia, na - ia);
        std::string_view tb = (nb == std::string_view::npos) ? b.substr(ib) : b.substr(ib, nb - ib);

        auto ua = ParseUint32Token(ta);
        auto ub = ParseUint32Token(tb);
        if (ua && ub) {
            if (*ua != *ub) return (*ua < *ub) ? -1 : 1;
        } else if (ua && !ub) {
            return -1; // Numeric identifiers have lower precedence than alphanumeric
        } else if (!ua && ub) {
            return 1;
        } else if (ta != tb) {
            return (ta < tb) ? -1 : 1;
        }

        ia = (na == std::string_view::npos) ? a.size() : (na + 1);
        ib = (nb == std::string_view::npos) ? b.size() : (nb + 1);
    }
    if (ia < a.size()) return 1;
    if (ib < b.size()) return -1;
    return 0;
}

int CompareSemVer(const SemVer& a, const SemVer& b) noexcept {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;
    return ComparePrerelease(a.prerelease, b.prerelease);
}

bool IsAllowedUpdateUrl(std::string_view url, bool allowLoopbackHttp) noexcept {
    std::string_view u = TrimAscii(url);
    if (StartsWithIgnoreCase(u, "https://") && u.size() > 10) {
        return true;
    }
    if (allowLoopbackHttp) {
        if (StartsWithIgnoreCase(u, "http://127.0.0.1:") ||
            StartsWithIgnoreCase(u, "http://127.0.0.1/") ||
            StartsWithIgnoreCase(u, "http://localhost:") ||
            StartsWithIgnoreCase(u, "http://localhost/")) {
            return true;
        }
    }
    return false;
}

std::string NormalizeSha256Hex(std::string_view raw) {
    std::string_view s = TrimAscii(raw);
    if (StartsWithIgnoreCase(s, "sha256:")) {
        s = TrimAscii(s.substr(7));
    }
    if (s.size() != 64) {
        throw AppError("更新清单中的 SHA-256 校验值格式无效。");
    }
    std::string out;
    out.reserve(64);
    for (char c : s) {
        if (c >= '0' && c <= '9') {
            out.push_back(c);
        } else if (c >= 'a' && c <= 'f') {
            out.push_back(c);
        } else if (c >= 'A' && c <= 'F') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            throw AppError("更新清单中的 SHA-256 包含非法字符。");
        }
    }
    return out;
}

std::string SanitizeVersionFileToken(std::string_view ver) {
    std::string out;
    out.reserve(ver.size());
    for (char c : ver) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '.' || c == '-' || c == '_') {
            out.push_back(c);
        }
    }
    return out.empty() ? "latest" : out;
}

// ======================== IEEE 802.3 CRC-32 & RFC 1951 DEFLATE ========================

uint32_t ComputeCrc32(std::span<const uint8_t> data) noexcept {
    static const std::array<uint32_t, 256> table = []() noexcept {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();

    uint32_t crc = 0xFFFFFFFFu;
    for (uint8_t b : data) {
        crc = table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

uint16_t ReadLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    int bitPos = 0;

    uint32_t ReadBits(int count) {
        uint32_t val = 0;
        for (int i = 0; i < count; ++i) {
            if (bytePos >= size) {
                throw AppError("便携更新压缩包数据流不完整。");
            }
            uint32_t bit = (data[bytePos] >> bitPos) & 1u;
            val |= (bit << i);
            if (++bitPos == 8) {
                bitPos = 0;
                ++bytePos;
            }
        }
        return val;
    }

    void AlignToByte() noexcept {
        if (bitPos != 0) {
            bitPos = 0;
            ++bytePos;
        }
    }
};

struct HuffmanTree {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<uint16_t> symbols;

    void Build(std::span<const uint8_t> lengths) {
        count.fill(0);
        for (uint8_t len : lengths) {
            if (len > kMaxBits) {
                throw AppError("便携更新包 Huffman 编码树无效。");
            }
            if (len > 0) {
                ++count[len];
            }
        }

        int left = 1;
        for (int bits = 1; bits <= kMaxBits; ++bits) {
            left <<= 1;
            left -= count[bits];
            if (left < 0) {
                throw AppError("便携更新包 Huffman 编码树溢出。");
            }
        }

        std::array<int, kMaxBits + 1> offs{};
        int total = 0;
        for (int bits = 1; bits <= kMaxBits; ++bits) {
            offs[bits] = total;
            total += count[bits];
        }

        symbols.assign(static_cast<size_t>(total), 0);
        for (size_t sym = 0; sym < lengths.size(); ++sym) {
            uint8_t len = lengths[sym];
            if (len != 0) {
                symbols[static_cast<size_t>(offs[len]++)] = static_cast<uint16_t>(sym);
            }
        }
    }

    uint16_t Decode(BitReader& br) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code |= static_cast<int>(br.ReadBits(1));
            int c = count[static_cast<size_t>(len)];
            if (code - first < c) {
                return symbols[static_cast<size_t>(index + (code - first))];
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        throw AppError("便携更新包 Huffman 解码失败。");
    }
};

std::vector<uint8_t> InflateDeflateStream(std::span<const uint8_t> compressed,
                                          size_t expectedSize,
                                          size_t maxOutputBytes) {
    if (expectedSize > maxOutputBytes) {
        throw AppError("便携更新包解压体积超出安全限制。");
    }

    static constexpr std::array<uint16_t, 29> kLenBase{{
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    }};
    static constexpr std::array<uint8_t, 29> kLenExtra{{
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    }};
    static constexpr std::array<uint16_t, 30> kDistBase{{
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    }};
    static constexpr std::array<uint8_t, 30> kDistExtra{{
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    }};
    static constexpr std::array<uint8_t, 19> kCodeLenOrder{{
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    }};

    BitReader br{compressed.data(), compressed.size(), 0, 0};
    std::vector<uint8_t> out;
    out.reserve(expectedSize);

    bool finalBlock = false;
    while (!finalBlock) {
        finalBlock = (br.ReadBits(1) != 0);
        uint32_t btype = br.ReadBits(2);

        if (btype == 0) {
            br.AlignToByte();
            if (br.bytePos + 4 > br.size) {
                throw AppError("便携更新包未压缩块头部损坏。");
            }
            uint16_t len = ReadLe16(br.data + br.bytePos);
            uint16_t nlen = ReadLe16(br.data + br.bytePos + 2);
            br.bytePos += 4;
            if ((len ^ nlen) != 0xFFFFu || br.bytePos + len > br.size) {
                throw AppError("便携更新包未压缩块长度校验失败。");
            }
            if (out.size() + len > maxOutputBytes) {
                throw AppError("便携更新包解压大小超出上限。");
            }
            out.insert(out.end(), br.data + br.bytePos, br.data + br.bytePos + len);
            br.bytePos += len;
        } else if (btype == 1 || btype == 2) {
            HuffmanTree litLenTree;
            HuffmanTree distTree;

            if (btype == 1) {
                std::array<uint8_t, 288> litLens{};
                for (size_t i = 0; i <= 143; ++i) litLens[i] = 8;
                for (size_t i = 144; i <= 255; ++i) litLens[i] = 9;
                for (size_t i = 256; i <= 279; ++i) litLens[i] = 7;
                for (size_t i = 280; i <= 287; ++i) litLens[i] = 8;
                std::array<uint8_t, 32> distLens{};
                distLens.fill(5);
                litLenTree.Build(litLens);
                distTree.Build(distLens);
            } else {
                uint32_t hlit = br.ReadBits(5) + 257;
                uint32_t hdist = br.ReadBits(5) + 1;
                uint32_t hclen = br.ReadBits(4) + 4;
                if (hlit > 286 || hdist > 32) {
                    throw AppError("便携更新包动态 Huffman 参数无效。");
                }

                std::array<uint8_t, 19> codeLenLens{};
                for (uint32_t i = 0; i < hclen; ++i) {
                    codeLenLens[kCodeLenOrder[i]] = static_cast<uint8_t>(br.ReadBits(3));
                }
                HuffmanTree codeLenTree;
                codeLenTree.Build(codeLenLens);

                std::vector<uint8_t> allLens(hlit + hdist, 0);
                size_t idx = 0;
                while (idx < allLens.size()) {
                    uint16_t sym = codeLenTree.Decode(br);
                    if (sym <= 15) {
                        allLens[idx++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) throw AppError("便携更新包 Huffman 游程编码无效。");
                        uint32_t rep = br.ReadBits(2) + 3;
                        uint8_t prev = allLens[idx - 1];
                        if (idx + rep > allLens.size()) throw AppError("便携更新包 Huffman 游程越界。");
                        for (uint32_t r = 0; r < rep; ++r) allLens[idx++] = prev;
                    } else if (sym == 17) {
                        uint32_t rep = br.ReadBits(3) + 3;
                        if (idx + rep > allLens.size()) throw AppError("便携更新包 Huffman 零游程越界。");
                        idx += rep;
                    } else if (sym == 18) {
                        uint32_t rep = br.ReadBits(7) + 11;
                        if (idx + rep > allLens.size()) throw AppError("便携更新包 Huffman 长零游程越界。");
                        idx += rep;
                    } else {
                        throw AppError("便携更新包出现未知长度符号。");
                    }
                }

                litLenTree.Build(std::span<const uint8_t>(allLens.data(), hlit));
                distTree.Build(std::span<const uint8_t>(allLens.data() + hlit, hdist));
            }

            while (true) {
                uint16_t sym = litLenTree.Decode(br);
                if (sym < 256) {
                    if (out.size() + 1 > maxOutputBytes) {
                        throw AppError("便携更新包解压输出越界。");
                    }
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else if (sym <= 285) {
                    size_t lenIdx = static_cast<size_t>(sym - 257);
                    size_t matchLen = kLenBase[lenIdx] + br.ReadBits(kLenExtra[lenIdx]);

                    uint16_t distSym = distTree.Decode(br);
                    if (distSym >= 30) {
                        throw AppError("便携更新包 LZ77 距离符号无效。");
                    }
                    size_t matchDist = kDistBase[distSym] + br.ReadBits(kDistExtra[distSym]);
                    if (matchDist == 0 || matchDist > out.size()) {
                        throw AppError("便携更新包 LZ77 字典回溯越界。");
                    }
                    if (out.size() + matchLen > maxOutputBytes) {
                        throw AppError("便携更新包解压输出越界。");
                    }
                    for (size_t k = 0; k < matchLen; ++k) {
                        out.push_back(out[out.size() - matchDist]);
                    }
                } else {
                    throw AppError("便携更新包出现非法字面量长度符号。");
                }
            }
        } else {
            throw AppError("便携更新包出现保留的 DEFLATE 块类型。");
        }
    }

    return out;
}

std::string_view EntryBaseName(std::string_view entryPath) noexcept {
    size_t slash = entryPath.find_last_of("/\\");
    return (slash == std::string_view::npos) ? entryPath : entryPath.substr(slash + 1);
}

void ValidatePeExecutableForCurrentArch(std::span<const uint8_t> exeBytes) {
    if (exeBytes.size() < 65536 || exeBytes[0] != 'M' || exeBytes[1] != 'Z') {
        throw AppError("更新包中的可执行文件格式无效 (非 PE 程序)。");
    }
    uint32_t peOffset = ReadLe32(exeBytes.data() + 0x3C);
    if (peOffset < 0x40 || static_cast<size_t>(peOffset) + 24 > exeBytes.size()) {
        throw AppError("更新包中的 PE 头部偏移无效。");
    }
    if (exeBytes[peOffset] != 'P' || exeBytes[peOffset + 1] != 'E' ||
        exeBytes[peOffset + 2] != 0 || exeBytes[peOffset + 3] != 0) {
        throw AppError("更新包中的 PE 签名无效。");
    }
    uint16_t machine = ReadLe16(exeBytes.data() + peOffset + 4);
#if defined(_M_ARM64)
    constexpr uint16_t kExpectedMachine = 0xAA64; // IMAGE_FILE_MACHINE_ARM64
#else
    constexpr uint16_t kExpectedMachine = 0x8664; // IMAGE_FILE_MACHINE_AMD64
#endif
    if (machine != kExpectedMachine) {
        throw AppError("更新包可执行文件的处理器架构与当前程序不匹配。");
    }
}

void ValidatePeHeader(std::span<const uint8_t> exeBytes) {
    if (exeBytes.size() < 65536 || exeBytes[0] != 'M' || exeBytes[1] != 'Z') {
        throw AppError("下载的安装包格式无效 (非有效 Windows 安装程序)。");
    }
    uint32_t peOffset = ReadLe32(exeBytes.data() + 0x3C);
    if (peOffset < 0x40 || static_cast<size_t>(peOffset) + 24 > exeBytes.size() ||
        exeBytes[peOffset] != 'P' || exeBytes[peOffset + 1] != 'E' ||
        exeBytes[peOffset + 2] != 0 || exeBytes[peOffset + 3] != 0) {
        throw AppError("下载的安装包 PE 签名损坏。");
    }
}

bool IsDirectoryWritable(const std::filesystem::path& dir) noexcept {
    if (dir.empty()) return false;
    std::filesystem::path probe = dir / (L".luqri_write_" + ToWide(RandomHex(4)) + L".tmp");
    UniqueHandle h(CreateFileW(probe.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                               nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                               nullptr));
    return h.IsValid();
}

std::filesystem::path UpdatesCacheDirectory() {
    return AppDataDirectory() / L"updates";
}

} // namespace

// ======================== Public API ========================

JsonValue UpdateStatusSnapshot::ToJson() const {
    JsonValue j = JsonValue::Object();
    j.Set("Phase", static_cast<int64_t>(phase));
    if (!latestVersion.empty()) j.Set("LatestVersion", latestVersion);
    if (!releaseUrl.empty()) j.Set("ReleaseUrl", releaseUrl);
    if (!notes.empty()) j.Set("Notes", notes);
    j.Set("Progress", static_cast<int64_t>(progressPercent));
    if (manualUpgradeRequired) j.Set("ManualUpgrade", true);
    if (!error.empty()) j.Set("Error", error);
    return j;
}

UpdateStatusSnapshot UpdateStatusSnapshot::FromJson(const JsonValue& j) {
    UpdateStatusSnapshot s;
    s.phase = static_cast<UpdatePhase>(j.Field("Phase").AsInt(0));
    s.latestVersion = j.Str("LatestVersion");
    s.releaseUrl = j.Str("ReleaseUrl");
    s.notes = j.Str("Notes");
    s.progressPercent = static_cast<int>(j.Field("Progress").AsInt(-1));
    s.manualUpgradeRequired = j.Field("ManualUpgrade").AsBool(false);
    s.error = j.Str("Error");
    return s;
}

const char* CurrentArchKey() noexcept {
#if defined(_M_ARM64)
    return "arm64";
#else
    return "x64";
#endif
}

const char* EditionManifestKey(AppEdition edition) noexcept {
    return (edition == AppEdition::Portable) ? "portable" : "setup";
}

const wchar_t* EditionDisplayTitle(AppEdition edition) noexcept {
    return (edition == AppEdition::Portable) ? L"便携版" : L"安装版";
}

int CompareVersionStrings(std::string_view a, std::string_view b) noexcept {
    auto va = ParseSemVer(a);
    auto vb = ParseSemVer(b);
    if (va && vb) {
        return CompareSemVer(*va, *vb);
    }
    if (va && !vb) return 1;
    if (!va && vb) return -1;
    return 0;
}

std::string ResolveManifestUrl(bool* outAllowLoopbackHttp) {
    if (outAllowLoopbackHttp) *outAllowLoopbackHttp = false;
    wchar_t buf[1024]{};
    DWORD len = GetEnvironmentVariableW(L"LUQRI_UPDATE_URL", buf, 1024);
    if (len > 0 && len < 1024) {
        std::string custom = std::string(TrimAscii(ToUtf8(std::wstring_view(buf, len))));
        if (!custom.empty()) {
            bool isLoopback = StartsWithIgnoreCase(custom, "http://127.0.0.1:") ||
                              StartsWithIgnoreCase(custom, "http://127.0.0.1/") ||
                              StartsWithIgnoreCase(custom, "http://localhost:") ||
                              StartsWithIgnoreCase(custom, "http://localhost/");
            if (outAllowLoopbackHttp) *outAllowLoopbackHttp = isLoopback;
            return custom;
        }
    }
    return kDefaultLatestJsonUrl;
}

UpdateManifest ParseLatestManifest(const JsonValue& root,
                                   AppEdition edition,
                                   std::string_view currentVersion,
                                   bool allowLoopbackHttp) {
    if (!root.IsObject()) {
        throw AppError("latest.json 根节点必须为 JSON 对象。");
    }

    UpdateManifest m;
    m.schemaVersion = root.HasField("schemaVersion")
                          ? root.Field("schemaVersion").AsInt(1)
                          : 1;
    if (m.schemaVersion < 1 || m.schemaVersion > 1) {
        throw AppError("当前版本不支持该更新清单格式，请前往发布页手动下载最新版本。");
    }

    std::string rawVer = std::string(TrimAscii(root.Str("version")));
    if (!rawVer.empty() && (rawVer.front() == 'v' || rawVer.front() == 'V')) {
        rawVer.erase(rawVer.begin());
    }
    auto parsedVer = ParseSemVer(rawVer);
    if (!parsedVer) {
        throw AppError("latest.json 缺少有效的语义化版本号 (version)。");
    }
    m.version = std::move(rawVer);
    m.tag = std::string(TrimAscii(root.Str("tag")));
    m.publishedAt = std::string(TrimAscii(root.Str("publishedAt")));
    m.releaseUrl = std::string(TrimAscii(root.Str("releaseUrl")));
    if (m.releaseUrl.empty() || !IsAllowedUpdateUrl(m.releaseUrl, allowLoopbackHttp)) {
        m.releaseUrl = kDefaultReleasePageUrl;
    }
    m.notes = root.Str("notes");
    m.minSupportedVersion = std::string(TrimAscii(root.Str("minSupportedVersion")));

    if (!m.minSupportedVersion.empty() && ParseSemVer(m.minSupportedVersion).has_value()) {
        if (CompareVersionStrings(currentVersion, m.minSupportedVersion) < 0) {
            m.requiresManualUpgrade = true;
        }
    }

    const JsonValue& winObj = root.Field("windows");
    if (!winObj.IsObject()) {
        throw AppError("latest.json 缺少 windows 平台构建配置。");
    }

    const char* archKey = CurrentArchKey();
    const JsonValue& archObj = winObj.Field(archKey);
    if (!archObj.IsObject()) {
        throw AppError(std::string("latest.json 未提供当前架构 (") + archKey + ") 的更新包。");
    }

    const char* edKey = EditionManifestKey(edition);
    const JsonValue& assetObj = archObj.Field(edKey);
    if (!assetObj.IsObject()) {
        throw AppError(std::string("latest.json 未提供当前版本形态 (") + edKey + ") 的更新包。");
    }

    m.asset.url = std::string(TrimAscii(assetObj.Str("url")));
    if (m.asset.url.empty() || !IsAllowedUpdateUrl(m.asset.url, allowLoopbackHttp)) {
        throw AppError("latest.json 中的更新包下载地址无效（必须使用 HTTPS）。");
    }

    m.asset.sha256 = NormalizeSha256Hex(assetObj.Str("sha256"));
    if (assetObj.HasField("size") && assetObj.Field("size").IsNumber()) {
        int64_t sz = assetObj.Field("size").AsInt64(0);
        if (sz > 0) {
            m.asset.size = static_cast<uint64_t>(sz);
        }
    }

    return m;
}

UpdateCheckResult FetchLatestManifest(const HttpClient& http,
                                      AppEdition edition,
                                      const CancellationToken& token) {
    bool allowLoopback = false;
    std::string manifestUrl = ResolveManifestUrl(&allowLoopback);
    if (!IsAllowedUpdateUrl(manifestUrl, allowLoopback)) {
        throw AppError("更新清单地址必须使用 HTTPS。");
    }

    HttpRequest req;
    req.method = "GET";
    req.url = std::move(manifestUrl);
    req.timeoutMs = 15000;
    req.headers.emplace_back("Accept", "application/json");
    req.headers.emplace_back("Cache-Control", "no-cache");

    HttpResponse resp = http.Download(req, 1024 * 1024, nullptr, token);
    if (!resp.IsSuccess()) {
        throw NetworkError("获取更新清单失败 (HTTP " + std::to_string(resp.statusCode) + ")。");
    }

    JsonValue root = JsonValue::Parse(resp.body);
    UpdateCheckResult res;
    res.manifest = ParseLatestManifest(root, edition, LUQRI_VERSION_STR, allowLoopback);
    res.hasUpdate = (CompareVersionStrings(res.manifest.version, LUQRI_VERSION_STR) > 0);
    return res;
}

std::optional<std::vector<uint8_t>> TryExtractFileFromZip(
    std::span<const uint8_t> zipBytes,
    std::string_view fileNameCaseInsensitive,
    size_t maxUncompressedBytes) {
    // Locate End of Central Directory (EOCD: 0x06054b50) within last 65557 bytes
    if (zipBytes.size() < 22) return std::nullopt;
    size_t maxCommentScan = std::min<size_t>(zipBytes.size(), 22 + 65535);
    size_t minEocdPos = zipBytes.size() - maxCommentScan;
    size_t eocdPos = std::string_view::npos;

    for (size_t pos = zipBytes.size() - 22;; --pos) {
        if (ReadLe32(zipBytes.data() + pos) == 0x06054b50u) {
            uint16_t commentLen = ReadLe16(zipBytes.data() + pos + 20);
            if (pos + 22 + commentLen == zipBytes.size()) {
                eocdPos = pos;
                break;
            }
        }
        if (pos == minEocdPos) break;
    }
    if (eocdPos == std::string_view::npos) {
        throw AppError("便携更新包不是有效的 ZIP 归档文件。");
    }

    uint16_t totalEntries = ReadLe16(zipBytes.data() + eocdPos + 10);
    uint32_t cdSize = ReadLe32(zipBytes.data() + eocdPos + 12);
    uint32_t cdOffset = ReadLe32(zipBytes.data() + eocdPos + 16);
    if (static_cast<uint64_t>(cdOffset) + static_cast<uint64_t>(cdSize) > zipBytes.size()) {
        throw AppError("便携更新包 ZIP 中央目录偏移越界。");
    }

    size_t cursor = cdOffset;
    size_t cdEnd = static_cast<size_t>(cdOffset) + static_cast<size_t>(cdSize);
    for (uint16_t i = 0; i < totalEntries && cursor + 46 <= cdEnd; ++i) {
        if (ReadLe32(zipBytes.data() + cursor) != 0x02014b50u) {
            throw AppError("便携更新包 ZIP 中央目录条目损坏。");
        }
        uint16_t flags = ReadLe16(zipBytes.data() + cursor + 8);
        uint16_t method = ReadLe16(zipBytes.data() + cursor + 10);
        uint32_t expectedCrc = ReadLe32(zipBytes.data() + cursor + 16);
        uint32_t compSize = ReadLe32(zipBytes.data() + cursor + 20);
        uint32_t uncompSize = ReadLe32(zipBytes.data() + cursor + 24);
        uint16_t nameLen = ReadLe16(zipBytes.data() + cursor + 28);
        uint16_t extraLen = ReadLe16(zipBytes.data() + cursor + 30);
        uint16_t commentLen = ReadLe16(zipBytes.data() + cursor + 32);
        uint32_t localOffset = ReadLe32(zipBytes.data() + cursor + 42);

        size_t nextCursor = cursor + 46 + nameLen + extraLen + commentLen;
        if (nextCursor > cdEnd) {
            throw AppError("便携更新包 ZIP 文件名越界。");
        }

        std::string_view entryName(reinterpret_cast<const char*>(zipBytes.data() + cursor + 46), nameLen);
        cursor = nextCursor;

        if (entryName.empty() || entryName.back() == '/' || entryName.back() == '\\') {
            continue;
        }
        if (!EqualsIgnoreCaseAscii(EntryBaseName(entryName), fileNameCaseInsensitive)) {
            continue;
        }

        if ((flags & 0x0001u) != 0) {
            throw AppError("便携更新包不支持加密的 ZIP 条目。");
        }
        if (uncompSize > maxUncompressedBytes) {
            throw AppError("便携更新包条目大小超出安全限制。");
        }
        if (static_cast<uint64_t>(localOffset) + 30 > zipBytes.size() ||
            ReadLe32(zipBytes.data() + localOffset) != 0x04034b50u) {
            throw AppError("便携更新包 ZIP 本地文件头损坏。");
        }

        uint16_t localNameLen = ReadLe16(zipBytes.data() + localOffset + 26);
        uint16_t localExtraLen = ReadLe16(zipBytes.data() + localOffset + 28);
        size_t dataOffset = static_cast<size_t>(localOffset) + 30 + localNameLen + localExtraLen;
        if (dataOffset + compSize > zipBytes.size()) {
            throw AppError("便携更新包 ZIP 压缩数据区越界。");
        }

        std::span<const uint8_t> compSpan(zipBytes.data() + dataOffset, compSize);
        std::vector<uint8_t> extracted;
        if (method == 0) {
            if (compSize != uncompSize) {
                throw AppError("便携更新包未压缩条目大小不一致。");
            }
            extracted.assign(compSpan.begin(), compSpan.end());
        } else if (method == 8) {
            extracted = InflateDeflateStream(compSpan, uncompSize, maxUncompressedBytes);
            if (extracted.size() != uncompSize) {
                throw AppError("便携更新包解压后的字节数与清单不符。");
            }
        } else {
            throw AppError("便携更新包使用了不支持的 ZIP 压缩算法。");
        }

        if (ComputeCrc32(extracted) != expectedCrc) {
            throw AppError("便携更新包解压后的 CRC-32 校验失败。");
        }
        return extracted;
    }

    return std::nullopt;
}

StagedUpdate DownloadAndStageUpdate(
    const HttpClient& http,
    const UpdateManifest& manifest,
    AppEdition edition,
    const std::function<void(UpdatePhase phase, int percent)>& onProgress,
    const CancellationToken& token) {
    if (manifest.requiresManualUpgrade) {
        throw AppError("当前版本过旧，不支持直接热更新，请前往发布页下载最新安装包。");
    }

    if (onProgress) {
        onProgress(UpdatePhase::Downloading, 0);
    }

    HttpRequest req;
    req.method = "GET";
    req.url = manifest.asset.url;
    req.timeoutMs = 120000;

    uint64_t expectedTotal = manifest.asset.size;
    HttpResponse resp = http.Download(
        req,
        128 * 1024 * 1024,
        [&](uint64_t downloaded, uint64_t contentLen) {
            if (!onProgress) return;
            uint64_t denom = (contentLen > 0) ? contentLen : expectedTotal;
            int pct = -1;
            if (denom > 0) {
                pct = static_cast<int>(std::clamp<uint64_t>((downloaded * 100ULL) / denom, 0ULL, 100ULL));
            }
            onProgress(UpdatePhase::Downloading, pct);
        },
        token);

    if (!resp.IsSuccess()) {
        throw NetworkError("下载更新包失败 (HTTP " + std::to_string(resp.statusCode) + ")。");
    }
    if (resp.body.empty()) {
        throw NetworkError("下载的更新包内容为空。");
    }

    token.ThrowIfCancelled();
    if (onProgress) {
        onProgress(UpdatePhase::Verifying, 100);
    }

    if (manifest.asset.size > 0 && resp.body.size() != manifest.asset.size) {
        throw AppError("更新包字节大小校验失败（期望 " + std::to_string(manifest.asset.size) +
                       " 字节，实际 " + std::to_string(resp.body.size()) + " 字节）。");
    }

    std::string actualHash = Sha256HexLower(resp.body);
    if (!EqualsIgnoreCaseAscii(actualHash, manifest.asset.sha256)) {
        throw AppError("更新包 SHA-256 完整性校验未通过，已中止热更新。");
    }

    token.ThrowIfCancelled();

    std::string safeVer = SanitizeVersionFileToken(manifest.version);
    std::filesystem::path stageDir = UpdatesCacheDirectory() /
                                     ToWide("stage-" + safeVer + "-" + RandomHex(4));
    std::error_code ec;
    std::filesystem::create_directories(stageDir, ec);

    StagedUpdate staged;
    staged.version = manifest.version;
    staged.edition = edition;
    staged.stagingDirectory = stageDir;

    if (edition == AppEdition::Portable) {
        bool isZip = (resp.body.size() >= 4 &&
                      resp.body[0] == 'P' && resp.body[1] == 'K' &&
                      resp.body[2] == 0x03 && resp.body[3] == 0x04);
        std::vector<uint8_t> exeBytes;
        if (isZip) {
            auto extractedExe = TryExtractFileFromZip(resp.body, "Luqri.exe");
            if (!extractedExe) {
                std::filesystem::remove_all(stageDir, ec);
                throw AppError("便携更新包中未找到 Luqri.exe。");
            }
            exeBytes = std::move(*extractedExe);

            if (auto extractedLic = TryExtractFileFromZip(resp.body, "Lucide-LICENSE.txt", 2 * 1024 * 1024)) {
                std::filesystem::path licOut = stageDir / L"Lucide-LICENSE.txt";
                WriteFileAtomically(licOut, *extractedLic);
                staged.licensePath = std::move(licOut);
            }
        } else {
            exeBytes = std::move(resp.body);
        }

        ValidatePeExecutableForCurrentArch(exeBytes);

        std::filesystem::path exeOut = stageDir / L"Luqri.exe";
        WriteFileAtomically(exeOut, exeBytes);
        staged.primaryPath = std::move(exeOut);
    } else {
        ValidatePeHeader(resp.body);
        std::wstring fileName = ToWide("Luqri-Setup-" + std::string(CurrentArchKey()) + "-" + safeVer + ".exe");
        std::filesystem::path setupOut = stageDir / fileName;
        WriteFileAtomically(setupOut, resp.body);
        staged.primaryPath = std::move(setupOut);
    }

    return staged;
}

void ApplyStagedUpdateAndLaunch(const StagedUpdate& staged, bool notifyUpdatedAfterRestart) {
    std::filesystem::path currentExe = ExecutablePath();
    std::filesystem::path currentDir = ExecutableDirectory();
    if (currentExe.empty() || currentDir.empty()) {
        throw AppError("无法定位当前运行的 Luqri 路径。");
    }

    if (staged.edition == AppEdition::Portable) {
        auto newExeBytes = TryReadFileBytes(staged.primaryPath);
        if (!newExeBytes) {
            throw AppError("无法读取已下载的便携更新文件。");
        }
        ValidatePeExecutableForCurrentArch(*newExeBytes);

        std::filesystem::path oldExePath = currentExe;
        oldExePath += L".old";
        std::filesystem::path newTmpPath = currentExe;
        newTmpPath += L".new";

        // 1. Write new executable onto the exact target directory first
        try {
            WriteFileAtomically(newTmpPath, *newExeBytes);
        } catch (...) {
            DeleteFileW(newTmpPath.c_str());
            throw AppError("当前便携版所在目录无写入权限，请将文件夹移至可写目录后再试。");
        }

        // 2. Clear any stale .old file, then rename running Luqri.exe -> Luqri.exe.old
        DeleteFileW(oldExePath.c_str());
        if (!MoveFileExW(currentExe.c_str(), oldExePath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(newTmpPath.c_str());
            throw AppError("无法在线替换当前可执行文件（可能缺少目录权限或被安全软件锁定）。");
        }

        // 3. Atomically promote Luqri.exe.new -> Luqri.exe (with instant rollback on failure)
        if (!MoveFileExW(newTmpPath.c_str(), currentExe.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            MoveFileExW(oldExePath.c_str(), currentExe.c_str(), MOVEFILE_REPLACE_EXISTING);
            DeleteFileW(newTmpPath.c_str());
            throw AppError("写入新版本可执行文件失败，已自动回滚至原版本。");
        }

        // 4. Update Lucide-LICENSE.txt best-effort if bundled
        if (!staged.licensePath.empty()) {
            if (auto licBytes = TryReadFileBytes(staged.licensePath)) {
                try { WriteFileAtomically(currentDir / L"Lucide-LICENSE.txt", *licBytes); } catch (...) {}
            }
        }

        if (!staged.stagingDirectory.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(staged.stagingDirectory, ec);
        }

        // 5. Launch the new Luqri.exe waiting on our PID before acquiring mutex & deleting .old
        DWORD selfPid = GetCurrentProcessId();
        std::wstring cmdLine = L"\"" + currentExe.wstring() + L"\" --startup --wait-pid " +
                               std::to_wstring(selfPid);
        if (notifyUpdatedAfterRestart) {
            cmdLine += L" --notify-updated";
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::wstring workDir = currentDir.wstring();
        BOOL launched = CreateProcessW(
            currentExe.c_str(),
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            workDir.c_str(),
            &si,
            &pi);

        if (!launched) {
            throw AppError("已完成热更新替换，但自动重启新版本失败，请手动重新打开 Luqri。");
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return;
    }

    // Installed edition: launch Inno Setup installer silently, preserving exact install directory
    if (GetFileAttributesW(staged.primaryPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        throw AppError("未找到已就绪的更新安装程序。");
    }

    std::wstring cleanDir = currentDir.wstring();
    while (cleanDir.size() > 3 && (cleanDir.back() == L'\\' || cleanDir.back() == L'/')) {
        cleanDir.pop_back();
    }

    std::wstring params = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS "
                          L"/DIR=\"" + cleanDir + L"\" /LUQRI_HOTUPDATE=1";
    if (notifyUpdatedAfterRestart) {
        params += L" /LUQRI_NOTIFY_UPDATED=1";
    }

    bool writable = IsDirectoryWritable(currentDir);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = writable ? L"open" : L"runas";
    sei.lpFile = staged.primaryPath.c_str();
    sei.lpParameters = params.c_str();
    sei.lpDirectory = cleanDir.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {
            throw AppError("已取消管理员权限授权，热更新未执行。");
        }
        throw AppError("无法启动静默覆盖更新程序 (错误码 " + std::to_string(err) + ")。");
    }
}

void CleanupUpdateArtifactsOnStartup() noexcept {
    try {
        std::filesystem::path exe = ExecutablePath();
        if (!exe.empty()) {
            std::filesystem::path oldExe = exe;
            oldExe += L".old";
            std::filesystem::path newTmp = exe;
            newTmp += L".new";

            for (int attempt = 0; attempt < 5; ++attempt) {
                bool oldGone = (GetFileAttributesW(oldExe.c_str()) == INVALID_FILE_ATTRIBUTES) ||
                               (DeleteFileW(oldExe.c_str()) != FALSE);
                bool newGone = (GetFileAttributesW(newTmp.c_str()) == INVALID_FILE_ATTRIBUTES) ||
                               (DeleteFileW(newTmp.c_str()) != FALSE);
                if (oldGone && newGone) break;
                Sleep(80);
            }
        }

        std::filesystem::path updatesDir = UpdatesCacheDirectory();
        std::error_code ec;
        if (std::filesystem::exists(updatesDir, ec)) {
            std::filesystem::remove_all(updatesDir, ec);
        }
    } catch (...) {
    }
}

} // namespace luqri
