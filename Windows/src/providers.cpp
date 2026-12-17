#include "providers.hpp"
#include "windows_ocr.hpp"

#include <charconv>
#include <map>
#include <winhttp.h>

namespace luqri {

namespace {

// Preserve leading/trailing whitespace around a translated chunk just like Volcengine.cs & Aliyun.cs.
struct TrimmedChunk {
    std::string_view prefix;
    std::string_view core;
    std::string_view suffix;
};

TrimmedChunk SplitSurroundingWhitespace(std::string_view chunk) {
    std::wstring wide = ToWide(chunk);
    size_t startW = 0;
    while (startW < wide.size() && (wide[startW] == L' ' || wide[startW] == L'\t' ||
           wide[startW] == L'\r' || wide[startW] == L'\n' || wide[startW] == 0x3000)) {
        ++startW;
    }
    if (startW == wide.size()) {
        return {chunk, {}, {}};
    }
    size_t endW = wide.size();
    while (endW > startW && (wide[endW - 1] == L' ' || wide[endW - 1] == L'\t' ||
           wide[endW - 1] == L'\r' || wide[endW - 1] == L'\n' || wide[endW - 1] == 0x3000)) {
        --endW;
    }
    std::string coreUtf8 = ToUtf8(std::wstring_view(wide).substr(startW, endW - startW));
    size_t pos = chunk.find(coreUtf8);
    if (pos == std::string_view::npos) {
        return {{}, chunk, {}};
    }
    return {
        chunk.substr(0, pos),
        chunk.substr(pos, coreUtf8.size()),
        chunk.substr(pos + coreUtf8.size())
    };
}

bool ContainsNonewlines(std::string_view sv) noexcept {
    return sv.find('\r') == std::string_view::npos && sv.find('\n') == std::string_view::npos;
}

std::string ExtractUrlHostLower(std::string_view url) {
    std::wstring wide = ToWide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts) ||
        parts.dwHostNameLength == 0) {
        return {};
    }
    return ToLowerAscii(ToUtf8(std::wstring_view(parts.lpszHostName, parts.dwHostNameLength)));
}

void SleepWithCancellation(int ms, const CancellationToken& token) {
    int elapsed = 0;
    while (elapsed < ms) {
        token.ThrowIfCancelled();
        int step = std::min(50, ms - elapsed);
        Sleep(static_cast<DWORD>(step));
        elapsed += step;
    }
    token.ThrowIfCancelled();
}

std::optional<double> TryParseDouble(std::string_view sv) {
    sv = TrimView(sv);
    if (sv.empty()) return std::nullopt;
    double val = 0.0;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || ptr != sv.data() + sv.size() || !std::isfinite(val)) {
        return std::nullopt;
    }
    return val;
}

} // namespace

// ======================== CloudServices::TextChunks & DescribeError ========================

std::vector<std::string> CloudServices::TextChunks(std::string_view utf8Text, size_t maxUtf16Units) {
    std::wstring wide = ToWide(utf8Text);
    std::vector<std::string> out;
    if (wide.empty()) {
        out.emplace_back();
        return out;
    }

    size_t start = 0;
    while (wide.size() - start > maxUtf16Units) {
        size_t end = start + maxUtf16Units;
        if (wide[end] >= 0xDC00 && wide[end] <= 0xDFFF) --end;
        size_t minBreak = start + maxUtf16Units / 2;
        for (size_t idx = end; idx > minBreak; --idx) {
            wchar_t ch = wide[idx - 1];
            if (ch == L'\n' || ch == L'\r' || ch == L' ' ||
                ch == L'\u3002' || ch == L'\uFF01' || ch == L'\uFF1F') {
                end = idx;
                break;
            }
        }
        out.push_back(ToUtf8(std::wstring_view(wide).substr(start, end - start)));
        start = end;
    }
    out.push_back(ToUtf8(std::wstring_view(wide).substr(start)));
    return out;
}

std::string CloudServices::DescribeError(std::string_view serviceName, const std::exception& error) {
    if (dynamic_cast<const TimeoutError*>(&error) ||
        dynamic_cast<const OperationCancelledError*>(&error)) {
        return "请求超时，请重试。";
    }
    bool asciiStart = !serviceName.empty() && static_cast<unsigned char>(serviceName.front()) < 0x80;
    bool asciiEnd   = !serviceName.empty() && static_cast<unsigned char>(serviceName.back()) < 0x80;
    std::string leading  = asciiStart ? (" " + std::string(serviceName)) : std::string(serviceName);
    std::string trailing = asciiEnd   ? (std::string(serviceName) + " ") : std::string(serviceName);
    if (dynamic_cast<const NetworkError*>(&error)) {
        return "无法连接" + leading + "，请检查网络后重试。";
    }
    if (dynamic_cast<const JsonError*>(&error)) {
        return trailing + "返回格式异常，请重试。";
    }
    return error.what();
}

// ======================== OpenAiCompatibleService ========================

std::string OpenAiCompatibleService::ResolveCompletionsUrl(std::string_view rawBaseUrl,
                                                           std::string_view serviceName) {
    std::string trimmed = Trim(rawBaseUrl);
    if (trimmed.empty()) {
        throw AppError("请在设置中填写 " + std::string(serviceName) + " 的接口地址（Base URL）。");
    }

    bool verbatim = !trimmed.empty() && trimmed.back() == '#';
    if (verbatim) {
        trimmed.pop_back();
        trimmed = Trim(trimmed);
    }

    if (!StartsWithIgnoreCase(trimmed, "http://") && !StartsWithIgnoreCase(trimmed, "https://")) {
        throw AppError(std::string(serviceName) + " 接口地址需以 http:// 或 https:// 开头。");
    }

    std::wstring wide = ToWide(trimmed);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts) ||
        parts.dwHostNameLength == 0) {
        throw AppError("请在设置中填写有效的 " + std::string(serviceName) + " 接口地址。");
    }

    if (verbatim) return trimmed;

    std::string query;
    if (parts.dwExtraInfoLength > 0) {
        query = ToUtf8(std::wstring_view(parts.lpszExtraInfo, parts.dwExtraInfoLength));
    }
    std::string baseWithoutQuery = trimmed.substr(0, trimmed.size() - query.size());
    while (!baseWithoutQuery.empty() && baseWithoutQuery.back() == '/') {
        baseWithoutQuery.pop_back();
    }

    std::string path = parts.dwUrlPathLength > 0
        ? ToUtf8(std::wstring_view(parts.lpszUrlPath, parts.dwUrlPathLength))
        : "";
    while (!path.empty() && path.back() == '/') path.pop_back();

    if (EndsWithIgnoreCase(path, "/chat/completions")) {
        return baseWithoutQuery + query;
    }
    if (path.empty()) {
        return baseWithoutQuery + "/v1/chat/completions" + query;
    }
    return baseWithoutQuery + "/chat/completions" + query;
}

std::string OpenAiCompatibleService::StripThinkingBlock(std::string_view text) {
    std::string_view trimmed = TrimView(text);
    if (!StartsWithIgnoreCase(trimmed, "<think>")) return std::string(text);
    std::string lower = ToLowerAscii(trimmed);
    size_t closePos = lower.find("</think>");
    if (closePos == std::string::npos) return std::string(text);
    return std::string(TrimView(trimmed.substr(closePos + 8)));
}

std::string OpenAiCompatibleService::Translate(std::string_view text,
                                               const TranslationLanguage* source,
                                               const TranslationLanguage& target,
                                               const OpenAiEndpointOptions& options,
                                               std::optional<std::string_view> apiKey,
                                               const CancellationToken& token) const {
    std::string endpoint = ResolveCompletionsUrl(options.baseUrl, options.serviceName);
    std::string model = Trim(options.model);
    if (model.empty()) {
        throw AppError("请在设置中填写 " + options.serviceName + " 的模型名称。");
    }

    std::string key = apiKey ? Trim(*apiKey) : "";
    if (key.empty() && !options.allowKeyless) {
        throw AppError("请在设置中填写 " + options.serviceName + " 的 API Key，或开启「允许免 Key 请求」。");
    }
    if (!ContainsNonewlines(key)) {
        throw AppError("API Key 不能包含换行符。");
    }

    std::string ua = Trim(options.userAgent);
    if (!ContainsNonewlines(ua)) {
        throw AppError("自定义 User-Agent 不能包含换行符。");
    }

    if (source && std::strcmp(source->code, target.code) == 0) {
        return std::string(text);
    }

    std::string hostLower = ExtractUrlHostLower(endpoint);
    bool isIndexTranslate = options.useIndexTranslatePrompt || (hostLower == "index-translate.bilibili.com");
    bool disableThinking = options.disableThinking || isIndexTranslate;

    std::string result;
    for (const auto& chunk : CloudServices::TextChunks(text, 3000)) {
        token.ThrowIfCancelled();
        auto split = SplitSurroundingWhitespace(chunk);
        if (split.core.empty()) {
            result += chunk;
            continue;
        }
        std::string translated = SendCompletion(
            endpoint, hostLower, model, split.core, source, target,
            options.serviceName, key, ua, isIndexTranslate, disableThinking, token);
        result += split.prefix;
        result += translated;
        result += split.suffix;
    }
    return result;
}

std::string OpenAiCompatibleService::SendCompletion(const std::string& endpoint,
                                                    const std::string&,
                                                    const std::string& model,
                                                    std::string_view content,
                                                    const TranslationLanguage* source,
                                                    const TranslationLanguage& target,
                                                    std::string_view serviceName,
                                                    std::string_view apiKey,
                                                    std::string_view userAgent,
                                                    bool isIndexTranslate,
                                                    bool disableThinking,
                                                    const CancellationToken& token) const {
    JsonValue messages = JsonValue::Array();
    if (isIndexTranslate) {
        std::string prompt = source
            ? ("请将以下" + std::string(source->title) + "文本翻译为 " + target.title + " ，直接输出翻译结果，不要进行任何解释：\n" + std::string(content))
            : ("请将以下文本翻译为 " + std::string(target.title) + " ，直接输出翻译结果，不要进行任何解释：\n" + std::string(content));
        JsonValue userMsg = JsonValue::Object();
        userMsg.Set("role", "user");
        userMsg.Set("content", std::move(prompt));
        messages.Push(std::move(userMsg));
    } else {
        std::string sysPrompt = source
            ? ("You are a professional translation engine. Translate the user's input text from " +
               std::string(source->title) + " (" + source->code + ") into " +
               target.title + " (" + target.code + "). Preserve the original paragraph breaks, tone, and formatting. Output ONLY the translated text without any explanation, notes, or extra quotes.")
            : ("You are a professional translation engine. Translate the user's input text into " +
               std::string(target.title) + " (" + target.code + "). Preserve the original paragraph breaks, tone, and formatting. Output ONLY the translated text without any explanation, notes, or extra quotes.");
        JsonValue sysMsg = JsonValue::Object();
        sysMsg.Set("role", "system");
        sysMsg.Set("content", std::move(sysPrompt));
        messages.Push(std::move(sysMsg));

        JsonValue userMsg = JsonValue::Object();
        userMsg.Set("role", "user");
        userMsg.Set("content", content);
        messages.Push(std::move(userMsg));
    }

    auto isOpenAiReasoningModel = [](std::string_view modelName) {
        std::string lower = ToLowerAscii(TrimView(modelName));
        if (size_t slash = lower.rfind('/'); slash != std::string::npos) {
            lower = lower.substr(slash + 1);
        }
        auto hasPrefix = [&](std::string_view p) {
            if (!StartsWithIgnoreCase(lower, p)) return false;
            return lower.size() == p.size() || lower[p.size()] == '-' || lower[p.size()] == '_';
        };
        return hasPrefix("o1") || hasPrefix("o3") || hasPrefix("o4") || hasPrefix("gpt-5");
    };

    JsonValue body = JsonValue::Object();
    body.Set("model", model);
    body.Set("messages", std::move(messages));
    if (!isOpenAiReasoningModel(model)) {
        body.Set("temperature", 0.0);
    }
    if (disableThinking) {
        JsonValue kwargs = JsonValue::Object();
        kwargs.Set("enable_thinking", false);
        body.Set("chat_template_kwargs", std::move(kwargs));
    }

    HttpRequest req;
    req.method = "POST";
    req.url = endpoint;
    req.headers.emplace_back("Content-Type", "application/json; charset=utf-8");
    req.headers.emplace_back("Accept", "application/json");
    if (!apiKey.empty()) {
        req.headers.emplace_back("Authorization", "Bearer " + std::string(apiKey));
    }
    if (!userAgent.empty()) {
        req.headers.emplace_back("User-Agent", std::string(userAgent));
    }
    req.SetJsonBody(body.Dump());

    HttpResponse resp = client_.Send(req, token);
    if (!resp.IsSuccess()) {
        try {
            JsonValue errDoc = JsonValue::Parse(resp.body);
            const JsonValue& errField = errDoc.Field("error");
            std::string detail;
            if (errField.IsObject()) {
                detail = errField.Str("message");
                if (detail.empty()) detail = errField.Str("code");
            } else if (errField.IsString()) {
                detail = errField.AsString();
            } else {
                detail = errDoc.Str("detail");
                if (detail.empty()) detail = errDoc.Str("message");
            }
            detail = Trim(detail);
            if (!detail.empty()) {
                throw AppError(std::string(serviceName) + " 返回 HTTP " + std::to_string(resp.statusCode) + " · " + detail);
            }
        } catch (const JsonError&) {}
        throw AppError(std::string(serviceName) + " 请求失败（HTTP " + std::to_string(resp.statusCode) + "）。");
    }

    JsonValue doc = JsonValue::Parse(resp.body);
    const JsonValue& choices = doc.Field("choices");
    if (!choices.IsArray() || choices.Size() == 0) {
        throw AppError(std::string(serviceName) + " 未返回译文。");
    }

    const JsonValue& msgContent = choices[0].Field("message").Field("content");
    std::string rawText;
    if (msgContent.IsString()) {
        rawText = msgContent.AsString();
    } else if (msgContent.IsArray()) {
        for (const auto& part : msgContent.AsArray()) {
            if (part.IsString()) rawText += part.AsString();
            else rawText += part.Str("text");
        }
    } else {
        rawText = choices[0].Str("text");
    }

    std::string cleaned = Trim(StripThinkingBlock(rawText));
    if (cleaned.empty()) {
        throw AppError(std::string(serviceName) + " 未返回译文。");
    }
    return cleaned;
}

// ======================== GoogleTranslateService ========================

std::string GoogleTranslateService::Translate(std::string_view text,
                                              const TranslationLanguage* source,
                                              const TranslationLanguage& target,
                                              const CancellationToken& token) const {
    auto mapCode = [](const TranslationLanguage& lang) -> std::string {
        if (std::strcmp(lang.code, "zh-Hans") == 0) return "zh-CN";
        if (std::strcmp(lang.code, "zh-Hant") == 0) return "zh-TW";
        return lang.code;
    };

    std::string sourceCode = source ? mapCode(*source) : "auto";
    std::string targetCode = mapCode(target);
    if (sourceCode == targetCode) return std::string(text);

    std::string result;
    for (const auto& chunk : CloudServices::TextChunks(text, 4500)) {
        token.ThrowIfCancelled();
        auto split = SplitSurroundingWhitespace(chunk);
        if (split.core.empty()) {
            result += chunk;
            continue;
        }
        auto [translated, detected] = TranslateChunk(split.core, sourceCode, targetCode, token);
        result += split.prefix;
        result += translated;
        result += split.suffix;
        if (sourceCode == "auto" && !detected.empty() && !EqualsIgnoreCase(detected, targetCode)) {
            sourceCode = detected;
        }
    }
    return result;
}

std::pair<std::string, std::string> GoogleTranslateService::TranslateChunk(
    std::string_view chunk,
    std::string_view sourceCode,
    std::string_view targetCode,
    const CancellationToken& token) const {

    static constexpr const char* kEndpoints[] = {
        "https://translate.googleapis.com/translate_a/t?client=gtx&ie=UTF-8&oe=UTF-8",
        "https://clients5.google.com/translate_a/t?client=dict-chrome-ex&tbb=1&ie=UTF-8&oe=UTF-8"
    };
    static constexpr const char* kUa =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

    std::string queryTail = "&sl=" + UrlEncode(sourceCode) + "&tl=" + UrlEncode(targetCode);
    std::string formBody = FormUrlEncode({{"q", std::string(chunk)}});
    std::string lastErrorMsg = "Google 翻译请求失败。";
    bool hadNetworkFail = false;

    for (size_t i = 0; i < std::size(kEndpoints); ++i) {
        token.ThrowIfCancelled();
        try {
            HttpRequest req;
            req.method = "POST";
            req.url = std::string(kEndpoints[i]) + queryTail;
            req.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded;charset=UTF-8");
            req.headers.emplace_back("Accept", "application/json");
            req.headers.emplace_back("User-Agent", kUa);
            req.SetStringBody(formBody);

            HttpResponse resp = client_.Send(req, token);
            if (!resp.IsSuccess()) {
                bool retryable = (resp.statusCode == 403 || resp.statusCode == 408 ||
                                  resp.statusCode == 429 || resp.statusCode >= 500);
                lastErrorMsg = "Google 翻译请求失败（HTTP " + std::to_string(resp.statusCode) + "）。";
                if (retryable && i + 1 < std::size(kEndpoints)) continue;
                throw AppError(lastErrorMsg);
            }

            JsonValue root = JsonValue::Parse(resp.body);
            if (!root.IsArray() || root.Size() == 0) {
                throw AppError("Google 翻译未返回译文。");
            }

            std::string translated;
            std::string detected;
            for (const auto& item : root.AsArray()) {
                if (item.IsString()) {
                    translated += item.AsString();
                } else if (item.IsArray() && item.Size() > 0) {
                    if (item[0].IsString()) {
                        translated += item[0].AsString();
                        if (detected.empty() && item.Size() > 1 && item[1].IsString()) {
                            detected = item[1].AsString();
                        }
                    } else if (item[0].IsArray()) {
                        for (const auto& seg : item.AsArray()) {
                            if (seg.IsArray() && seg.Size() > 0 && seg[0].IsString()) {
                                translated += seg[0].AsString();
                            }
                        }
                    }
                }
            }
            if (translated.empty()) throw AppError("Google 翻译未返回译文。");
            return {translated, detected};
        } catch (const NetworkError& ne) {
            if (i + 1 < std::size(kEndpoints)) {
                hadNetworkFail = true;
                lastErrorMsg = ne.what();
                continue;
            }
            throw;
        }
    }
    if (hadNetworkFail) throw NetworkError(lastErrorMsg);
    throw AppError(lastErrorMsg);
}

// ======================== EdgeTranslateService ========================

std::string EdgeTranslateService::Translate(std::string_view text,
                                            const TranslationLanguage* source,
                                            const TranslationLanguage& target,
                                            const CancellationToken& token) const {
    std::string sourceCode = source ? source->code : "";
    std::string targetCode = target.code;
    if (!sourceCode.empty() && sourceCode == targetCode) return std::string(text);

    std::string result;
    for (const auto& chunk : CloudServices::TextChunks(text, 4500)) {
        token.ThrowIfCancelled();
        auto split = SplitSurroundingWhitespace(chunk);
        if (split.core.empty()) {
            result += chunk;
            continue;
        }
        auto [translated, detected] = TranslateChunk(split.core, sourceCode, targetCode, token);
        result += split.prefix;
        result += translated;
        result += split.suffix;
        if (sourceCode.empty() && !detected.empty() && !EqualsIgnoreCase(detected, targetCode)) {
            sourceCode = detected;
        }
    }
    return result;
}

std::string EdgeTranslateService::EnsureEdgeBearerToken(bool forceRefresh, const CancellationToken& token) const {
    int64_t now = NowUnixSeconds();
    {
        std::lock_guard lock(authMutex_);
        if (!forceRefresh && !cachedJwt_.empty() && now + 30 < cachedJwtExpiresUnix_) {
            return cachedJwt_;
        }
    }

    static constexpr const char* kUa =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0";

    HttpRequest authReq;
    authReq.method = "GET";
    authReq.url = "https://edge.microsoft.com/translate/auth";
    authReq.headers.emplace_back("User-Agent", kUa);
    authReq.headers.emplace_back("Accept", "*/*");

    HttpResponse authResp = client_.Send(authReq, token);
    if (!authResp.IsSuccess()) {
        throw AppError("Edge 翻译鉴权失败（HTTP " + std::to_string(authResp.statusCode) + "）。");
    }
    std::string jwt = Trim(authResp.Text());
    if (jwt.empty()) {
        throw AppError("Edge 翻译未能获取有效鉴权令牌。");
    }

    {
        std::lock_guard lock(authMutex_);
        cachedJwt_ = jwt;
        cachedJwtExpiresUnix_ = NowUnixSeconds() + 8 * 60;
    }
    return jwt;
}

std::pair<std::string, std::string> EdgeTranslateService::TranslateChunkCognitive(
    std::string_view chunk,
    std::string_view sourceCode,
    std::string_view targetCode,
    const CancellationToken& token) const {

    static constexpr const char* kUa =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0";

    std::string url = "https://api-edge.cognitive.microsofttranslator.com/translate?api-version=3.0&to=" +
                      UrlEncode(targetCode);
    if (!sourceCode.empty()) {
        url += "&from=" + UrlEncode(sourceCode);
    }

    JsonValue item = JsonValue::Object();
    item.Set("Text", chunk);
    JsonValue arr = JsonValue::Array();
    arr.Push(std::move(item));
    std::string jsonBody = arr.Dump();

    for (int attempt = 0; attempt < 2; ++attempt) {
        token.ThrowIfCancelled();
        std::string jwt = EnsureEdgeBearerToken(attempt > 0, token);

        HttpRequest req;
        req.method = "POST";
        req.url = url;
        req.headers.emplace_back("Content-Type", "application/json; charset=utf-8");
        req.headers.emplace_back("Accept", "application/json");
        req.headers.emplace_back("Authorization", "Bearer " + jwt);
        req.headers.emplace_back("User-Agent", kUa);
        req.SetJsonBody(jsonBody);

        HttpResponse resp = client_.Send(req, token);
        if ((resp.statusCode == 401 || resp.statusCode == 403) && attempt == 0) {
            continue;
        }
        if (!resp.IsSuccess()) {
            try {
                JsonValue errDoc = JsonValue::Parse(resp.body);
                std::string detail = errDoc.Field("error").Str("message");
                if (!detail.empty()) {
                    throw AppError("Edge 翻译返回 HTTP " + std::to_string(resp.statusCode) + " · " + detail);
                }
            } catch (const JsonError&) {}
            throw AppError("Edge 翻译请求失败（HTTP " + std::to_string(resp.statusCode) + "）。");
        }

        JsonValue root = JsonValue::Parse(resp.body);
        if (!root.IsArray() || root.Size() == 0) throw AppError("Edge 翻译未返回译文。");
        const JsonValue& first = root[0];
        const JsonValue& translations = first.Field("translations");
        if (!translations.IsArray() || translations.Size() == 0) {
            throw AppError("Edge 翻译未返回译文。");
        }
        std::string translated = translations[0].Str("text");
        if (translated.empty()) throw AppError("Edge 翻译未返回译文。");
        std::string detected = first.Field("detectedLanguage").Str("language");
        return {translated, detected};
    }
    throw AppError("Edge 翻译鉴权失效，请重试。");
}

std::pair<std::string, std::string> EdgeTranslateService::TranslateChunk(
    std::string_view chunk,
    std::string_view sourceCode,
    std::string_view targetCode,
    const CancellationToken& token) const {

    static constexpr const char* kUa =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0";

    std::string url = "https://edge.microsoft.com/translate/translatetext?from=" +
                      UrlEncode(sourceCode) + "&to=" + UrlEncode(targetCode) + "&isEnterpriseClient=false";

    JsonValue arr = JsonValue::Array();
    arr.Push(chunk);

    HttpRequest req;
    req.method = "POST";
    req.url = std::move(url);
    req.headers.emplace_back("Content-Type", "application/json; charset=utf-8");
    req.headers.emplace_back("Accept", "application/json");
    req.headers.emplace_back("User-Agent", kUa);
    req.SetJsonBody(arr.Dump());

    try {
        HttpResponse resp = client_.Send(req, token);
        if (!resp.IsSuccess()) {
            // Fail over to authenticated api-edge.cognitive.microsofttranslator.com endpoint
            if (resp.statusCode == 401 || resp.statusCode == 403 || resp.statusCode == 404 ||
                resp.statusCode == 429 || resp.statusCode >= 500) {
                return TranslateChunkCognitive(chunk, sourceCode, targetCode, token);
            }
            try {
                JsonValue errDoc = JsonValue::Parse(resp.body);
                std::string detail = errDoc.Field("error").Str("message");
                if (!detail.empty()) {
                    throw AppError("Edge 翻译返回 HTTP " + std::to_string(resp.statusCode) + " · " + detail);
                }
            } catch (const JsonError&) {}
            throw AppError("Edge 翻译请求失败（HTTP " + std::to_string(resp.statusCode) + "）。");
        }

        JsonValue root = JsonValue::Parse(resp.body);
        if (!root.IsArray() || root.Size() == 0) {
            return TranslateChunkCognitive(chunk, sourceCode, targetCode, token);
        }

        const JsonValue& first = root[0];
        const JsonValue& translations = first.Field("translations");
        if (!translations.IsArray() || translations.Size() == 0) {
            return TranslateChunkCognitive(chunk, sourceCode, targetCode, token);
        }
        std::string translated = translations[0].Str("text");
        if (translated.empty()) throw AppError("Edge 翻译未返回译文。");
        std::string detected = first.Field("detectedLanguage").Str("language");
        return {translated, detected};
    } catch (const OperationCancelledError&) {
        throw;
    } catch (const TimeoutError&) {
        throw;
    } catch (const NetworkError&) {
        token.ThrowIfCancelled();
        return TranslateChunkCognitive(chunk, sourceCode, targetCode, token);
    } catch (const JsonError&) {
        token.ThrowIfCancelled();
        return TranslateChunkCognitive(chunk, sourceCode, targetCode, token);
    }
}

// ======================== VolcengineService ========================

namespace {

const VolcengineService::Operation& VolcOpTranslate() {
    static constexpr VolcengineService::Operation kOp{
        "translate.volcengineapi.com", "TranslateText", "2020-06-01", "translate", "application/json"
    };
    return kOp;
}

const VolcengineService::Operation& VolcOpTranslateImage() {
    static constexpr VolcengineService::Operation kOp{
        "translate.volcengineapi.com", "TranslateImage", "2020-07-01", "translate", "application/json"
    };
    return kOp;
}

const VolcengineService::Operation& VolcOpOcr() {
    static constexpr VolcengineService::Operation kOp{
        "visual.volcengineapi.com", "MultiLanguageOCR", "2022-08-31", "cv", "application/x-www-form-urlencoded"
    };
    return kOp;
}

const VolcengineService::Operation& VolcOpOcrAudit() {
    static constexpr VolcengineService::Operation kOp{
        "open.volcengineapi.com", "LookupEvents", "2021-09-01", "cloud_trail", "application/json"
    };
    return kOp;
}

const VolcengineService::Operation& VolcOpBilling() {
    static constexpr VolcengineService::Operation kOp{
        "open.volcengineapi.com", "ListBillDetail", "2022-01-01", "billing", "application/json"
    };
    return kOp;
}

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
    return ToLowerAscii(haystack).find(ToLowerAscii(needle)) != std::string::npos;
}

double ParseVolcengineBillingRow(const JsonValue& row) {
    std::string productZh  = Trim(row.Str("ProductZh"));
    std::string product    = Trim(row.Str("Product"));
    std::string configName = Trim(row.Str("ConfigName"));
    std::string element    = Trim(row.Str("Element"));
    std::string unit       = Trim(row.Str("Unit"));

    double multiplier = 0.0;
    if (unit == "字符" || unit == "字符数") multiplier = 1.0;
    else if (unit == "千字符" || unit == "千字符数") multiplier = 1000.0;
    else if (unit == "万字符" || unit == "万字符数") multiplier = 10000.0;
    else if (unit == "百万字符" || unit == "百万字符数" || (unit.empty() && element == "百万字符数")) multiplier = 1000000.0;

    bool isMtService = (productZh == "机器翻译接口服务" || product == "机器翻译接口服务" || configName == "机器翻译接口服务");
    auto matchLabel = [](std::string_view s) {
        return s.find("文本翻译") != std::string_view::npos ||
               ContainsCaseInsensitive(s, "texttranslation") ||
               ContainsCaseInsensitive(s, "text_translation") ||
               ContainsCaseInsensitive(s, "text-translation") ||
               ContainsCaseInsensitive(s, "text translation") ||
               ContainsCaseInsensitive(s, "translatetext");
    };
    bool matches = isMtService ||
                   matchLabel(productZh) || matchLabel(product) || matchLabel(configName) || matchLabel(element) ||
                   ((productZh == "机器翻译" || product == "机器翻译") && (element == "百万字符数" || multiplier > 0.0));
    if (!matches) return 0.0;

    const JsonValue& countField = row.Field("Count");
    if (countField.IsNull()) return 0.0;
    std::string numStr = countField.IsString() ? Trim(countField.AsString()) : Trim(countField.RawNumber());
    if (numStr.empty() || numStr == "-") return 0.0;
    auto parsed = TryParseDouble(numStr);
    if (multiplier == 0.0 || !parsed) {
        throw AppError("火山引擎返回的账单明细无法计算用量。");
    }
    return (*parsed) * multiplier;
}

bool IsAuthFailureMessage(std::string_view msg) {
    return ContainsCaseInsensitive(msg, "InvalidAccessKey") ||
           ContainsCaseInsensitive(msg, "SignatureDoesNotMatch") ||
           ContainsCaseInsensitive(msg, "AccessKeyNotFound") ||
           ContainsCaseInsensitive(msg, "InvalidCredential") ||
           ContainsCaseInsensitive(msg, "AuthFailure") ||
           ContainsCaseInsensitive(msg, "IncompleteSignature") ||
           ContainsCaseInsensitive(msg, "InvalidSecurityToken") ||
           msg.find("密钥无效") != std::string_view::npos;
}

bool IsServiceDisabledMessage(std::string_view msg) {
    return ContainsCaseInsensitive(msg, "ServiceNotOpen") ||
           ContainsCaseInsensitive(msg, "ocrServiceNotOpen") ||
           ContainsCaseInsensitive(msg, "NotOpened") ||
           ContainsCaseInsensitive(msg, "not open") ||
           ContainsCaseInsensitive(msg, "AccountNotActivated") ||
           ContainsCaseInsensitive(msg, "Unsubscribed") ||
           ContainsCaseInsensitive(msg, "AccessDenied") ||
           ContainsCaseInsensitive(msg, "Unauthorized") ||
           ContainsCaseInsensitive(msg, "Forbidden") ||
           ContainsCaseInsensitive(msg, "NoPermission") ||
           ContainsCaseInsensitive(msg, "NotAuthorized") ||
           ContainsCaseInsensitive(msg, "Arrearage") ||
           ContainsCaseInsensitive(msg, "Arrears") ||
           ContainsCaseInsensitive(msg, "InvalidAccountStatus") ||
           msg.find("10010") != std::string_view::npos ||
           msg.find("10013") != std::string_view::npos ||
           msg.find("50200") != std::string_view::npos ||
           msg.find("50400") != std::string_view::npos ||
           msg.find("未开通") != std::string_view::npos ||
           msg.find("尚未开通") != std::string_view::npos ||
           msg.find("无权限") != std::string_view::npos ||
           msg.find("未授权") != std::string_view::npos ||
           msg.find("欠费") != std::string_view::npos;
}

double ParseVolcengineImageBillingRow(const JsonValue& row) {
    std::string productZh  = Trim(row.Str("ProductZh"));
    std::string product    = Trim(row.Str("Product"));
    std::string configName = Trim(row.Str("ConfigName"));
    std::string element    = Trim(row.Str("Element"));
    std::string unit       = Trim(row.Str("Unit"));

    auto matchLabel = [](std::string_view s) {
        return s.find("图片翻译") != std::string_view::npos ||
               ContainsCaseInsensitive(s, "translateimage") ||
               ContainsCaseInsensitive(s, "imagetranslation") ||
               ContainsCaseInsensitive(s, "image_translation") ||
               ContainsCaseInsensitive(s, "image-translation") ||
               ContainsCaseInsensitive(s, "image translation");
    };
    if (!matchLabel(productZh) && !matchLabel(product) && !matchLabel(configName) && !matchLabel(element)) {
        return 0.0;
    }

    double multiplier = 1.0;
    if (unit == "千张" || unit == "千次") multiplier = 1000.0;
    else if (unit == "万张" || unit == "万次") multiplier = 10000.0;

    const JsonValue& countField = row.Field("Count");
    if (countField.IsNull()) return 0.0;
    std::string numStr = countField.IsString() ? Trim(countField.AsString()) : Trim(countField.RawNumber());
    if (numStr.empty() || numStr == "-") return 0.0;
    auto parsed = TryParseDouble(numStr);
    if (!parsed || *parsed < 0.0) return 0.0;
    return (*parsed) * multiplier;
}

OcrRect ParseVolcOcrRect(const JsonValue& rectArr) {
    OcrRect out;
    if (!rectArr.IsArray() || rectArr.Size() != 4) return out;
    for (const auto& pair : rectArr.AsArray()) {
        if (!pair.IsArray() || pair.Size() != 2 || !pair[0].IsNumber() || !pair[1].IsNumber()) {
            return OcrRect{};
        }
        out.UnionPoint(pair[0].AsDouble(), pair[1].AsDouble());
    }
    return out;
}

} // namespace

VolcengineService::VolcengineService(const HttpClient& client)
    : client_(client),
      translationQuota_("volcengine-translate", "火山引擎机器翻译", kFreeCharacters, "字符",
                        [](const std::exception& e) { return CloudServices::DescribeError("火山引擎", e); }),
      imageQuota_("volcengine-image", "火山引擎图片翻译", kFreeImageCalls, "次",
                  [](const std::exception& e) { return CloudServices::DescribeError("火山引擎", e); }),
      ocrUsage_([this](const Credentials& c, int64_t b, int64_t e, const CancellationToken& t) {
          return QueryOcrUsage(c, b, e, t);
      }, [](const std::exception& e) {
          return CloudServices::DescribeError("火山引擎", e);
      }) {}

std::string VolcengineService::Translate(std::string_view text,
                                         const TranslationLanguage* source,
                                         const TranslationLanguage& target,
                                         const Credentials& credentials,
                                         const CancellationToken& token) {
    std::string result;
    std::string sourceCode = source ? source->CloudCode() : "";
    std::string targetCode = target.CloudCode();
    auto queryFn = [this](const Credentials& c, int64_t now, const CancellationToken& t) {
        return QueryTranslationUsage(c, now, t);
    };

    for (const auto& chunk : CloudServices::TextChunks(text, 5000)) {
        token.ThrowIfCancelled();
        auto split = SplitSurroundingWhitespace(chunk);
        if (split.core.empty()) {
            result += chunk;
            continue;
        }

        int charAmount = static_cast<int>(ToWide(split.core).size());
        JsonValue payload = JsonValue::Object();
        if (!sourceCode.empty()) payload.Set("SourceLanguage", sourceCode);
        payload.Set("TargetLanguage", targetCode);
        JsonValue textList = JsonValue::Array();
        textList.Push(split.core);
        payload.Set("TextList", std::move(textList));
        std::vector<uint8_t> bodyBytes = payload.DumpBytes();

        JsonValue resp = translationQuota_.Send(credentials, charAmount, queryFn, [&]() {
            return SendSigned(VolcOpTranslate(), bodyBytes, credentials, token);
        }, token);

        const JsonValue& list = resp.Field("TranslationList");
        if (!list.IsArray() || list.Size() == 0) throw AppError("火山引擎未返回译文。");
        std::string translated = list[0].Str("Translation");
        if (translated.empty()) throw AppError("火山引擎未返回译文。");

        result += split.prefix;
        result += translated;
        result += split.suffix;
        if (sourceCode.empty()) {
            std::string det = list[0].Str("DetectedSourceLanguage");
            if (!det.empty() && !EqualsIgnoreCase(det, targetCode)) {
                sourceCode = std::move(det);
            }
        }
    }
    return result;
}

std::vector<OcrLine> VolcengineService::RecognizeLines(std::span<const uint8_t> formPayload,
                                                       const Credentials& credentials,
                                                       const CancellationToken& token) {
    std::string serialized = ocrUsage_.Send(credentials, [&]() -> std::pair<std::string, std::string> {
        // Keep response after dispatch so accepted request ID is recorded accurately.
        JsonValue root = SendSigned(VolcOpOcr(), formPayload, credentials, CancellationToken{});
        bool hasCode = false;
        for (const char* fieldName : {"code", "status"}) {
            const JsonValue& f = root.Field(fieldName);
            if (f.IsNumber()) {
                hasCode = true;
                int c = f.AsInt(0);
                if (c != 10000) {
                    std::string msg = root.Str("message", "OCR 请求失败。");
                    throw AppError("火山引擎返回 " + std::to_string(c) + " · " + msg);
                }
            }
        }
        const JsonValue& linesJson = root.Field("data").Field("ocr_infos");
        if (!hasCode || !linesJson.IsArray()) {
            throw AppError("火山引擎 OCR 返回格式异常，请重试。");
        }
        std::vector<OcrLine> lines;
        for (const auto& item : linesJson.AsArray()) {
            std::string lineText = TrimUtf8(item.Str("text"));
            if (lineText.empty()) continue;
            lines.push_back(OcrLine{std::move(lineText), ParseVolcOcrRect(item.Field("rect"))});
        }
        return {root.Str("request_id"), OcrLine::SerializeList(lines)};
    }, token);

    auto lines = OcrLine::DeserializeList(serialized);
    if (lines.empty()) throw AppError("选区中没有识别到文字。");
    return lines;
}

std::string VolcengineService::Recognize(std::span<const uint8_t> formPayload,
                                         const Credentials& credentials,
                                         const CancellationToken& token) {
    auto lines = RecognizeLines(formPayload, credentials, token);
    std::string text = OcrLine::Paragraphs(lines);
    if (text.empty()) throw AppError("选区中没有识别到文字。");
    return text;
}

std::vector<uint8_t> VolcengineService::TranslateImage(std::span<const uint8_t> jpegBytes,
                                                       const TranslationLanguage* source,
                                                       const TranslationLanguage& target,
                                                       const Credentials& credentials,
                                                       const CancellationToken& token) {
    if (jpegBytes.empty()) throw AppError("无效的截图数据。");
    token.ThrowIfCancelled();

    JsonValue payload = JsonValue::Object();
    payload.Set("Image", Base64Encode(jpegBytes));
    if (source) payload.Set("SourceLanguage", source->CloudCode());
    payload.Set("TargetLanguage", target.CloudCode());
    std::vector<uint8_t> bodyBytes = payload.DumpBytes();

    auto queryFn = [this](const Credentials& c, int64_t now, const CancellationToken& t) {
        return QueryImageTranslationUsage(c, now, t);
    };

    JsonValue resp = imageQuota_.Send(credentials, 1, queryFn, [&]() {
        return SendSigned(VolcOpTranslateImage(), bodyBytes, credentials, token, 45000);
    }, token);

    std::string b64 = resp.Str("Image");
    if (b64.empty()) b64 = resp.Str("TranslateImage");
    if (b64.empty()) b64 = resp.Field("Result").Str("Image");
    if (b64.empty()) b64 = resp.Field("Result").Str("TranslateImage");
    if (b64.empty()) throw AppError("火山引擎未返回翻译后的图片。");

    std::vector<uint8_t> imgBytes = Base64Decode(b64);
    if (imgBytes.empty()) throw AppError("无法解码火山引擎返回的图片数据。");
    return imgBytes;
}

std::optional<UsageSnapshot> VolcengineService::ReadUsage(UsageKind kind, bool cached,
                                                          const Credentials& credentials,
                                                          const CancellationToken& token) {
    int64_t now = NowUnixSeconds();
    if (kind == UsageKind::Ocr) return ocrUsage_.Read(credentials, now, cached, token);
    if (kind == UsageKind::ImageTranslation) {
        return imageQuota_.Read(credentials, now, cached,
            [this](const Credentials& c, int64_t tNow, const CancellationToken& t) {
                return QueryImageTranslationUsage(c, tNow, t);
            }, token);
    }
    return translationQuota_.Read(credentials, now, cached,
        [this](const Credentials& c, int64_t tNow, const CancellationToken& t) {
            return QueryTranslationUsage(c, tNow, t);
        }, token);
}

ProviderCapabilities VolcengineService::CheckCapabilities(const Credentials& credentials,
                                                          const CancellationToken& token) {
    ProviderCapabilities caps;
    caps.hasChecked = true;
    caps.checkedAt = NowUnixSeconds();
    bool authFailed = false;

    auto probe = [&](const std::function<void()>& fn, CapabilityCheckItem& out) {
        try {
            fn();
            out.service = CapabilityState::Enabled;
        } catch (const OperationCancelledError&) {
            if (token.IsCancelled()) throw;
            out.service = CapabilityState::Unknown;
            out.detail = "检测超时";
        } catch (const NetworkError& ex) {
            out.service = CapabilityState::Unknown;
            out.detail = ex.what();
        } catch (const std::exception& ex) {
            std::string msg = ex.what();
            if (IsAuthFailureMessage(msg)) {
                authFailed = true;
                out.service = CapabilityState::Disabled;
                out.detail = "访问密钥无效或签名不匹配";
            } else if (IsServiceDisabledMessage(msg)) {
                out.service = CapabilityState::Disabled;
                out.detail = msg;
            } else {
                // Parameter validation errors (e.g. empty TextList/Image) confirm the API is authorized & enabled.
                out.service = CapabilityState::Enabled;
            }
        }
    };

    // 1. Probe Text Translation (0 chars)
    probe([&]() {
        static constexpr std::string_view kBody = R"({"TargetLanguage":"en","TextList":[]})";
        SendSigned(VolcOpTranslate(),
                   {reinterpret_cast<const uint8_t*>(kBody.data()), kBody.size()},
                   credentials, token, 15000);
    }, caps.textTranslate);

    if (authFailed) {
        caps.ocr.service = CapabilityState::Disabled;
        caps.ocr.detail = "访问密钥无效或签名不匹配";
        caps.imageTranslate.service = CapabilityState::Disabled;
        caps.imageTranslate.detail = "访问密钥无效或签名不匹配";
        return caps;
    }

    // 2. Probe OCR (empty payload)
    probe([&]() {
        static constexpr std::string_view kBody = "image_base64=";
        JsonValue root = SendSigned(VolcOpOcr(),
                                    {reinterpret_cast<const uint8_t*>(kBody.data()), kBody.size()},
                                    credentials, token, 15000);
        for (const char* f : {"code", "status"}) {
            if (root.Field(f).IsNumber()) {
                int c = root.Field(f).AsInt(0);
                if (c != 10000) {
                    throw AppError("火山引擎返回 " + std::to_string(c) + " · " + root.Str("message"));
                }
            }
        }
    }, caps.ocr);

    // 3. Probe Image Translation (empty image)
    probe([&]() {
        static constexpr std::string_view kBody = R"({"TargetLanguage":"en","Image":""})";
        SendSigned(VolcOpTranslateImage(),
                   {reinterpret_cast<const uint8_t*>(kBody.data()), kBody.size()},
                   credentials, token, 15000);
    }, caps.imageTranslate);

    // 4. Probe billing usage (shared for text & image translation)
    try {
        int64_t now = NowUnixSeconds();
        auto [textUsed, imgUsed] = QueryBillingUsage(credentials, now, token);
        caps.textTranslate.usage = CapabilityState::Enabled;
        caps.textTranslate.used = textUsed;
        caps.textTranslate.checkedAt = now;
        caps.imageTranslate.usage = CapabilityState::Enabled;
        caps.imageTranslate.used = imgUsed;
        caps.imageTranslate.checkedAt = now;
    } catch (const OperationCancelledError&) {
        if (token.IsCancelled()) throw;
    } catch (const std::exception& ex) {
        std::string msg = ex.what();
        CapabilityState st = IsServiceDisabledMessage(msg) ? CapabilityState::Disabled : CapabilityState::Unknown;
        caps.textTranslate.usage = st;
        caps.imageTranslate.usage = st;
        if (caps.textTranslate.detail.empty()) caps.textTranslate.detail = "用量查询失败：" + msg;
        if (caps.imageTranslate.detail.empty()) caps.imageTranslate.detail = "用量查询失败：" + msg;
    }

    // 5. Probe OCR usage (CloudTrail)
    try {
        auto snap = ocrUsage_.Read(credentials, NowUnixSeconds(), false, token);
        if (snap.has_value()) {
            caps.ocr.usage = CapabilityState::Enabled;
            caps.ocr.used = snap->used;
            caps.ocr.checkedAt = snap->checkedAt;
            caps.ocr.note = snap->note;
        } else {
            caps.ocr.usage = CapabilityState::Enabled;
        }
    } catch (const OperationCancelledError&) {
        if (token.IsCancelled()) throw;
    } catch (const std::exception& ex) {
        std::string msg = ex.what();
        caps.ocr.usage = IsServiceDisabledMessage(msg) ? CapabilityState::Disabled : CapabilityState::Unknown;
        if (caps.ocr.detail.empty()) caps.ocr.detail = "用量查询失败：" + msg;
    }

    return caps;
}

std::pair<double, double> VolcengineService::QueryBillingUsage(const Credentials& credentials, int64_t nowUnix,
                                                               const CancellationToken& token) const {
    constexpr int kPageSize = 100;
    std::string month = BillingMonth(nowUnix);
    double textTotal = 0.0;
    double imgTotal = 0.0;

    for (int offset = 0; ; offset += kPageSize) {
        JsonValue body = JsonValue::Object();
        body.Set("BillPeriod", month);
        body.Set("GroupTerm", 0);
        body.Set("GroupPeriod", 1);
        body.Set("IgnoreZero", 0);
        body.Set("Limit", kPageSize);
        body.Set("Offset", offset);

        JsonValue resp = SendSigned(VolcOpBilling(), body.DumpBytes(), credentials, token);
        const JsonValue& res = resp.Field("Result");
        if (!res.IsObject()) throw AppError("火山引擎返回的账单明细无法计算用量。");
        const JsonValue& entries = res.Field("List");
        if (entries.IsNull()) return {std::max(0.0, textTotal), std::max(0.0, imgTotal)};
        if (!entries.IsArray()) throw AppError("火山引擎返回的账单明细无法计算用量。");

        for (const auto& entry : entries.AsArray()) {
            double img = ParseVolcengineImageBillingRow(entry);
            if (img > 0.0) {
                imgTotal += img;
            } else {
                textTotal += ParseVolcengineBillingRow(entry);
            }
        }
        if (static_cast<int>(entries.Size()) < kPageSize) {
            return {std::max(0.0, textTotal), std::max(0.0, imgTotal)};
        }
    }
}

double VolcengineService::QueryTranslationUsage(const Credentials& credentials, int64_t nowUnix,
                                                const CancellationToken& token) const {
    return QueryBillingUsage(credentials, nowUnix, token).first;
}

double VolcengineService::QueryImageTranslationUsage(const Credentials& credentials, int64_t nowUnix,
                                                     const CancellationToken& token) const {
    return QueryBillingUsage(credentials, nowUnix, token).second;
}

VolcengineOcrUsage::AuditMap VolcengineService::QueryOcrUsage(const Credentials& credentials,
                                                              int64_t beginUnix, int64_t endUnix,
                                                              const CancellationToken& token) const {
    VolcengineOcrUsage::AuditMap calls;
    if (beginUnix >= endUnix) return calls;

    std::string cursor;
    std::unordered_set<std::string> seenCursors;

    while (true) {
        JsonValue cond1 = JsonValue::Object();
        cond1.Set("LookupConditionKey", "EventName");
        cond1.Set("LookupConditionValue", VolcOpOcr().action);

        JsonValue cond2 = JsonValue::Object();
        cond2.Set("LookupConditionKey", "EventSource");
        cond2.Set("LookupConditionValue", VolcOpOcr().service);

        JsonValue conds = JsonValue::Array();
        conds.Push(std::move(cond1));
        conds.Push(std::move(cond2));

        JsonValue body = JsonValue::Object();
        body.Set("StartTime", beginUnix);
        body.Set("EndTime", endUnix);
        body.Set("MaxResults", 100);
        if (!cursor.empty()) body.Set("NextToken", cursor);
        body.Set("LookupConditions", std::move(conds));

        JsonValue resp = SendSigned(VolcOpOcrAudit(), body.DumpBytes(), credentials, token);
        const JsonValue& result = resp.Field("Result");
        const JsonValue& trails = result.Field("Trails");
        cursor = result.Str("NextToken");

        if (trails.IsArray()) {
            for (const auto& record : trails.AsArray()) {
                if (record.Str("EventName") != VolcOpOcr().action ||
                    record.Str("EventSource") != VolcOpOcr().service ||
                    !record.Str("ErrorCode").empty()) {
                    continue;
                }
                std::string detailRaw = record.Str("EventDetail");
                if (!detailRaw.empty()) {
                    try {
                        JsonValue detail = JsonValue::Parse(detailRaw);
                        if (!detail.Str("ErrorCode").empty()) continue;
                    } catch (const JsonError&) {}
                }
                std::string reqId = record.Str("RequestID");
                auto eventTime = ParseIso8601ToUnix(record.Str("EventTime"));
                if (reqId.empty() || !eventTime) {
                    throw JsonError("Missing OCR audit request ID or timestamp.");
                }
                if (*eventTime >= beginUnix && *eventTime <= endUnix) {
                    calls[reqId] = *eventTime;
                }
            }
        } else if (!result.IsObject() || !trails.IsNull() || !cursor.empty()) {
            throw JsonError("Missing OCR audit events.");
        }

        if (cursor.empty()) return calls;
        if (!seenCursors.insert(cursor).second) throw JsonError("Repeated OCR audit page.");
        SleepWithCancellation(250, token);
    }
}

JsonValue VolcengineService::SendSigned(const Operation& op,
                                        std::span<const uint8_t> payload,
                                        const Credentials& credentials,
                                        const CancellationToken& token,
                                        int timeoutMs) const {
    int64_t now = NowUnixSeconds();
    std::string timestamp = FormatCompactUtc(now);
    std::string dateShort = timestamp.substr(0, 8);
    std::string query = std::string("Action=") + op.action + "&Version=" + op.version;
    std::string scope = dateShort + "/cn-north-1/" + op.service + "/request";

    std::string payloadHash = Sha256HexLower(payload);
    static constexpr const char* kSignedHeaders = "content-type;host;x-content-sha256;x-date";
    std::string canonicalHeaders =
        std::string("content-type:") + op.contentType + "\n" +
        "host:" + op.host + "\n" +
        "x-content-sha256:" + payloadHash + "\n" +
        "x-date:" + timestamp + "\n";

    std::string canonicalRequest =
        "POST\n/\n" + query + "\n" + canonicalHeaders + "\n" + kSignedHeaders + "\n" + payloadHash;
    std::string reqHash = Sha256HexLower(canonicalRequest);
    std::string toSign = "HMAC-SHA256\n" + timestamp + "\n" + scope + "\n" + reqHash;

    auto kDate    = HmacSha256(credentials.secretKey, dateShort);
    auto kRegion  = HmacSha256(kDate, {reinterpret_cast<const uint8_t*>("cn-north-1"), 10});
    auto kService = HmacSha256(kRegion, {reinterpret_cast<const uint8_t*>(op.service), std::strlen(op.service)});
    auto kSigning = HmacSha256(kService, {reinterpret_cast<const uint8_t*>("request"), 7});
    std::string signature = HmacSha256HexLower(kSigning, toSign);
    SecureZeroMemory(kSigning.data(), kSigning.size());

    HttpRequest req;
    req.method = "POST";
    req.url = std::string("https://") + op.host + "/?" + query;
    req.headers.emplace_back("Content-Type", op.contentType);
    req.headers.emplace_back("Host", op.host);
    req.headers.emplace_back("X-Content-Sha256", payloadHash);
    req.headers.emplace_back("X-Date", timestamp);
    req.headers.emplace_back("Authorization",
        "HMAC-SHA256 Credential=" + credentials.accessKey + "/" + scope +
        ", SignedHeaders=" + kSignedHeaders + ", Signature=" + signature);
    req.body.assign(payload.begin(), payload.end());
    req.timeoutMs = timeoutMs;

    HttpResponse resp = client_.Send(req, token);
    JsonValue doc;
    bool parsed = false;
    try {
        doc = JsonValue::Parse(resp.body);
        parsed = true;
    } catch (const JsonError&) {
        if (resp.IsSuccess()) throw;
    }

    if (parsed) {
        const JsonValue& err = doc.Field("ResponseMetadata").Field("Error");
        if (auto code = err.OptStr("Code")) {
            throw CloudRejectedError("火山引擎返回 " + *code + " · " + err.Str("Message"));
        }
    }
    if (!resp.IsSuccess()) {
        std::string msg = "火山引擎请求失败（HTTP " + std::to_string(resp.statusCode) + "）。";
        if (resp.statusCode < 500) throw CloudRejectedError(msg);
        throw AppError(msg);
    }
    return doc;
}

// ======================== AliyunService ========================

namespace {

const AliyunService::Operation& AliOpTranslate() {
    static constexpr AliyunService::Operation kOp{"mt.aliyuncs.com", "TranslateGeneral", "2018-10-12"};
    return kOp;
}

const AliyunService::Operation& AliOpTranslateImage() {
    static constexpr AliyunService::Operation kOp{"mt.aliyuncs.com", "TranslateImage", "2018-10-12"};
    return kOp;
}

const AliyunService::Operation& AliOpReport() {
    static constexpr AliyunService::Operation kOp{"mt.aliyuncs.com", "GetTranslateReport", "2018-10-12"};
    return kOp;
}

const AliyunService::Operation& AliOpOcr() {
    static constexpr AliyunService::Operation kOp{"ocr-api.cn-hangzhou.aliyuncs.com", "RecognizeAllText", "2021-07-07"};
    return kOp;
}

const AliyunService::Operation& AliOpOcrAudit() {
    static constexpr AliyunService::Operation kOp{"actiontrail.cn-hangzhou.aliyuncs.com", "LookupEvents", "2020-07-06"};
    return kOp;
}

CloudRejectedError BuildAliyunServiceError(const JsonValue& resp, const std::string& code) {
    if (EqualsIgnoreCase(code, "ocrServiceNotOpen")) {
        return CloudRejectedError("阿里云 OCR 统一识别尚未开通。请在文字识别控制台的「服务管理与开通」中开通此服务。");
    }
    if (code == "10010" || code == "10013" || EqualsIgnoreCase(code, "ServiceNotOpen")) {
        return CloudRejectedError("阿里云对应服务尚未开通或已欠费停用，请在阿里云控制台确认开通状态。");
    }
    return CloudRejectedError("阿里云返回 " + code + " · " + resp.Str("Message", "请求失败。"));
}

JsonValue ParseEmbeddedAliyunData(const JsonValue& val) {
    if (val.IsString()) return JsonValue::Parse(val.AsString());
    if (val.IsObject()) return val;
    throw JsonError("Missing response data.");
}

JsonValue RequireAliyunTranslationData(const JsonValue& resp) {
    auto code = resp.Scalar("Code");
    if (!code) throw JsonError("Missing translation response code.");
    if (*code != "200") throw BuildAliyunServiceError(resp, *code);
    return resp.Field("Data");
}

OcrRect ParseAliOcrRect(const JsonValue& arr) {
    OcrRect out;
    if (!arr.IsArray() || arr.Size() != 4) return out;
    for (const auto& corner : arr.AsArray()) {
        const JsonValue& x = corner.Field("X");
        const JsonValue& y = corner.Field("Y");
        if (!x.IsNumber() || !y.IsNumber()) return OcrRect{};
        out.UnionPoint(x.AsDouble(), y.AsDouble());
    }
    return out;
}

} // namespace

AliyunService::AliyunService(const HttpClient& client)
    : client_(client),
      translationQuota_("aliyun-translate", "阿里云机器翻译", kFreeCharacters, "字符",
                        [](const std::exception& e) { return CloudServices::DescribeError("阿里云", e); }),
      ocrQuota_("aliyun-ocr", "阿里云 OCR", kFreeOcrCalls, "次",
                [](const std::exception& e) { return CloudServices::DescribeError("阿里云", e); }),
      imageQuota_("aliyun-image", "阿里云图片翻译", kFreeImageCalls, "次",
                  [](const std::exception& e) { return CloudServices::DescribeError("阿里云", e); }) {}

std::string AliyunService::Translate(std::string_view text,
                                     const TranslationLanguage* source,
                                     const TranslationLanguage& target,
                                     const Credentials& credentials,
                                     const CancellationToken& token) {
    auto mapCode = [](const TranslationLanguage& l) -> std::string {
        return std::strcmp(l.code, "zh-Hant") == 0 ? "zh-tw" : l.CloudCode();
    };
    std::string sourceCode = source ? mapCode(*source) : "auto";
    std::string targetCode = mapCode(target);

    std::string working(text);
    // Traditional Chinese pairs other than zh <-> zh-tw pivot through Simplified Chinese.
    if ((sourceCode == "zh-tw" && targetCode != "zh" && targetCode != "zh-tw") ||
        (targetCode == "zh-tw" && sourceCode != "zh" && sourceCode != "zh-tw")) {
        working = TranslateChunks(working, sourceCode, "zh", credentials, token);
        sourceCode = "zh";
    }
    return TranslateChunks(working, sourceCode, targetCode, credentials, token);
}

std::string AliyunService::TranslateChunks(std::string_view text,
                                           std::string_view sourceCode,
                                           std::string_view targetCode,
                                           const Credentials& credentials,
                                           const CancellationToken& token) {
    if (sourceCode == targetCode) return std::string(text);
    auto queryFn = [this](const Credentials& c, int64_t now, const CancellationToken& t) {
        return QueryTranslationUsage(c, now, t);
    };

    std::string result;
    for (const auto& chunk : CloudServices::TextChunks(text, 4999)) {
        token.ThrowIfCancelled();
        auto split = SplitSurroundingWhitespace(chunk);
        if (split.core.empty()) {
            result += chunk;
            continue;
        }

        std::string form = FormUrlEncode({
            {"FormatType", "text"},
            {"Scene", "general"},
            {"SourceLanguage", std::string(sourceCode)},
            {"TargetLanguage", std::string(targetCode)},
            {"SourceText", std::string(split.core)}
        });
        std::span<const uint8_t> bodyBytes(reinterpret_cast<const uint8_t*>(form.data()), form.size());
        int charAmount = static_cast<int>(ToWide(split.core).size());

        std::string translated = translationQuota_.Send(credentials, charAmount, queryFn, [&]() {
            JsonValue resp = SendSigned(AliOpTranslate(), "POST", {}, bodyBytes,
                                        "application/x-www-form-urlencoded", credentials, token);
            JsonValue data = RequireAliyunTranslationData(resp);
            std::string t = data.Str("Translated");
            if (t.empty()) throw AppError("阿里云未返回译文。");
            return t;
        }, token);

        result += split.prefix;
        result += translated;
        result += split.suffix;
    }
    return result;
}

std::vector<OcrLine> AliyunService::RecognizeLines(std::span<const uint8_t> jpegBody,
                                                   const Credentials& credentials,
                                                   const CancellationToken& token) {
    JsonValue multiCfg = JsonValue::Object();
    multiCfg.Set("Languages", "chn,eng,ja,kor,lading,rus,tai,mys,idn,viet,ukr");

    std::vector<std::pair<std::string, std::string>> params = {
        {"Type", "MultiLang"},
        {"MultiLanConfig", multiCfg.Dump()},
        {"OutputCoordinate", "points"},
        {"OutputOricoord", "true"}
    };

    auto queryFn = [this](const Credentials& c, int64_t now, const CancellationToken& t) {
        return QueryOcrUsage(c, now, t);
    };

    JsonValue data = ocrQuota_.Send(credentials, 1, queryFn, [&]() {
        JsonValue resp = SendSigned(AliOpOcr(), "POST", params, jpegBody,
                                    "application/octet-stream", credentials, token);
        if (auto code = resp.Scalar("Code")) {
            if (!code->empty() && *code != "200" && *code != "Success") {
                throw BuildAliyunServiceError(resp, *code);
            }
        }
        return ParseEmbeddedAliyunData(resp.Field("Data"));
    }, token);

    std::vector<OcrLine> lines;
    const JsonValue& subImages = data.Field("SubImages");
    if (subImages.IsArray()) {
        for (const auto& sub : subImages.AsArray()) {
            const JsonValue& blocks = sub.Field("BlockInfo").Field("BlockDetails");
            if (!blocks.IsArray()) continue;
            for (const auto& blk : blocks.AsArray()) {
                std::string t = TrimUtf8(blk.Str("BlockContent"));
                if (t.empty()) continue;
                lines.push_back(OcrLine{std::move(t), ParseAliOcrRect(blk.Field("BlockPoints"))});
            }
        }
    }
    return lines;
}

std::string AliyunService::Recognize(std::span<const uint8_t> jpegBody,
                                     const Credentials& credentials,
                                     const CancellationToken& token) {
    auto lines = RecognizeLines(jpegBody, credentials, token);
    std::string text = OcrLine::Paragraphs(lines);
    if (text.empty()) throw AppError("选区中没有识别到文字。");
    return text;
}

std::vector<uint8_t> AliyunService::TranslateImage(std::span<const uint8_t> jpegBytes,
                                                   const TranslationLanguage* source,
                                                   const TranslationLanguage& target,
                                                   const Credentials& credentials,
                                                   const CancellationToken& token) {
    if (jpegBytes.empty()) throw AppError("无效的截图数据。");
    token.ThrowIfCancelled();

    auto mapCode = [](const TranslationLanguage& l) -> std::string {
        return std::strcmp(l.code, "zh-Hant") == 0 ? "zh-tw" : l.CloudCode();
    };
    std::string sourceCode = source ? mapCode(*source) : "auto";
    std::string targetCode = mapCode(target);

    std::string b64 = Base64Encode(jpegBytes);
    std::string form = FormUrlEncode({
        {"Field", "general"},
        {"SourceLanguage", sourceCode},
        {"TargetLanguage", targetCode},
        {"ImageBase64", b64}
    });
    if (!b64.empty()) SecureZeroMemory(b64.data(), b64.size());
    std::span<const uint8_t> bodyBytes(reinterpret_cast<const uint8_t*>(form.data()), form.size());

    auto queryFn = [this](const Credentials& c, int64_t now, const CancellationToken& t) {
        return QueryImageTranslationUsage(c, now, t);
    };

    std::string finalUrl = imageQuota_.Send(credentials, 1, queryFn, [&]() {
        JsonValue resp = SendSigned(AliOpTranslateImage(), "POST", {}, bodyBytes,
                                    "application/x-www-form-urlencoded", credentials, token, 45000);
        JsonValue data = RequireAliyunTranslationData(resp);
        std::string url = Trim(data.Str("FinalImageUrl"));
        if (url.empty()) throw AppError("阿里云未返回翻译后的图片链接。");
        return url;
    }, token);

    if (!form.empty()) SecureZeroMemory(form.data(), form.size());

    HttpRequest dlReq;
    dlReq.method = "GET";
    dlReq.url = finalUrl;
    dlReq.timeoutMs = 45000;
    HttpResponse dlResp = client_.Download(dlReq, 16 * 1024 * 1024, nullptr, token);
    if (!dlResp.IsSuccess() || dlResp.body.empty()) {
        throw AppError("无法下载阿里云翻译后的图片（HTTP " + std::to_string(dlResp.statusCode) + "）。");
    }
    return dlResp.body;
}

std::optional<UsageSnapshot> AliyunService::ReadUsage(UsageKind kind, bool cached,
                                                      const Credentials& credentials,
                                                      const CancellationToken& token) {
    int64_t now = NowUnixSeconds();
    if (kind == UsageKind::Ocr) {
        return ocrQuota_.Read(credentials, now, cached,
            [this](const Credentials& c, int64_t tNow, const CancellationToken& t) {
                return QueryOcrUsage(c, tNow, t);
            }, token);
    }
    if (kind == UsageKind::ImageTranslation) {
        return imageQuota_.Read(credentials, now, cached,
            [this](const Credentials& c, int64_t tNow, const CancellationToken& t) {
                return QueryImageTranslationUsage(c, tNow, t);
            }, token);
    }
    return translationQuota_.Read(credentials, now, cached,
        [this](const Credentials& c, int64_t tNow, const CancellationToken& t) {
            return QueryTranslationUsage(c, tNow, t);
        }, token);
}

ProviderCapabilities AliyunService::CheckCapabilities(const Credentials& credentials,
                                                      const CancellationToken& token) {
    ProviderCapabilities caps;
    caps.hasChecked = true;
    caps.checkedAt = NowUnixSeconds();
    bool authFailed = false;

    auto probe = [&](const std::function<void()>& fn, CapabilityCheckItem& out) {
        try {
            fn();
            out.service = CapabilityState::Enabled;
        } catch (const OperationCancelledError&) {
            if (token.IsCancelled()) throw;
            out.service = CapabilityState::Unknown;
            out.detail = "检测超时";
        } catch (const NetworkError& ex) {
            out.service = CapabilityState::Unknown;
            out.detail = ex.what();
        } catch (const std::exception& ex) {
            std::string msg = ex.what();
            if (IsAuthFailureMessage(msg)) {
                authFailed = true;
                out.service = CapabilityState::Disabled;
                out.detail = "访问密钥无效或签名不匹配";
            } else if (IsServiceDisabledMessage(msg)) {
                out.service = CapabilityState::Disabled;
                out.detail = msg;
            } else {
                // Parameter validation errors (e.g. 10004 missing SourceText / ImageBase64 / Body) confirm access.
                out.service = CapabilityState::Enabled;
            }
        }
    };

    // 1. Probe Text Translation (empty SourceText, 0 chars)
    probe([&]() {
        std::string form = FormUrlEncode({
            {"FormatType", "text"},
            {"Scene", "general"},
            {"SourceLanguage", "zh"},
            {"TargetLanguage", "en"},
            {"SourceText", ""}
        });
        JsonValue resp = SendSigned(AliOpTranslate(), "POST", {},
                                    {reinterpret_cast<const uint8_t*>(form.data()), form.size()},
                                    "application/x-www-form-urlencoded", credentials, token, 15000);
        RequireAliyunTranslationData(resp);
    }, caps.textTranslate);

    if (authFailed) {
        caps.ocr.service = CapabilityState::Disabled;
        caps.ocr.detail = "访问密钥无效或签名不匹配";
        caps.imageTranslate.service = CapabilityState::Disabled;
        caps.imageTranslate.detail = "访问密钥无效或签名不匹配";
        return caps;
    }

    // 2. Probe OCR (empty body, 0 calls)
    probe([&]() {
        std::vector<std::pair<std::string, std::string>> params = {{"Type", "MultiLang"}};
        JsonValue resp = SendSigned(AliOpOcr(), "POST", params, {},
                                    "application/octet-stream", credentials, token, 15000);
        if (auto code = resp.Scalar("Code"); code && !code->empty() && *code != "200" && *code != "Success") {
            throw BuildAliyunServiceError(resp, *code);
        }
    }, caps.ocr);

    // 3. Probe Image Translation (empty ImageBase64, 0 calls)
    probe([&]() {
        std::string form = FormUrlEncode({
            {"Field", "general"},
            {"SourceLanguage", "zh"},
            {"TargetLanguage", "en"},
            {"ImageBase64", ""}
        });
        JsonValue resp = SendSigned(AliOpTranslateImage(), "POST", {},
                                    {reinterpret_cast<const uint8_t*>(form.data()), form.size()},
                                    "application/x-www-form-urlencoded", credentials, token, 15000);
        RequireAliyunTranslationData(resp);
    }, caps.imageTranslate);

    // 4. Probe usage queries (simultaneously checks usage permissions & populates initial usage)
    auto probeUsage = [&](const std::function<double()>& fn, CapabilityCheckItem& out) {
        try {
            int64_t now = NowUnixSeconds();
            double used = fn();
            out.usage = CapabilityState::Enabled;
            out.used = used;
            out.checkedAt = now;
        } catch (const OperationCancelledError&) {
            if (token.IsCancelled()) throw;
        } catch (const std::exception& ex) {
            std::string msg = ex.what();
            out.usage = IsServiceDisabledMessage(msg) ? CapabilityState::Disabled : CapabilityState::Unknown;
            if (out.detail.empty()) out.detail = "用量查询失败：" + msg;
        }
    };

    int64_t now = NowUnixSeconds();
    probeUsage([&]() { return QueryTranslationUsage(credentials, now, token); }, caps.textTranslate);
    probeUsage([&]() { return QueryOcrUsage(credentials, now, token); }, caps.ocr);
    probeUsage([&]() { return QueryImageTranslationUsage(credentials, now, token); }, caps.imageTranslate);

    return caps;
}

double AliyunService::QueryTranslateReport(const char* apiName, const Credentials& credentials, int64_t nowUnix,
                                           const CancellationToken& token) const {
    std::vector<std::pair<std::string, std::string>> params = {
        {"ApiName", apiName},
        {"Group", "day"},
        {"BeginTime", FormatBillingDateTime(BillingMonthStartUnix(nowUnix))},
        {"EndTime", FormatBillingDateTime(nowUnix)}
    };
    JsonValue resp = SendSigned(AliOpReport(), "GET", params, {}, nullptr, credentials, token);
    JsonValue report = ParseEmbeddedAliyunData(RequireAliyunTranslationData(resp));
    const JsonValue& rows = report.Field("result");
    if (!rows.IsArray()) throw JsonError("Missing report rows.");

    double total = 0.0;
    for (const auto& row : rows.AsArray()) {
        auto s = row.Scalar("total");
        auto count = s ? TryParseDouble(*s) : std::nullopt;
        if (!count || *count < 0.0) throw JsonError("Invalid report total.");
        total += *count;
    }
    return total;
}

double AliyunService::QueryTranslationUsage(const Credentials& credentials, int64_t nowUnix,
                                            const CancellationToken& token) const {
    return QueryTranslateReport("translate_standard", credentials, nowUnix, token);
}

double AliyunService::QueryImageTranslationUsage(const Credentials& credentials, int64_t nowUnix,
                                                 const CancellationToken& token) const {
    return QueryTranslateReport("it_general", credentials, nowUnix, token);
}

double AliyunService::QueryOcrUsage(const Credentials& credentials, int64_t nowUnix,
                                    const CancellationToken& token) const {
    int64_t end = nowUnix;
    int64_t start = BillingMonthStartUnix(nowUnix);
    std::unordered_set<std::string> requests;

    for (int64_t begin = start; begin < end; ) {
        int64_t until = (end - begin > 30LL * 86400) ? (begin + 30LL * 86400) : end;

        std::vector<std::pair<std::string, std::string>> params = {
            {"StartTime", FormatIso8601Utc(begin)},
            {"EndTime", FormatIso8601Utc(until)},
            {"LookupAttribute.1.Key", "EventName"},
            {"LookupAttribute.1.Value", AliOpOcr().action},
            {"MaxResults", "50"}
        };

        std::unordered_set<std::string> seenCursors;
        while (true) {
            JsonValue resp = SendSigned(AliOpOcrAudit(), "GET", params, {}, nullptr, credentials, token);
            const JsonValue& events = resp.Field("Events");
            if (!events.IsArray()) throw JsonError("Missing audit events.");

            for (const auto& rec : events.AsArray()) {
                if (rec.Str("eventName") != AliOpOcr().action) continue;
                if (auto errCode = rec.Scalar("errorCode"); errCode && !errCode->empty()) continue;
                std::string id = rec.Str("requestId");
                if (id.empty()) id = rec.Str("eventId");
                if (id.empty()) throw JsonError("Missing audit event identifier.");
                requests.insert(std::move(id));
            }

            std::string cursor = resp.Str("NextToken");
            if (cursor.empty()) break;
            if (!seenCursors.insert(cursor).second) throw JsonError("Repeated audit page.");

            bool replaced = false;
            for (auto& [k, v] : params) {
                if (k == "NextToken") { v = cursor; replaced = true; break; }
            }
            if (!replaced) params.emplace_back("NextToken", cursor);
            SleepWithCancellation(550, token);
        }

        if (until == end) break;
        begin = until - 1;
        SleepWithCancellation(550, token);
    }
    return static_cast<double>(requests.size());
}

JsonValue AliyunService::SendSigned(const Operation& op,
                                    const char* method,
                                    const std::vector<std::pair<std::string, std::string>>& queryParams,
                                    std::span<const uint8_t> body,
                                    const char* contentType,
                                    const Credentials& credentials,
                                    const CancellationToken& token,
                                    int timeoutMs) const {
    token.ThrowIfCancelled();

    std::vector<std::pair<std::string, std::string>> encodedParams;
    encodedParams.reserve(queryParams.size());
    for (const auto& [k, v] : queryParams) {
        encodedParams.emplace_back(UrlEncode(k), UrlEncode(v));
    }
    std::sort(encodedParams.begin(), encodedParams.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });

    std::string query;
    for (size_t i = 0; i < encodedParams.size(); ++i) {
        if (i > 0) query.push_back('&');
        query += encodedParams[i].first + "=" + encodedParams[i].second;
    }

    std::string payloadHash = Sha256HexLower(body);
    std::map<std::string, std::string> headers = {
        {"host", op.host},
        {"x-acs-action", op.action},
        {"x-acs-content-sha256", payloadHash},
        {"x-acs-date", FormatIso8601Utc(NowUnixSeconds())},
        {"x-acs-signature-nonce", RandomHex(16)},
        {"x-acs-version", op.version}
    };
    if (contentType) headers["content-type"] = contentType;

    std::string signedHeaders;
    std::string canonicalHeaders;
    for (const auto& [k, v] : headers) {
        if (!signedHeaders.empty()) signedHeaders.push_back(';');
        signedHeaders += k;
        canonicalHeaders += k + ":" + v + "\n";
    }

    std::string canonicalRequest =
        std::string(method) + "\n/\n" + query + "\n" + canonicalHeaders + "\n" + signedHeaders + "\n" + payloadHash;
    std::string requestHash = Sha256HexLower(canonicalRequest);
    std::string toSign = "ACS3-HMAC-SHA256\n" + requestHash;

    std::span<const uint8_t> keySpan(reinterpret_cast<const uint8_t*>(credentials.secretKey.data()),
                                     credentials.secretKey.size());
    std::string signature = HmacSha256HexLower(keySpan, toSign);

    HttpRequest req;
    req.method = method;
    req.url = std::string("https://") + op.host + "/" + (query.empty() ? "" : ("?" + query));
    for (const auto& [k, v] : headers) {
        req.headers.emplace_back(k, v);
    }
    req.headers.emplace_back("Accept", "application/json");
    req.headers.emplace_back("Authorization",
        "ACS3-HMAC-SHA256 Credential=" + credentials.accessKey +
        ",SignedHeaders=" + signedHeaders + ",Signature=" + signature);
    if (contentType) {
        req.body.assign(body.begin(), body.end());
    }
    req.timeoutMs = timeoutMs;

    HttpResponse resp = client_.Send(req, token);
    if (resp.IsSuccess()) {
        return JsonValue::Parse(resp.body);
    }

    try {
        JsonValue details = JsonValue::Parse(resp.body);
        if (auto code = details.Scalar("Code"); code && !code->empty()) {
            if (std::strcmp(op.action, AliOpOcrAudit().action) == 0 &&
                (*code == "NoPermission" || *code == "Forbidden" || *code == "NotAuthorized")) {
                throw AppError("请为当前 RAM 用户授予 actiontrail:LookupEvents 只读权限。");
            }
            throw BuildAliyunServiceError(details, *code);
        }
    } catch (const JsonError&) {}
    std::string httpErrMsg = "阿里云请求失败（HTTP " + std::to_string(resp.statusCode) + "）。";
    if (resp.statusCode >= 400 && resp.statusCode < 500) {
        throw CloudRejectedError(httpErrMsg);
    }
    throw AppError(httpErrMsg);
}

// ======================== CloudServices Router ========================

CloudServices::CloudServices()
    : openAi_(http_), google_(http_), edge_(http_), volcengine_(http_), aliyun_(http_) {}

std::string CloudServices::TranslateSupplier(std::string_view supplierId,
                                             CloudProvider fallbackProvider,
                                             std::string_view text,
                                             const TranslationLanguage* source,
                                             const TranslationLanguage& target,
                                             const CancellationToken& token) {
    Preferences prefs = Preferences::Load();
    const SupplierConfig* supplier = prefs.FindSupplier(supplierId);
    if (!supplier) supplier = prefs.FindSupplier(fallbackProvider);
    if (!supplier) throw AppError("该翻译供应商已移除，请在设置中检查。");

    switch (supplier->kind) {
        case SupplierKind::Bilibili:
        case SupplierKind::OpenAiCompatible: {
            bool isBili = (supplier->kind == SupplierKind::Bilibili);
            OpenAiEndpointOptions opts;
            opts.serviceName = supplier->DisplayName();
            opts.baseUrl = (isBili && Trim(supplier->baseUrl).empty())
                ? "https://index-translate.bilibili.com/v1"
                : supplier->baseUrl;
            opts.model = (isBili && Trim(supplier->model).empty())
                ? "Index-Translate-35B-A3B"
                : supplier->model;
            opts.allowKeyless = supplier->allowKeyless;
            opts.userAgent = supplier->userAgent;
            opts.useIndexTranslatePrompt = isBili;
            opts.disableThinking = isBili;

            auto apiKey = Preferences::ReadSupplierApiKey(supplier->id);
            std::optional<std::string_view> keyView;
            if (apiKey) keyView = *apiKey;
            return openAi_.Translate(text, source, target, opts, keyView, token);
        }
        case SupplierKind::Google:
            return google_.Translate(text, source, target, token);
        case SupplierKind::Edge:
            return edge_.Translate(text, source, target, token);
        case SupplierKind::Volcengine:
            return volcengine_.Translate(text, source, target,
                                         Preferences::RequireCredentials(CloudProvider::Volcengine), token);
        case SupplierKind::Aliyun:
            return aliyun_.Translate(text, source, target,
                                     Preferences::RequireCredentials(CloudProvider::Aliyun), token);
        case SupplierKind::WindowsOcr:
            break;
    }
    throw AppError("不支持的翻译供应商。");
}

std::string CloudServices::Recognize(CloudProvider provider,
                                     std::span<const uint8_t> payload,
                                     const CancellationToken& token) {
    Preferences prefs = Preferences::Load();
    if (provider == CloudProvider::WindowsOcr) {
        return WindowsOcr::RecognizeEncoded(payload, prefs.source, token);
    }
    auto avail = prefs.AvailableOcrProviders();
    if (std::find(avail.begin(), avail.end(), provider) == avail.end()) {
        throw AppError("请先在设置「供应商」中添加并配置" + CloudProviderName(provider) + "密钥。");
    }
    Credentials creds = Preferences::RequireCredentials(provider);
    if (provider == CloudProvider::Aliyun) {
        return aliyun_.Recognize(payload, creds, token);
    }
    return volcengine_.Recognize(payload, creds, token);
}

std::vector<OcrLine> CloudServices::RecognizeLines(CloudProvider provider,
                                                   std::span<const uint8_t> payload,
                                                   const CancellationToken& token) {
    Preferences prefs = Preferences::Load();
    if (provider == CloudProvider::WindowsOcr) {
        RawBitmap decoded = OcrImage::DecodeImageBytes(payload);
        return WindowsOcr::RecognizeLines(decoded, prefs.source, token);
    }
    auto avail = prefs.AvailableOcrProviders();
    if (std::find(avail.begin(), avail.end(), provider) == avail.end()) {
        throw AppError("请先在设置「供应商」中添加并配置" + CloudProviderName(provider) + "密钥。");
    }
    Credentials creds = Preferences::RequireCredentials(provider);
    if (provider == CloudProvider::Aliyun) {
        return aliyun_.RecognizeLines(payload, creds, token);
    }
    return volcengine_.RecognizeLines(payload, creds, token);
}

std::vector<uint8_t> CloudServices::TranslateImage(CloudProvider provider,
                                                   std::span<const uint8_t> jpegBytes,
                                                   const TranslationLanguage* source,
                                                   const TranslationLanguage& target,
                                                   const CancellationToken& token) {
    Preferences prefs = Preferences::Load();
    auto avail = prefs.AvailableImageTranslateProviders();
    if (std::find(avail.begin(), avail.end(), provider) == avail.end()) {
        throw AppError("请先在设置「供应商」中配置并开通" + CloudProviderName(provider) + "图片翻译。");
    }
    Credentials creds = Preferences::RequireCredentials(provider);
    if (provider == CloudProvider::Aliyun) {
        return aliyun_.TranslateImage(jpegBytes, source, target, creds, token);
    }
    if (provider == CloudProvider::Volcengine) {
        return volcengine_.TranslateImage(jpegBytes, source, target, creds, token);
    }
    throw AppError("不支持的原生图片翻译供应商。");
}

std::optional<UsageSnapshot> CloudServices::ReadUsage(CloudProvider provider,
                                                      UsageKind kind,
                                                      bool cached,
                                                      const CancellationToken& token) {
    if (!HasQuota(provider)) return std::nullopt;
    Credentials creds = Preferences::RequireCredentials(provider);
    if (provider == CloudProvider::Aliyun) {
        return aliyun_.ReadUsage(kind, cached, creds, token);
    }
    return volcengine_.ReadUsage(kind, cached, creds, token);
}

ProviderCapabilities CloudServices::CheckCapabilities(CloudProvider provider,
                                                      const CancellationToken& token) {
    if (!HasQuota(provider)) return {};
    Credentials creds = Preferences::RequireCredentials(provider);
    if (provider == CloudProvider::Aliyun) {
        return aliyun_.CheckCapabilities(creds, token);
    }
    return volcengine_.CheckCapabilities(creds, token);
}

} // namespace luqri
