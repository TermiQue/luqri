#pragma once

#include "common.hpp"

namespace luqri {

class JsonError : public AppError {
public:
    using AppError::AppError;
};

enum class JsonKind {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object
};

class JsonValue {
public:
    using ArrayType = std::vector<JsonValue>;
    using ObjectType = std::vector<std::pair<std::string, JsonValue>>;

    JsonValue() noexcept = default;
    JsonValue(std::nullptr_t) noexcept {}
    JsonValue(bool b) noexcept : kind_(JsonKind::Bool), boolVal_(b) {}
    JsonValue(int v) : JsonValue(static_cast<int64_t>(v)) {}
    JsonValue(int64_t v);
    JsonValue(uint64_t v);
    JsonValue(double v);
    JsonValue(const char* s) : kind_(JsonKind::String), strVal_(s ? s : "") {}
    JsonValue(std::string s) noexcept : kind_(JsonKind::String), strVal_(std::move(s)) {}
    JsonValue(std::string_view sv) : kind_(JsonKind::String), strVal_(sv) {}
    JsonValue(ArrayType arr) noexcept : kind_(JsonKind::Array), arrVal_(std::move(arr)) {}
    JsonValue(ObjectType obj) noexcept : kind_(JsonKind::Object), objVal_(std::move(obj)) {}

    static JsonValue Array(ArrayType items = {}) { return JsonValue(std::move(items)); }
    static JsonValue Object(ObjectType fields = {}) { return JsonValue(std::move(fields)); }
    static JsonValue FromParsedNumber(double v, std::string_view raw);
    static const JsonValue& NullSingleton() noexcept;

    [[nodiscard]] JsonKind Kind() const noexcept { return kind_; }
    [[nodiscard]] bool IsNull() const noexcept { return kind_ == JsonKind::Null; }
    [[nodiscard]] bool IsBool() const noexcept { return kind_ == JsonKind::Bool; }
    [[nodiscard]] bool IsNumber() const noexcept { return kind_ == JsonKind::Number; }
    [[nodiscard]] bool IsString() const noexcept { return kind_ == JsonKind::String; }
    [[nodiscard]] bool IsArray() const noexcept { return kind_ == JsonKind::Array; }
    [[nodiscard]] bool IsObject() const noexcept { return kind_ == JsonKind::Object; }

    [[nodiscard]] bool AsBool(bool fallback = false) const noexcept {
        return kind_ == JsonKind::Bool ? boolVal_ : fallback;
    }
    [[nodiscard]] double AsDouble(double fallback = 0.0) const noexcept {
        return kind_ == JsonKind::Number ? numVal_ : fallback;
    }
    [[nodiscard]] int64_t AsInt64(int64_t fallback = 0) const noexcept;
    [[nodiscard]] int AsInt(int fallback = 0) const noexcept {
        return static_cast<int>(AsInt64(fallback));
    }
    [[nodiscard]] const std::string& AsString() const noexcept { return strVal_; }
    [[nodiscard]] const std::string& RawNumber() const noexcept { return strVal_; }
    [[nodiscard]] const ArrayType& AsArray() const noexcept { return arrVal_; }
    [[nodiscard]] ArrayType& AsArrayMut() {
        if (kind_ != JsonKind::Array) {
            kind_ = JsonKind::Array;
            arrVal_.clear();
        }
        return arrVal_;
    }
    [[nodiscard]] const ObjectType& AsObject() const noexcept { return objVal_; }
    [[nodiscard]] ObjectType& AsObjectMut() {
        if (kind_ != JsonKind::Object) {
            kind_ = JsonKind::Object;
            objVal_.clear();
        }
        return objVal_;
    }

    [[nodiscard]] size_t Size() const noexcept {
        if (kind_ == JsonKind::Array) return arrVal_.size();
        if (kind_ == JsonKind::Object) return objVal_.size();
        return 0;
    }

    [[nodiscard]] const JsonValue& operator[](size_t index) const noexcept {
        return (kind_ == JsonKind::Array && index < arrVal_.size()) ? arrVal_[index] : NullSingleton();
    }

    [[nodiscard]] const JsonValue& Field(std::string_view key) const noexcept;
    [[nodiscard]] bool HasField(std::string_view key) const noexcept;
    [[nodiscard]] std::optional<std::string> OptStr(std::string_view key) const;
    [[nodiscard]] std::string Str(std::string_view key, std::string_view fallback = {}) const;
    [[nodiscard]] std::optional<std::string> Scalar(std::string_view key) const;

    void Set(std::string key, JsonValue value);
    void Push(JsonValue value);

    [[nodiscard]] std::string Dump() const;
    [[nodiscard]] std::vector<uint8_t> DumpBytes() const;

    static JsonValue Parse(std::string_view utf8);
    static JsonValue Parse(std::span<const uint8_t> bytes);

private:
    JsonKind kind_ = JsonKind::Null;
    bool boolVal_ = false;
    double numVal_ = 0.0;
    std::string strVal_; // string value or raw number text
    ArrayType arrVal_;
    ObjectType objVal_;
};

} // namespace luqri
