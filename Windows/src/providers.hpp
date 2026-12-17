#pragma once

#include "crypto_http.hpp"
#include "ocr_image.hpp"
#include "preferences.hpp"
#include "quota.hpp"

namespace luqri {

struct OpenAiEndpointOptions {
    std::string serviceName;
    std::string baseUrl;
    std::string model;
    bool allowKeyless = false;
    std::string userAgent;
    bool useIndexTranslatePrompt = false;
    bool disableThinking = false;
};

class OpenAiCompatibleService {
public:
    explicit OpenAiCompatibleService(const HttpClient& client) : client_(client) {}

    std::string Translate(std::string_view text,
                          const TranslationLanguage* source,
                          const TranslationLanguage& target,
                          const OpenAiEndpointOptions& options,
                          std::optional<std::string_view> apiKey,
                          const CancellationToken& token) const;

    static std::string ResolveCompletionsUrl(std::string_view rawBaseUrl,
                                             std::string_view serviceName = "OpenAI 兼容");
    static std::string StripThinkingBlock(std::string_view text);

private:
    std::string SendCompletion(const std::string& endpoint,
                               const std::string& hostLower,
                               const std::string& model,
                               std::string_view content,
                               const TranslationLanguage* source,
                               const TranslationLanguage& target,
                               std::string_view serviceName,
                               std::string_view apiKey,
                               std::string_view userAgent,
                               bool isIndexTranslate,
                               bool disableThinking,
                               const CancellationToken& token) const;

    const HttpClient& client_;
};

class GoogleTranslateService {
public:
    explicit GoogleTranslateService(const HttpClient& client) : client_(client) {}

    std::string Translate(std::string_view text,
                          const TranslationLanguage* source,
                          const TranslationLanguage& target,
                          const CancellationToken& token) const;

private:
    std::pair<std::string, std::string> TranslateChunk(std::string_view chunk,
                                                       std::string_view sourceCode,
                                                       std::string_view targetCode,
                                                       const CancellationToken& token) const;
    const HttpClient& client_;
};

class EdgeTranslateService {
public:
    explicit EdgeTranslateService(const HttpClient& client) : client_(client) {}

    std::string Translate(std::string_view text,
                          const TranslationLanguage* source,
                          const TranslationLanguage& target,
                          const CancellationToken& token) const;

private:
    std::pair<std::string, std::string> TranslateChunk(std::string_view chunk,
                                                       std::string_view sourceCode,
                                                       std::string_view targetCode,
                                                       const CancellationToken& token) const;
    std::pair<std::string, std::string> TranslateChunkCognitive(std::string_view chunk,
                                                                std::string_view sourceCode,
                                                                std::string_view targetCode,
                                                                const CancellationToken& token) const;
    std::string EnsureEdgeBearerToken(bool forceRefresh, const CancellationToken& token) const;

    const HttpClient& client_;
    mutable std::mutex authMutex_;
    mutable std::string cachedJwt_;
    mutable int64_t cachedJwtExpiresUnix_ = 0;
};

class VolcengineService {
public:
    struct Operation {
        const char* host;
        const char* action;
        const char* version;
        const char* service;
        const char* contentType;
    };

    static constexpr double kFreeCharacters = 2'000'000.0;
    static constexpr double kFreeImageCalls = 0.0; // 按量计费，仅记录用量不设硬拦截

    explicit VolcengineService(const HttpClient& client);

    std::string Translate(std::string_view text,
                          const TranslationLanguage* source,
                          const TranslationLanguage& target,
                          const Credentials& credentials,
                          const CancellationToken& token);

    std::string Recognize(std::span<const uint8_t> formPayload,
                          const Credentials& credentials,
                          const CancellationToken& token);

    std::vector<OcrLine> RecognizeLines(std::span<const uint8_t> formPayload,
                                        const Credentials& credentials,
                                        const CancellationToken& token);

    std::vector<uint8_t> TranslateImage(std::span<const uint8_t> jpegBytes,
                                        const TranslationLanguage* source,
                                        const TranslationLanguage& target,
                                        const Credentials& credentials,
                                        const CancellationToken& token);

    std::optional<UsageSnapshot> ReadUsage(UsageKind kind, bool cached,
                                           const Credentials& credentials,
                                           const CancellationToken& token);

    ProviderCapabilities CheckCapabilities(const Credentials& credentials,
                                           const CancellationToken& token);

private:
    JsonValue SendSigned(const Operation& op,
                         std::span<const uint8_t> payload,
                         const Credentials& credentials,
                         const CancellationToken& token,
                         int timeoutMs = 20000) const;

    std::pair<double, double> QueryBillingUsage(const Credentials& credentials, int64_t nowUnix,
                                                const CancellationToken& token) const;
    double QueryTranslationUsage(const Credentials& credentials, int64_t nowUnix, const CancellationToken& token) const;
    double QueryImageTranslationUsage(const Credentials& credentials, int64_t nowUnix, const CancellationToken& token) const;
    VolcengineOcrUsage::AuditMap QueryOcrUsage(const Credentials& credentials, int64_t beginUnix, int64_t endUnix,
                                               const CancellationToken& token) const;

    const HttpClient& client_;
    MonthlyQuota translationQuota_;
    MonthlyQuota imageQuota_;
    VolcengineOcrUsage ocrUsage_;
};

class AliyunService {
public:
    struct Operation {
        const char* host;
        const char* action;
        const char* version;
    };

    static constexpr double kFreeCharacters = 1'000'000.0;
    static constexpr double kFreeOcrCalls   = 200.0;
    static constexpr double kFreeImageCalls = 100.0;

    explicit AliyunService(const HttpClient& client);

    std::string Translate(std::string_view text,
                          const TranslationLanguage* source,
                          const TranslationLanguage& target,
                          const Credentials& credentials,
                          const CancellationToken& token);

    std::string Recognize(std::span<const uint8_t> jpegBody,
                          const Credentials& credentials,
                          const CancellationToken& token);

    std::vector<OcrLine> RecognizeLines(std::span<const uint8_t> jpegBody,
                                        const Credentials& credentials,
                                        const CancellationToken& token);

    std::vector<uint8_t> TranslateImage(std::span<const uint8_t> jpegBytes,
                                        const TranslationLanguage* source,
                                        const TranslationLanguage& target,
                                        const Credentials& credentials,
                                        const CancellationToken& token);

    std::optional<UsageSnapshot> ReadUsage(UsageKind kind, bool cached,
                                           const Credentials& credentials,
                                           const CancellationToken& token);

    ProviderCapabilities CheckCapabilities(const Credentials& credentials,
                                           const CancellationToken& token);

private:
    std::string TranslateChunks(std::string_view text,
                                std::string_view sourceCode,
                                std::string_view targetCode,
                                const Credentials& credentials,
                                const CancellationToken& token);

    JsonValue SendSigned(const Operation& op,
                         const char* method,
                         const std::vector<std::pair<std::string, std::string>>& queryParams,
                         std::span<const uint8_t> body,
                         const char* contentType,
                         const Credentials& credentials,
                         const CancellationToken& token,
                         int timeoutMs = 20000) const;

    double QueryTranslateReport(const char* apiName, const Credentials& credentials, int64_t nowUnix,
                                const CancellationToken& token) const;
    double QueryTranslationUsage(const Credentials& credentials, int64_t nowUnix, const CancellationToken& token) const;
    double QueryImageTranslationUsage(const Credentials& credentials, int64_t nowUnix, const CancellationToken& token) const;
    double QueryOcrUsage(const Credentials& credentials, int64_t nowUnix, const CancellationToken& token) const;

    const HttpClient& client_;
    MonthlyQuota translationQuota_;
    MonthlyQuota ocrQuota_;
    MonthlyQuota imageQuota_;
};

class CloudServices {
public:
    CloudServices();

    std::string TranslateSupplier(std::string_view supplierId,
                                  CloudProvider fallbackProvider,
                                  std::string_view text,
                                  const TranslationLanguage* source,
                                  const TranslationLanguage& target,
                                  const CancellationToken& token);

    std::string Recognize(CloudProvider provider,
                          std::span<const uint8_t> payload,
                          const CancellationToken& token);

    std::vector<OcrLine> RecognizeLines(CloudProvider provider,
                                        std::span<const uint8_t> payload,
                                        const CancellationToken& token);

    std::vector<uint8_t> TranslateImage(CloudProvider provider,
                                        std::span<const uint8_t> jpegBytes,
                                        const TranslationLanguage* source,
                                        const TranslationLanguage& target,
                                        const CancellationToken& token);

    std::optional<UsageSnapshot> ReadUsage(CloudProvider provider,
                                           UsageKind kind,
                                           bool cached,
                                           const CancellationToken& token);

    ProviderCapabilities CheckCapabilities(CloudProvider provider,
                                           const CancellationToken& token);

    static bool HasQuota(CloudProvider provider) noexcept {
        return provider == CloudProvider::Volcengine || provider == CloudProvider::Aliyun;
    }

    static std::string DescribeError(std::string_view serviceName, const std::exception& error);
    static std::vector<std::string> TextChunks(std::string_view utf8Text, size_t maxUtf16Units);

private:
    HttpClient http_;
    OpenAiCompatibleService openAi_;
    GoogleTranslateService google_;
    EdgeTranslateService edge_;
    VolcengineService volcengine_;
    AliyunService aliyun_;
};

} // namespace luqri
