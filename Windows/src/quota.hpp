#pragma once

#include "preferences.hpp"

namespace luqri {

struct UsageSnapshot {
    double used = 0.0;
    std::optional<int64_t> checkedAt;
    std::optional<std::string> note;
};

class MonthlyQuota {
public:
    using QueryFn = std::function<double(const Credentials&, int64_t nowUnix, const CancellationToken&)>;
    using ErrorFormatterFn = std::function<std::string(const std::exception&)>;

    MonthlyQuota(std::string filePrefix, std::string title, double limit, std::string unit,
                 ErrorFormatterFn formatError = {});

    std::optional<UsageSnapshot> Read(const Credentials& credentials, int64_t nowUnix, bool cached,
                                      const QueryFn& query, const CancellationToken& token);

    template <typename SendFn>
    auto Send(const Credentials& credentials, int amount, const QueryFn& query,
              SendFn&& send, const CancellationToken& token) -> decltype(send()) {
        std::lock_guard lock(mutex_);
        while (true) {
            int64_t now = NowUnixSeconds();
            State& st = GetState(credentials, now);
            RequireCapacity(st.used, amount);
            try {
                Refresh(st, credentials, now, query, token);
            } catch (const OperationCancelledError&) {
                if (token.IsCancelled()) throw;
                throw AppError("无法确认" + title_ + "额度，已跳过请求。请求超时，请重试。");
            } catch (const std::exception& e) {
                if (token.IsCancelled()) throw OperationCancelledError();
                std::string detail = formatError_ ? formatError_(e) : std::string(e.what());
                throw AppError("无法确认" + title_ + "额度，已跳过请求。" + detail);
            }
            if (st.month != BillingMonth(NowUnixSeconds())) continue;
            token.ThrowIfCancelled();
            RequireCapacity(st.used, amount);

            double previous = st.used;
            Store(st, previous + amount, std::nullopt);
            try {
                return send();
            } catch (const CloudRejectedError&) {
                Store(st, previous, std::nullopt);
                throw;
            }
        }
    }

private:
    struct State {
        std::filesystem::path path;
        std::string month;
        std::string secretHash;
        double used = 0.0;
        std::optional<int64_t> refreshedAt;
        std::optional<int64_t> checkpoint;
    };

    void RequireCapacity(double used, int amount) const;
    void Refresh(State& state, const Credentials& credentials, int64_t nowUnix,
                 const QueryFn& query, const CancellationToken& token);
    State& GetState(const Credentials& credentials, int64_t nowUnix);
    static void Store(State& state, double used, std::optional<int64_t> checkedAt);

    std::string filePrefix_;
    std::string title_;
    double limit_ = 0.0;
    std::string unit_;
    ErrorFormatterFn formatError_;
    std::mutex mutex_;
    std::unordered_map<std::wstring, State> states_;
};

class VolcengineOcrUsage {
public:
    static constexpr int kLimit = 5000;
    using AuditMap = std::unordered_map<std::string, int64_t>;
    using QueryFn = std::function<AuditMap(const Credentials&, int64_t beginUnix, int64_t endUnix, const CancellationToken&)>;
    using ErrorFormatterFn = std::function<std::string(const std::exception&)>;

    explicit VolcengineOcrUsage(QueryFn query, ErrorFormatterFn formatError = {});

    std::optional<UsageSnapshot> Read(const Credentials& credentials, int64_t nowUnix, bool cached,
                                      const CancellationToken& token);

    std::string Send(const Credentials& credentials,
                     const std::function<std::pair<std::string, std::string>()>& send,
                     const CancellationToken& token);

private:
    struct State {
        std::filesystem::path path;
        std::string secretHash;
        int64_t beginsAt = 0;
        std::optional<int64_t> synchronizedThrough;
        std::optional<int64_t> checkpoint;
        AuditMap calls;
        AuditMap pending;
        std::optional<int64_t> checkedAt;
        std::string auditError;

        [[nodiscard]] int Used() const noexcept {
            return static_cast<int>(calls.size() + pending.size());
        }
        void SaveHistory();
        void SavePending() const;
        void Record(const std::string& id, int64_t timeUnix);
    };

    void Refresh(State& state, const Credentials& credentials, int64_t nowUnix, const CancellationToken& token);
    State& GetState(const Credentials& credentials, int64_t nowUnix);

    QueryFn query_;
    ErrorFormatterFn formatError_;
    std::mutex mutex_;
    std::unique_ptr<State> activeState_;
};

} // namespace luqri
