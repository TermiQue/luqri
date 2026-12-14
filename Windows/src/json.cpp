#include "json.hpp"

#include <charconv>
#include <cstdlib>

namespace luqri {

namespace {

void AppendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        AppendUtf8Codepoint(out, 0xFFFD);
    }
}

void EscapeJsonString(std::string& out, std::string_view sv) {
    out.push_back('"');
    for (unsigned char c : sv) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void DumpImpl(const JsonValue& v, std::string& out) {
    switch (v.Kind()) {
        case JsonKind::Null:
            out += "null";
            break;
        case JsonKind::Bool:
            out += v.AsBool() ? "true" : "false";
            break;
        case JsonKind::Number:
            if (!v.RawNumber().empty()) {
                out += v.RawNumber();
            } else {
                double d = v.AsDouble();
                if (!std::isfinite(d)) {
                    out += "null";
                } else {
                    char buf[64]{};
                    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), d);
                    if (ec == std::errc{}) out.append(buf, ptr);
                    else out += "0";
                }
            }
            break;
        case JsonKind::String:
            EscapeJsonString(out, v.AsString());
            break;
        case JsonKind::Array: {
            out.push_back('[');
            const auto& arr = v.AsArray();
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                DumpImpl(arr[i], out);
            }
            out.push_back(']');
            break;
        }
        case JsonKind::Object: {
            out.push_back('{');
            const auto& obj = v.AsObject();
            for (size_t i = 0; i < obj.size(); ++i) {
                if (i > 0) out.push_back(',');
                EscapeJsonString(out, obj[i].first);
                out.push_back(':');
                DumpImpl(obj[i].second, out);
            }
            out.push_back('}');
            break;
        }
    }
}

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src) {
        // Strip optional UTF-8 BOM.
        if (src_.size() >= 3 &&
            static_cast<uint8_t>(src_[0]) == 0xEF &&
            static_cast<uint8_t>(src_[1]) == 0xBB &&
            static_cast<uint8_t>(src_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    JsonValue ParseRoot() {
        SkipWs();
        JsonValue v = ParseValue(0);
        SkipWs();
        if (pos_ != src_.size()) {
            throw JsonError("Unexpected trailing data in JSON.");
        }
        return v;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;

    void SkipWs() noexcept {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    [[nodiscard]] char Peek() const {
        if (pos_ >= src_.size()) throw JsonError("Unexpected end of JSON.");
        return src_[pos_];
    }

    char Next() {
        char c = Peek();
        ++pos_;
        return c;
    }

    void ExpectLiteral(std::string_view lit) {
        if (src_.substr(pos_, lit.size()) != lit) {
            throw JsonError("Invalid JSON literal.");
        }
        pos_ += lit.size();
    }

    uint16_t ParseHex4() {
        if (pos_ + 4 > src_.size()) throw JsonError("Incomplete Unicode escape in JSON.");
        uint16_t val = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint16_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint16_t>(c - 'A' + 10);
            else throw JsonError("Invalid hex digit in JSON Unicode escape.");
        }
        return val;
    }

    std::string ParseString() {
        if (Next() != '"') throw JsonError("Expected '\"' in JSON.");
        std::string out;
        while (pos_ < src_.size()) {
            unsigned char c = static_cast<unsigned char>(src_[pos_++]);
            if (c == '"') return out;
            if (c < 0x20) throw JsonError("Unescaped control character in JSON string.");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= src_.size()) throw JsonError("Unterminated escape in JSON string.");
            char esc = src_[pos_++];
            switch (esc) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint16_t u1 = ParseHex4();
                    if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                        if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                            size_t saved = pos_;
                            pos_ += 2;
                            uint16_t u2 = ParseHex4();
                            if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                uint32_t cp = 0x10000u + ((static_cast<uint32_t>(u1 - 0xD800) << 10) |
                                                          static_cast<uint32_t>(u2 - 0xDC00));
                                AppendUtf8Codepoint(out, cp);
                                break;
                            }
                            pos_ = saved;
                        }
                        AppendUtf8Codepoint(out, 0xFFFD);
                    } else if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
                        AppendUtf8Codepoint(out, 0xFFFD);
                    } else {
                        AppendUtf8Codepoint(out, u1);
                    }
                    break;
                }
                default:
                    throw JsonError("Unknown escape sequence in JSON string.");
            }
        }
        throw JsonError("Unterminated JSON string.");
    }

    JsonValue ParseNumber() {
        size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) throw JsonError("Invalid number in JSON.");
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            throw JsonError("Invalid number in JSON.");
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                throw JsonError("Invalid fractional number in JSON.");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                throw JsonError("Invalid exponent in JSON.");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        std::string_view raw = src_.substr(start, pos_ - start);
        double d = 0.0;
        auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), d);
        if (ec != std::errc{} && ec != std::errc::result_out_of_range) {
            throw JsonError("Failed to parse JSON number.");
        }
        return JsonValue::FromParsedNumber(d, raw);
    }

    JsonValue ParseValue(int depth) {
        if (depth > 96) throw JsonError("JSON nesting depth exceeded.");
        SkipWs();
        char c = Peek();
        if (c == 'n') { ExpectLiteral("null"); return JsonValue(nullptr); }
        if (c == 't') { ExpectLiteral("true"); return JsonValue(true); }
        if (c == 'f') { ExpectLiteral("false"); return JsonValue(false); }
        if (c == '"') return JsonValue(ParseString());
        if (c == '[') {
            ++pos_;
            SkipWs();
            JsonValue::ArrayType items;
            if (Peek() == ']') {
                ++pos_;
                return JsonValue(std::move(items));
            }
            while (true) {
                items.push_back(ParseValue(depth + 1));
                SkipWs();
                char sep = Next();
                if (sep == ']') break;
                if (sep != ',') throw JsonError("Expected ',' or ']' in JSON array.");
            }
            return JsonValue(std::move(items));
        }
        if (c == '{') {
            ++pos_;
            SkipWs();
            JsonValue::ObjectType fields;
            if (Peek() == '}') {
                ++pos_;
                return JsonValue(std::move(fields));
            }
            while (true) {
                SkipWs();
                std::string key = ParseString();
                SkipWs();
                if (Next() != ':') throw JsonError("Expected ':' in JSON object.");
                JsonValue val = ParseValue(depth + 1);
                fields.emplace_back(std::move(key), std::move(val));
                SkipWs();
                char sep = Next();
                if (sep == '}') break;
                if (sep != ',') throw JsonError("Expected ',' or '}' in JSON object.");
            }
            return JsonValue(std::move(fields));
        }
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber();
        throw JsonError("Unexpected token in JSON.");
    }
};

} // namespace

JsonValue::JsonValue(int64_t v) : kind_(JsonKind::Number), numVal_(static_cast<double>(v)), strVal_(std::to_string(v)) {}
JsonValue::JsonValue(uint64_t v) : kind_(JsonKind::Number), numVal_(static_cast<double>(v)), strVal_(std::to_string(v)) {}

JsonValue::JsonValue(double v) : kind_(JsonKind::Number), numVal_(v) {
    if (std::isfinite(v)) {
        char buf[64]{};
        auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v);
        if (ec == std::errc{}) strVal_.assign(buf, ptr);
    }
}

JsonValue JsonValue::FromParsedNumber(double v, std::string_view raw) {
    JsonValue val;
    val.kind_ = JsonKind::Number;
    val.numVal_ = v;
    val.strVal_.assign(raw);
    return val;
}

const JsonValue& JsonValue::NullSingleton() noexcept {
    static const JsonValue kNull;
    return kNull;
}

int64_t JsonValue::AsInt64(int64_t fallback) const noexcept {
    if (kind_ != JsonKind::Number) return fallback;
    if (!strVal_.empty()) {
        int64_t out = 0;
        auto [ptr, ec] = std::from_chars(strVal_.data(), strVal_.data() + strVal_.size(), out);
        if (ec == std::errc{} && ptr == strVal_.data() + strVal_.size()) return out;
    }
    if (!std::isfinite(numVal_) || numVal_ < -9223372036854775808.0 || numVal_ >= 9223372036854775808.0) {
        return fallback;
    }
    return static_cast<int64_t>(numVal_);
}

const JsonValue& JsonValue::Field(std::string_view key) const noexcept {
    if (kind_ != JsonKind::Object) return NullSingleton();
    for (auto it = objVal_.rbegin(); it != objVal_.rend(); ++it) {
        if (it->first == key) return it->second;
    }
    return NullSingleton();
}

bool JsonValue::HasField(std::string_view key) const noexcept {
    if (kind_ != JsonKind::Object) return false;
    for (const auto& [k, _] : objVal_) {
        if (k == key) return true;
    }
    return false;
}

std::optional<std::string> JsonValue::OptStr(std::string_view key) const {
    const auto& f = Field(key);
    if (f.IsString()) return f.AsString();
    return std::nullopt;
}

std::string JsonValue::Str(std::string_view key, std::string_view fallback) const {
    const auto& f = Field(key);
    return f.IsString() ? f.AsString() : std::string(fallback);
}

std::optional<std::string> JsonValue::Scalar(std::string_view key) const {
    const auto& f = Field(key);
    if (f.IsString()) return f.AsString();
    if (f.IsNumber()) return f.RawNumber();
    if (f.IsBool()) return f.AsBool() ? std::string("true") : std::string("false");
    return std::nullopt;
}

void JsonValue::Set(std::string key, JsonValue value) {
    auto& obj = AsObjectMut();
    for (auto& [k, v] : obj) {
        if (k == key) {
            v = std::move(value);
            return;
        }
    }
    obj.emplace_back(std::move(key), std::move(value));
}

void JsonValue::Push(JsonValue value) {
    AsArrayMut().push_back(std::move(value));
}

std::string JsonValue::Dump() const {
    std::string out;
    out.reserve(128);
    DumpImpl(*this, out);
    return out;
}

std::vector<uint8_t> JsonValue::DumpBytes() const {
    std::string s = Dump();
    return {reinterpret_cast<const uint8_t*>(s.data()),
            reinterpret_cast<const uint8_t*>(s.data() + s.size())};
}

JsonValue JsonValue::Parse(std::string_view utf8) {
    return Parser(utf8).ParseRoot();
}

JsonValue JsonValue::Parse(std::span<const uint8_t> bytes) {
    std::string_view sv(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return Parser(sv).ParseRoot();
}

} // namespace luqri
