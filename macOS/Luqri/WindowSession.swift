import Foundation

enum WindowOperation: Codable, Sendable {
    case translate(text: String, supplier: SupplierConfig, source: Language?, target: Language)
    case recognize(UUID, source: Language?)
    case recognizeLines(provider: OCRProvider, imagePNG: Data, source: Language?)
    case translateImage(account: CloudAccount, jpegData: Data, source: Language?, target: Language)
    case usage(CloudMeter, forceRefresh: Bool)
    case checkCapabilities(CloudAccount)
}

struct WindowResult: Codable, Sendable {
    var text: String? = nil
    var ocrLines: [ImageOCRLine]? = nil
    var imageData: Data? = nil
    var capabilities: ProviderCapabilities? = nil
    var used: Decimal? = nil
    var note: String? = nil
    var error: String? = nil
}

enum WindowMessage: Codable, Sendable {
    case showSettings(UUID, section: String?)
    case showTranslation(UUID, input: String?, screenshot: UUID?)
    case showImageTranslation(UUID, imagePNG: Data, anchorX: Double, anchorY: Double)
    case opened(UUID)
    case requestFocus
    case prepareForCapture
    case finishCapture
    case discardScreenshot(UUID)
    case closing
    case quit
    case shortcutEdit(ShortcutEdit)
    case shortcuts(ShortcutSnapshot)
    case permissions(Set<AppPermission>, loginItem: LoginItemStatus)
    case refreshPermissions
    case requestPermission(AppPermission)
    case credentialsChanged(CloudAccount)
    case ocrChanged(OCRProvider)
    case updateStatus(UpdateStatus)
    case checkForUpdates
    case startUpdateDownload
    case cancelUpdateDownload
    case reopenUpdateInstaller
    case autoCheckUpdatesChanged(Bool)
    case request(UUID, WindowOperation)
    case cancel(UUID)
    case result(UUID, WindowResult)
}

// These endpoints are inherited pipes between the two instances of Luqri.
// Text and credentials never go through command-line arguments or a listening socket.
@MainActor
final class WindowChannel {
    private let input: FileHandle
    private let output: FileHandle
    private let writer = DispatchQueue(label: "com.termique.luqri.window-messages")
    private let encoder = JSONEncoder()
    private var receiveTask: Task<Void, Never>?
    private var ended = false

    init(input: FileHandle, output: FileHandle) {
        self.input = input
        self.output = output
    }

    func start(
        receive: @escaping @MainActor (WindowMessage) -> Void,
        disconnect: @escaping @MainActor () -> Void
    ) {
        let stream = AsyncStream<Data>.makeStream()
        input.readabilityHandler = { handle in
            let data = handle.availableData
            if data.isEmpty {
                handle.readabilityHandler = nil
                stream.continuation.finish()
            } else {
                stream.continuation.yield(data)
            }
        }
        // Frame and JSON-decode messages off the MainActor so multi-MB screenshot payloads
        // neither stall UI nor retain oversized Data buffers after draining.
        receiveTask = Task.detached(priority: .userInitiated) {
            let decoder = JSONDecoder()
            var buffered = Data()
            var scanOffset = 0
            var peakBufferBytes = 0
            for await chunk in stream.stream {
                guard !Task.isCancelled else { return }
                buffered.append(chunk)
                if buffered.count > peakBufferBytes { peakBufferBytes = buffered.count }
                while scanOffset < buffered.count {
                    let searchStart = buffered.index(buffered.startIndex, offsetBy: scanOffset)
                    guard let newline = buffered[searchStart...].firstIndex(of: 10) else {
                        scanOffset = buffered.count
                        break
                    }
                    let frame = buffered[..<newline]
                    let decoded: WindowMessage
                    do {
                        decoded = try decoder.decode(WindowMessage.self, from: frame)
                    } catch {
                        await disconnect()
                        return
                    }
                    buffered.removeSubrange(...newline)
                    scanOffset = 0
                    if buffered.isEmpty {
                        if peakBufferBytes > 64 * 1024 {
                            buffered = Data()
                            peakBufferBytes = 0
                        }
                    } else if peakBufferBytes > 256 * 1024 && buffered.count < 16 * 1024 {
                        buffered = Data(buffered)
                        peakBufferBytes = buffered.count
                    }
                    await receive(decoded)
                    guard !Task.isCancelled else { return }
                }
            }
            if !Task.isCancelled { await disconnect() }
        }
    }

    func send(_ message: WindowMessage) {
        guard !ended else { return }
        writer.async { [output, encoder] in
            guard var data = try? encoder.encode(message) else { return }
            data.append(10)
            try? output.write(contentsOf: data)
        }
    }

    func close(afterSending completion: (@MainActor @Sendable () -> Void)? = nil) {
        guard !ended else { return }
        ended = true
        input.readabilityHandler = nil
        receiveTask?.cancel()
        receiveTask = nil
        try? input.close()
        writer.async { [output] in
            try? output.close()
            if let completion { Task { @MainActor in completion() } }
        }
    }
}

@MainActor
final class WindowProcess {
    static let launchArgument = "--window-session"

    let process: Process
    let channel: WindowChannel
    var opening: [(id: UUID, message: WindowMessage)] = []
    var closing = false
    var mayRetryOpening = true

    init(executable: URL) throws {
        let toWindow = Pipe()
        let toCore = Pipe()
        process = Process()
        process.executableURL = executable
        process.arguments = [Self.launchArgument]
        process.standardInput = toWindow
        process.standardOutput = toCore
        channel = WindowChannel(input: toCore.fileHandleForReading, output: toWindow.fileHandleForWriting)
        do {
            try process.run()
        } catch {
            channel.close()
            throw error
        }
        try? toCore.fileHandleForWriting.close()
        try? toWindow.fileHandleForReading.close()
    }
}
