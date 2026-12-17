#include "quota.hpp"
#include "crypto_http.hpp"

namespace luqri {

namespace {

std::string FormatIntWithCommas(int64_t value) {
    std::string s = std::to_string(std::max<int64_t>(0, value));
    std::string out;
    int count = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (count > 0 && count % 3 == 0) out.push_back(',');
        out.push_back(*it);
        ++count;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::optional<int64_t> ParseTimestampField(const JsonValue& v) {
    if (v.IsNumber()) return v.AsInt64();
    if (v.IsString()) return ParseIso8601ToUnix(v.AsString());
    return std::nullopt;
}

} // namespace

// ======================== MonthlyQuota ========================

MonthlyQuota::MonthlyQuota(std::string filePrefix, std::string title, double limit, std::string unit,
                           ErrorFormatterFn formatError)
    : filePrefix_(std::move(filePrefix)),
      title_(std::move(title)),
      limit_(limit),
      unit_(std::move(unit)),
      formatError_(std::move(formatError)) {}

std::optional<UsageSnapshot> MonthlyQuota::Read(const Credentials& credentials, int64_t nowUnix, bool cached,
                                                const QueryFn& query, const CancellationToken& token) {
    std::lock_guard lock(mutex_);
    State& st = GetState(credentials, nowUnix);
    if (!cached) Refresh(st, credentials, nowUnix, query, token);
    if (st.refreshedAt || st.used > 0.0) {
        return UsageSnapshot{st.used, st.refreshedAt, std::nullopt};
    }
    return std::nullopt;
}

void MonthlyQuota::RequireCapacity(double used, int amount) const {
    if (limit_ <= 0.0) return;
    if (used >= limit_) {
        throw AppError(title_ + "已达到本月免费额度（" +
                       FormatIntWithCommas(static_cast<int64_t>(limit_)) + " " + unit_ + "），已跳过请求。");
    }
    if (used + amount > limit_) {
        throw AppError("本次请求超过" + title_ + "本月剩余额度（" +
                       FormatIntWithCommas(static_cast<int64_t>(limit_ - used)) + " " + unit_ + "），已跳过请求。");
    }
}

void MonthlyQuota::Refresh(State& state, const Credentials& credentials, int64_t nowUnix,
                           const QueryFn& query, const CancellationToken& token) {
    if (state.refreshedAt && nowUnix >= *state.refreshedAt && (nowUnix - *state.refreshedAt) < 60) {
        return;
    }
    double observed = query(credentials, nowUnix, token);
    if (observed > state.used || !state.checkpoint || (nowUnix - *state.checkpoint) >= 12 * 3600) {
        Store(state, std::max(state.used, observed), nowUnix);
    }
    state.refreshedAt = nowUnix;
}

MonthlyQuota::State& MonthlyQuota::GetState(const Credentials& credentials, int64_t nowUnix) {
    std::string month = BillingMonth(nowUnix);
    std::string fp = Sha256HexLower(credentials.accessKey);
    std::string skFp = Sha256HexLower(credentials.secretKey);
    std::filesystem::path path = Preferences::QuotaPath(filePrefix_ + "-" + fp + ".usage.json");
    std::wstring key = path.wstring();

    auto it = states_.find(key);
    if (it != states_.end() && it->second.month == month) {
        if (it->second.secretHash != skFp) {
            it->second.secretHash = std::move(skFp);
            it->second.refreshedAt.reset();
        }
        return it->second;
    }

    State st;
    st.path = path;
    st.month = month;
    st.secretHash = std::move(skFp);
    if (auto bytes = TryReadFileBytes(path)) {
        JsonValue saved = JsonValue::Parse(*bytes);
        if (!saved.IsObject()) throw AppError("本地用量记录无法读取。");
        if (saved.Str("Month") == month) {
            st.used = std::max(0.0, saved.Field("Used").AsDouble(0.0));
            st.refreshedAt = ParseTimestampField(saved.Field("CheckedAt"));
            st.checkpoint = st.refreshedAt;
        }
    }
    return states_[key] = std::move(st);
}

void MonthlyQuota::Store(State& state, double used, std::optional<int64_t> checkedAt) {
    if (!checkedAt) checkedAt = state.refreshedAt;
    JsonValue j = JsonValue::Object();
    j.Set("Month", state.month);
    j.Set("Used", used);
    if (checkedAt) j.Set("CheckedAt", FormatIso8601Utc(*checkedAt));
    else j.Set("CheckedAt", nullptr);
    WriteFileAtomically(state.path, j.Dump());
    state.checkpoint = checkedAt;
    state.used = used;
}

// ======================== VolcengineOcrUsage ========================

VolcengineOcrUsage::VolcengineOcrUsage(QueryFn query, ErrorFormatterFn formatError)
    : query_(std::move(query)), formatError_(std::move(formatError)) {}

void VolcengineOcrUsage::State::SaveHistory() {
    JsonValue j = JsonValue::Object();
    j.Set("BeginsAt", FormatIso8601Utc(beginsAt));
    if (synchronizedThrough) j.Set("SynchronizedThrough", FormatIso8601Utc(*synchronizedThrough));
    else j.Set("SynchronizedThrough", nullptr);

    JsonValue callsObj = JsonValue::Object();
    for (const auto& [id, ts] : calls) {
        callsObj.Set(id, FormatIso8601Utc(ts));
    }
    j.Set("Calls", std::move(callsObj));

    WriteFileAtomically(path, j.Dump());
    checkpoint = synchronizedThrough;
}

void VolcengineOcrUsage::State::SavePending() const {
    std::filesystem::path pendingPath = path;
    pendingPath += L".pending";
    if (pending.empty()) {
        std::error_code ec;
        std::filesystem::remove(pendingPath, ec);
        return;
    }
    JsonValue obj = JsonValue::Object();
    for (const auto& [id, ts] : pending) {
        obj.Set(id, FormatIso8601Utc(ts));
    }
    WriteFileAtomically(pendingPath, obj.Dump());
}

void VolcengineOcrUsage::State::Record(const std::string& id, int64_t timeUnix) {
    if (id.empty() || calls.contains(id) || pending.contains(id)) return;
    pending[id] = timeUnix;
    try {
        SavePending();
    } catch (...) {
        pending.erase(id);
        throw;
    }
    if (pending.size() < 64) return;
    for (const auto& [reqId, sentAt] : pending) calls[reqId] = sentAt;
    SaveHistory();
    pending.clear();
    SavePending();
}

std::optional<UsageSnapshot> VolcengineOcrUsage::Read(const Credentials& credentials, int64_t nowUnix,
                                                      bool cached, const CancellationToken& token) {
    std::lock_guard lock(mutex_);
    State& st = GetState(credentials, nowUnix);
    if (!cached) Refresh(st, credentials, nowUnix, token);
    if (!cached && !st.synchronizedThrough && !st.auditError.empty()) {
        throw AppError(st.auditError);
    }
    if (cached && !st.synchronizedThrough && st.Used() == 0) {
        return std::nullopt;
    }
    std::optional<std::string> note;
    if (!st.auditError.empty()) note = st.auditError;
    return UsageSnapshot{static_cast<double>(st.Used()), st.synchronizedThrough, note};
}

std::string VolcengineOcrUsage::Send(const Credentials& credentials,
                                     const std::function<std::pair<std::string, std::string>()>& send,
                                     const CancellationToken& token) {
    std::lock_guard lock(mutex_);
    int64_t now = NowUnixSeconds();
    State& st = GetState(credentials, now);
    if (st.Used() >= kLimit) {
        throw AppError("火山引擎 OCR 累计用量已达到 5000 次，已跳过请求。");
    }
    Refresh(st, credentials, now, token);
    if (st.Used() >= kLimit) {
        throw AppError("火山引擎 OCR 累计用量已达到 5000 次，已跳过请求。");
    }
    token.ThrowIfCancelled();

    int64_t sentAt = NowUnixSeconds();
    auto [reqId, text] = send();
    if (!reqId.empty()) st.Record(reqId, sentAt);
    token.ThrowIfCancelled();
    return text;
}

void VolcengineOcrUsage::Refresh(State& state, const Credentials& credentials, int64_t nowUnix,
                                 const CancellationToken& token) {
    if (state.auditError.empty() && state.checkedAt &&
        nowUnix >= *state.checkedAt && (nowUnix - *state.checkedAt) < 60) {
        return;
    }

    constexpr int64_t kAuditLookback = 90LL * 86400 - 300;
    int64_t begin = state.synchronizedThrough ? (*state.synchronizedThrough - 86400) : state.beginsAt;
    if (begin < state.beginsAt) begin = state.beginsAt;
    if (begin < nowUnix - kAuditLookback) begin = nowUnix - kAuditLookback;

    AuditMap observed;
    try {
        observed = query_(credentials, begin, nowUnix, token);
    } catch (const OperationCancelledError&) {
        if (token.IsCancelled()) throw;
        state.auditError = "请求超时，请重试。";
        state.checkedAt = nowUnix;
        return;
    } catch (const std::exception& e) {
        if (token.IsCancelled()) throw OperationCancelledError();
        state.auditError = formatError_ ? formatError_(e) : std::string(e.what());
        state.checkedAt = nowUnix;
        return;
    }

    token.ThrowIfCancelled();
    bool callsUpdated = false;
    for (const auto& [id, ts] : observed) {
        auto it = state.calls.find(id);
        if (it != state.calls.end() && it->second == ts) continue;
        state.calls[id] = ts;
        callsUpdated = true;
    }

    state.synchronizedThrough = nowUnix;
    if (callsUpdated || !state.checkpoint || (nowUnix - *state.checkpoint) >= 86400) {
        state.SaveHistory();
    }

    bool pendingChanged = false;
    for (const auto& [id, _] : observed) {
        if (state.pending.erase(id) > 0) pendingChanged = true;
    }
    if (pendingChanged) state.SavePending();
    state.auditError.clear();
    state.checkedAt = nowUnix;
}

VolcengineOcrUsage::State& VolcengineOcrUsage::GetState(const Credentials& credentials, int64_t nowUnix) {
    std::string fp = Sha256HexLower(credentials.accessKey);
    std::string skFp = Sha256HexLower(credentials.secretKey);
    std::filesystem::path path = Preferences::QuotaPath("volcengine-ocr-" + fp + ".usage.json");
    if (activeState_ && activeState_->path == path) {
        if (activeState_->secretHash != skFp) {
            activeState_->secretHash = std::move(skFp);
            activeState_->checkedAt.reset();
            activeState_->auditError.clear();
        }
        return *activeState_;
    }

    auto st = std::make_unique<State>();
    st->path = path;
    st->secretHash = std::move(skFp);

    std::filesystem::path pendingPath = path;
    pendingPath += L".pending";
    if (auto pBytes = TryReadFileBytes(pendingPath)) {
        JsonValue pj = JsonValue::Parse(*pBytes);
        if (!pj.IsObject()) throw AppError("本地火山引擎 OCR 待同步记录无法读取。");
        for (const auto& [id, tsVal] : pj.AsObject()) {
            if (auto ts = ParseTimestampField(tsVal)) st->pending[id] = *ts;
        }
    }

    if (auto hBytes = TryReadFileBytes(path)) {
        JsonValue hj = JsonValue::Parse(*hBytes);
        auto begins = ParseTimestampField(hj.Field("BeginsAt"));
        const JsonValue& callsObj = hj.Field("Calls");
        if (!hj.IsObject() || !begins || !callsObj.IsObject()) {
            throw AppError("本地火山引擎 OCR 用量记录无法读取。");
        }
        st->beginsAt = *begins;
        st->synchronizedThrough = ParseTimestampField(hj.Field("SynchronizedThrough"));
        st->checkpoint = st->synchronizedThrough;
        for (const auto& [id, tsVal] : callsObj.AsObject()) {
            if (auto ts = ParseTimestampField(tsVal)) {
                st->calls[id] = *ts;
                st->pending.erase(id);
            }
        }
        activeState_ = std::move(st);
        return *activeState_;
    }

    st->beginsAt = BillingMonthStartUnix(nowUnix);
    st->SaveHistory();
    activeState_ = std::move(st);
    return *activeState_;
}

} // namespace luqri
