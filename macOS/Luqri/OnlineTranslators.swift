import Foundation

// MARK: - OpenAI-Compatible & Bilibili Translation

enum OpenAICompatibleTranslator {
    static func resolveCompletionsURL(rawBaseURL: String, serviceName: String) throws -> URL {
        var trimmed = rawBaseURL.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            throw CloudFailure("请在设置中填写 \(serviceName) 的接口地址（Base URL）。")
        }

        let verbatim = trimmed.hasSuffix("#")
        if verbatim {
            trimmed.removeLast()
            trimmed = trimmed.trimmingCharacters(in: .whitespacesAndNewlines)
        }

        let lower = trimmed.lowercased()
        guard lower.hasPrefix("http://") || lower.hasPrefix("https://") else {
            throw CloudFailure("\(serviceName) 接口地址需以 http:// 或 https:// 开头。")
        }

        guard var components = URLComponents(string: trimmed),
              let host = components.host, !host.isEmpty else {
            throw CloudFailure("请在设置中填写有效的 \(serviceName) 接口地址。")
        }

        if verbatim {
            guard let url = URL(string: trimmed) else {
                throw CloudFailure("请在设置中填写有效的 \(serviceName) 接口地址。")
            }
            return url
        }

        var path = components.percentEncodedPath
        while path.hasSuffix("/") { path.removeLast() }
        if path.lowercased().hasSuffix("/chat/completions") {
            components.percentEncodedPath = path
        } else if path.isEmpty {
            components.percentEncodedPath = "/v1/chat/completions"
        } else {
            components.percentEncodedPath = path + "/chat/completions"
        }

        guard let resolved = components.url else {
            throw CloudFailure("请在设置中填写有效的 \(serviceName) 接口地址。")
        }
        return resolved
    }

    static func stripThinkingBlock(_ text: String) -> String {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard trimmed.lowercased().hasPrefix("<think>") else { return text }
        guard let closeRange = trimmed.range(of: "</think>", options: [.caseInsensitive]) else {
            return text
        }
        return trimmed[closeRange.upperBound...].trimmingCharacters(in: .whitespacesAndNewlines)
    }

    static func translate(_ job: TranslationJob) async throws -> String {
        let supplier = job.supplier
        let serviceName = supplier.displayTitle
        let endpoint: URL
        let model: String
        let allowKeyless: Bool
        let userAgent: String
        let apiKey: String?
        let isBilibili = supplier.kind == .bilibili

        if isBilibili {
            endpoint = try resolveCompletionsURL(rawBaseURL: SupplierConfig.bilibiliBaseURL, serviceName: serviceName)
            model = SupplierConfig.bilibiliModel
            allowKeyless = true
            userAgent = SupplierConfig.bilibiliUserAgent
            apiKey = nil
        } else {
            endpoint = try resolveCompletionsURL(rawBaseURL: supplier.baseURL, serviceName: serviceName)
            model = supplier.model.trimmingCharacters(in: .whitespacesAndNewlines)
            allowKeyless = supplier.allowKeyless
            userAgent = supplier.userAgent.trimmingCharacters(in: .whitespacesAndNewlines)
            apiKey = try SupplierAPIKey.load(for: supplier.id)
        }

        guard !model.isEmpty else {
            throw CloudFailure("请在设置中填写 \(serviceName) 的模型名称。")
        }
        let key = apiKey?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if key.isEmpty && !allowKeyless {
            throw CloudFailure("请在设置中填写 \(serviceName) 的 API Key，或开启「允许免 Key 请求」。")
        }
        guard !key.contains("\r") && !key.contains("\n") else {
            throw CloudFailure("API Key 不能包含换行符。")
        }
        guard !userAgent.contains("\r") && !userAgent.contains("\n") else {
            throw CloudFailure("自定义 User-Agent 不能包含换行符。")
        }
        if let source = job.source, source == job.target {
            return job.text
        }

        let hostLower = endpoint.host?.lowercased() ?? ""
        let isIndexTranslate = isBilibili || hostLower == "index-translate.bilibili.com"
        let disableThinking = isIndexTranslate

        var result = ""
        for chunk in CloudText.chunks(of: job.text, limit: 3_000) {
            try Task.checkCancellation()
            guard let range = CloudText.trimmedRange(in: chunk) else {
                result += chunk
                continue
            }
            let content = String(chunk[range])
            let translated = try await sendCompletion(
                endpoint: endpoint,
                model: model,
                content: content,
                source: job.source,
                target: job.target,
                serviceName: serviceName,
                apiKey: key,
                userAgent: userAgent,
                isIndexTranslate: isIndexTranslate,
                disableThinking: disableThinking
            )
            result.append(contentsOf: chunk[..<range.lowerBound])
            result += translated
            result.append(contentsOf: chunk[range.upperBound...])
        }
        return result
    }

    private static func isReasoningModel(_ modelName: String) -> Bool {
        var lower = modelName.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        if let slash = lower.lastIndex(of: "/") {
            lower = String(lower[lower.index(after: slash)...])
        }
        func hasPrefix(_ prefix: String) -> Bool {
            guard lower.hasPrefix(prefix) else { return false }
            if lower.count == prefix.count { return true }
            let next = lower[lower.index(lower.startIndex, offsetBy: prefix.count)]
            return next == "-" || next == "_"
        }
        return hasPrefix("o1") || hasPrefix("o3") || hasPrefix("o4") || hasPrefix("gpt-5")
    }

    private static func sendCompletion(
        endpoint: URL,
        model: String,
        content: String,
        source: Language?,
        target: Language,
        serviceName: String,
        apiKey: String,
        userAgent: String,
        isIndexTranslate: Bool,
        disableThinking: Bool
    ) async throws -> String {
        let messages: [[String: String]]
        if isIndexTranslate {
            let prompt: String
            if let source {
                prompt = "请将以下\(source.title)文本翻译为 \(target.title) ，直接输出翻译结果，不要进行任何解释：\n\(content)"
            } else {
                prompt = "请将以下文本翻译为 \(target.title) ，直接输出翻译结果，不要进行任何解释：\n\(content)"
            }
            messages = [["role": "user", "content": prompt]]
        } else {
            let systemPrompt: String
            if let source {
                systemPrompt = "You are a professional translation engine. Translate the user's input text from \(source.title) (\(source.rawValue)) into \(target.title) (\(target.rawValue)). Preserve the original paragraph breaks, tone, and formatting. Output ONLY the translated text without any explanation, notes, or extra quotes."
            } else {
                systemPrompt = "You are a professional translation engine. Translate the user's input text into \(target.title) (\(target.rawValue)). Preserve the original paragraph breaks, tone, and formatting. Output ONLY the translated text without any explanation, notes, or extra quotes."
            }
            messages = [
                ["role": "system", "content": systemPrompt],
                ["role": "user", "content": content]
            ]
        }

        var body: [String: Any] = [
            "model": model,
            "messages": messages
        ]
        if !isReasoningModel(model) {
            body["temperature"] = 0.0
        }
        if disableThinking {
            body["chat_template_kwargs"] = ["enable_thinking": false]
        }

        var request = URLRequest(url: endpoint)
        request.httpMethod = "POST"
        request.timeoutInterval = 45
        request.setValue("application/json; charset=utf-8", forHTTPHeaderField: "Content-Type")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        if !apiKey.isEmpty {
            request.setValue("Bearer \(apiKey)", forHTTPHeaderField: "Authorization")
        }
        if !userAgent.isEmpty {
            request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
        }
        request.httpBody = try JSONSerialization.data(withJSONObject: body)

        let (data, status) = try await CloudHTTP.send(request)
        guard (200..<300).contains(status) else {
            if let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                var detail = ""
                if let errObj = obj["error"] as? [String: Any] {
                    detail = (errObj["message"] as? String) ?? (errObj["code"] as? String) ?? ""
                } else if let errStr = obj["error"] as? String {
                    detail = errStr
                } else {
                    detail = (obj["detail"] as? String) ?? (obj["message"] as? String) ?? ""
                }
                detail = detail.trimmingCharacters(in: .whitespacesAndNewlines)
                if !detail.isEmpty {
                    throw CloudFailure("\(serviceName) 返回 HTTP \(status) · \(detail)")
                }
            }
            throw CloudFailure("\(serviceName) 请求失败（HTTP \(status)）。")
        }

        guard let doc = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let choices = doc["choices"] as? [[String: Any]],
              let first = choices.first else {
            throw CloudFailure("\(serviceName) 未返回译文。")
        }

        var rawText = ""
        if let message = first["message"] as? [String: Any] {
            if let text = message["content"] as? String {
                rawText = text
            } else if let parts = message["content"] as? [Any] {
                for part in parts {
                    if let str = part as? String {
                        rawText += str
                    } else if let dict = part as? [String: Any], let str = dict["text"] as? String {
                        rawText += str
                    }
                }
            }
        }
        if rawText.isEmpty, let text = first["text"] as? String {
            rawText = text
        }

        let cleaned = stripThinkingBlock(rawText).trimmingCharacters(in: .whitespacesAndNewlines)
        guard !cleaned.isEmpty else {
            throw CloudFailure("\(serviceName) 未返回译文。")
        }
        return cleaned
    }
}

// MARK: - Google Translate

enum GoogleTranslator {
    private static let endpoints = [
        "https://translate.googleapis.com/translate_a/t?client=gtx&ie=UTF-8&oe=UTF-8",
        "https://clients5.google.com/translate_a/t?client=dict-chrome-ex&tbb=1&ie=UTF-8&oe=UTF-8"
    ]
    private static let userAgent =
        "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"

    static func translate(_ job: TranslationJob) async throws -> String {
        var sourceCode = job.source.map(languageCode) ?? "auto"
        let targetCode = languageCode(job.target)
        if sourceCode == targetCode { return job.text }

        var result = ""
        for chunk in CloudText.chunks(of: job.text, limit: 4_500) {
            try Task.checkCancellation()
            guard let range = CloudText.trimmedRange(in: chunk) else {
                result += chunk
                continue
            }
            let content = String(chunk[range])
            let (translated, detected) = try await translateChunk(content, sourceCode: sourceCode, targetCode: targetCode)
            result.append(contentsOf: chunk[..<range.lowerBound])
            result += translated
            result.append(contentsOf: chunk[range.upperBound...])
            if sourceCode == "auto", let detected, !detected.isEmpty,
               detected.caseInsensitiveCompare(targetCode) != .orderedSame {
                sourceCode = detected
            }
        }
        return result
    }

    private static func languageCode(_ language: Language) -> String {
        switch language {
        case .simplifiedChinese: "zh-CN"
        case .traditionalChinese: "zh-TW"
        default: language.rawValue
        }
    }

    private static func translateChunk(
        _ chunk: String, sourceCode: String, targetCode: String
    ) async throws -> (String, String?) {
        let queryTail = "&sl=\(CloudText.urlQueryEncode(sourceCode))&tl=\(CloudText.urlQueryEncode(targetCode))"
        let formBody = Data("q=\(CloudText.urlQueryEncode(chunk))".utf8)
        var lastError: any Error = CloudFailure("Google 翻译请求失败。")

        for (index, base) in endpoints.enumerated() {
            try Task.checkCancellation()
            guard let url = URL(string: base + queryTail) else { continue }
            var request = URLRequest(url: url)
            request.httpMethod = "POST"
            request.setValue("application/x-www-form-urlencoded;charset=UTF-8", forHTTPHeaderField: "Content-Type")
            request.setValue("application/json", forHTTPHeaderField: "Accept")
            request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
            request.httpBody = formBody

            do {
                let (data, status) = try await CloudHTTP.send(request)
                guard (200..<300).contains(status) else {
                    let retryable = status == 403 || status == 408 || status == 429 || status >= 500
                    let err = CloudFailure("Google 翻译请求失败（HTTP \(status)）。")
                    lastError = err
                    if retryable, index + 1 < endpoints.count { continue }
                    throw err
                }
                guard let root = try? JSONSerialization.jsonObject(with: data) as? [Any], !root.isEmpty else {
                    throw CloudFailure("Google 翻译未返回译文。")
                }
                var translated = ""
                var detected: String?
                for item in root {
                    if let str = item as? String {
                        translated += str
                    } else if let arr = item as? [Any], let first = arr.first {
                        if let str = first as? String {
                            translated += str
                            if detected == nil, arr.count > 1, let lang = arr[1] as? String {
                                detected = lang
                            }
                        } else if let nested = first as? [Any] {
                            for seg in nested {
                                if let segArr = seg as? [Any], let str = segArr.first as? String {
                                    translated += str
                                }
                            }
                        }
                    }
                }
                guard !translated.isEmpty else {
                    throw CloudFailure("Google 翻译未返回译文。")
                }
                return (translated, detected)
            } catch is CancellationError {
                throw CancellationError()
            } catch let error as CloudFailure {
                throw error
            } catch {
                lastError = error
                if index + 1 < endpoints.count { continue }
                throw CloudFailure("无法连接 Google 翻译，请检查网络后重试。")
            }
        }
        throw lastError
    }
}

// MARK: - Edge Translate

enum EdgeTranslator {
    private static let userAgent =
        "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0"

    private actor TokenCache {
        private var token = ""
        private var expiresAt = Date.distantPast

        func bearerToken(forceRefresh: Bool) async throws -> String {
            let now = Date.now
            if !forceRefresh, !token.isEmpty, now.addingTimeInterval(30) < expiresAt {
                return token
            }
            var request = URLRequest(url: URL(string: "https://edge.microsoft.com/translate/auth")!)
            request.httpMethod = "GET"
            request.setValue(EdgeTranslator.userAgent, forHTTPHeaderField: "User-Agent")
            request.setValue("*/*", forHTTPHeaderField: "Accept")

            let (data, status) = try await CloudHTTP.send(request)
            guard (200..<300).contains(status) else {
                throw CloudFailure("Edge 翻译鉴权失败（HTTP \(status)）。")
            }
            let jwt = String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            guard !jwt.isEmpty else {
                throw CloudFailure("Edge 翻译未能获取有效鉴权令牌。")
            }
            token = jwt
            expiresAt = Self.jwtExpiration(jwt) ?? Date.now.addingTimeInterval(8 * 60)
            return jwt
        }

        private static func jwtExpiration(_ jwt: String) -> Date? {
            let parts = jwt.split(separator: ".", omittingEmptySubsequences: false)
            guard parts.count >= 2 else { return nil }
            var base64 = parts[1].replacingOccurrences(of: "-", with: "+").replacingOccurrences(of: "_", with: "/")
            let rem = base64.count % 4
            if rem != 0 { base64 += String(repeating: "=", count: 4 - rem) }
            guard let payload = Data(base64Encoded: base64),
                  let obj = try? JSONSerialization.jsonObject(with: payload) as? [String: Any],
                  let exp = (obj["exp"] as? NSNumber)?.doubleValue else { return nil }
            let now = Date.now.timeIntervalSince1970
            let ttl = min(max(exp - now, 60), 15 * 60)
            return Date(timeIntervalSince1970: now + ttl)
        }
    }

    private static let authCache = TokenCache()

    static func translate(_ job: TranslationJob) async throws -> String {
        var sourceCode = job.source?.rawValue ?? ""
        let targetCode = job.target.rawValue
        if !sourceCode.isEmpty, sourceCode == targetCode { return job.text }

        var result = ""
        for chunk in CloudText.chunks(of: job.text, limit: 4_500) {
            try Task.checkCancellation()
            guard let range = CloudText.trimmedRange(in: chunk) else {
                result += chunk
                continue
            }
            let content = String(chunk[range])
            let (translated, detected) = try await translateChunk(content, sourceCode: sourceCode, targetCode: targetCode)
            result.append(contentsOf: chunk[..<range.lowerBound])
            result += translated
            result.append(contentsOf: chunk[range.upperBound...])
            if sourceCode.isEmpty, let detected, !detected.isEmpty,
               detected.caseInsensitiveCompare(targetCode) != .orderedSame {
                sourceCode = detected
            }
        }
        return result
    }

    private static func translateChunk(
        _ chunk: String, sourceCode: String, targetCode: String
    ) async throws -> (String, String?) {
        let urlString = "https://edge.microsoft.com/translate/translatetext?from=\(CloudText.urlQueryEncode(sourceCode))&to=\(CloudText.urlQueryEncode(targetCode))&isEnterpriseClient=false"
        var request = URLRequest(url: URL(string: urlString)!)
        request.httpMethod = "POST"
        request.setValue("application/json; charset=utf-8", forHTTPHeaderField: "Content-Type")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
        request.httpBody = try JSONSerialization.data(withJSONObject: [chunk])

        do {
            let (data, status) = try await CloudHTTP.send(request)
            if !(200..<300).contains(status) {
                if status == 401 || status == 403 || status == 404 || status == 429 || status >= 500 {
                    return try await translateChunkCognitive(chunk, sourceCode: sourceCode, targetCode: targetCode)
                }
                if let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                   let err = obj["error"] as? [String: Any],
                   let msg = err["message"] as? String, !msg.isEmpty {
                    throw CloudFailure("Edge 翻译返回 HTTP \(status) · \(msg)")
                }
                throw CloudFailure("Edge 翻译请求失败（HTTP \(status)）。")
            }
            if let arr = try? JSONDecoder().decode([String].self, from: data),
               let first = arr.first, !first.isEmpty {
                return (first, nil)
            }
            return try await translateChunkCognitive(chunk, sourceCode: sourceCode, targetCode: targetCode)
        } catch is CancellationError {
            throw CancellationError()
        } catch let error as CloudFailure {
            throw error
        } catch {
            return try await translateChunkCognitive(chunk, sourceCode: sourceCode, targetCode: targetCode)
        }
    }

    private static func translateChunkCognitive(
        _ chunk: String, sourceCode: String, targetCode: String
    ) async throws -> (String, String?) {
        var urlString = "https://api-edge.cognitive.microsofttranslator.com/translate?api-version=3.0&to=\(CloudText.urlQueryEncode(targetCode))"
        if !sourceCode.isEmpty {
            urlString += "&from=\(CloudText.urlQueryEncode(sourceCode))"
        }
        let body = try JSONSerialization.data(withJSONObject: [["Text": chunk]])

        for attempt in 0..<2 {
            try Task.checkCancellation()
            let jwt = try await authCache.bearerToken(forceRefresh: attempt > 0)
            var request = URLRequest(url: URL(string: urlString)!)
            request.httpMethod = "POST"
            request.setValue("application/json; charset=utf-8", forHTTPHeaderField: "Content-Type")
            request.setValue("application/json", forHTTPHeaderField: "Accept")
            request.setValue("Bearer \(jwt)", forHTTPHeaderField: "Authorization")
            request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
            request.httpBody = body

            let (data, status) = try await CloudHTTP.send(request)
            if (status == 401 || status == 403) && attempt == 0 { continue }
            guard (200..<300).contains(status) else {
                if let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                   let err = obj["error"] as? [String: Any],
                   let msg = err["message"] as? String, !msg.isEmpty {
                    throw CloudFailure("Edge 翻译返回 HTTP \(status) · \(msg)")
                }
                throw CloudFailure("Edge 翻译请求失败（HTTP \(status)）。")
            }
            guard let root = try? JSONSerialization.jsonObject(with: data) as? [[String: Any]],
                  let first = root.first,
                  let translations = first["translations"] as? [[String: Any]],
                  let text = translations.first?["text"] as? String, !text.isEmpty else {
                throw CloudFailure("Edge 翻译未返回译文。")
            }
            let detected = (first["detectedLanguage"] as? [String: Any])?["language"] as? String
            return (text, detected)
        }
        throw CloudFailure("Edge 翻译鉴权失效，请重试。")
    }
}
