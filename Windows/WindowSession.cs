using System.Buffers;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Luqri;

internal enum WindowAction
{
    Settings, Command, Quit, Idle, Shortcuts, ChangeShortcut, RestoreShortcuts,
    Translate, Recognize, ReadUsage, Cancel, Reply
}

internal sealed record WindowMessage(WindowAction Action)
{
    public Guid Id { get; init; }
    public Command Command { get; init; }
    public int X { get; init; }
    public int Y { get; init; }
    public int Sequence { get; init; }
    public CloudProvider Provider { get; init; }
    public bool Ocr { get; init; }
    public bool Cached { get; init; }
    public string? Text { get; init; }
    public string? Source { get; init; }
    public string? Target { get; init; }
    [JsonIgnore] public byte[]? Payload { get; init; }
    public decimal? Used { get; init; }
    public DateTimeOffset? CheckedAt { get; init; }
    public string? Note { get; init; }
    public string? Error { get; init; }
    public Shortcut? Binding { get; init; }
    public Command[]? Unavailable { get; init; }
}

[JsonSerializable(typeof(WindowMessage))]
internal sealed partial class WindowSessionJson : JsonSerializerContext;

internal sealed class WindowSession(Stream input, Stream output) : IDisposable
{
    private const int MaximumFrameLength = 24 * 1024 * 1024;
    private const int MaximumPayloadLength = 10_000_000;
    private const int MaximumPooledEnvelopeLength = 64 * 1024;
    private static readonly WindowSessionJson Json = new(new JsonSerializerOptions
    {
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingDefault,
        Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping
    });
    private readonly SemaphoreSlim writer = new(1, 1);
    private readonly CancellationTokenSource closing = new();
    private readonly ConcurrentDictionary<Guid, TaskCompletionSource<WindowMessage>> replies = new();
    private int disposed;

    public async Task ListenAsync(Action<WindowMessage> receive, Action disconnected)
    {
        try
        {
            var token = closing.Token;
            var header = new byte[2 * sizeof(int)];
            while (true)
            {
                await input.ReadExactlyAsync(header, token).ConfigureAwait(false);
                var length = BinaryPrimitives.ReadInt32LittleEndian(header);
                var payloadLength = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(sizeof(int)));
                if (length is <= 0 or > MaximumFrameLength || payloadLength is < 0 or > MaximumPayloadLength)
                    throw new InvalidDataException("Invalid window message size.");
                var message = await ReadEnvelopeAsync(length, token).ConfigureAwait(false);
                if (payloadLength > 0)
                {
                    var payload = GC.AllocateUninitializedArray<byte>(payloadLength);
                    await input.ReadExactlyAsync(payload, token).ConfigureAwait(false);
                    message = message with { Payload = payload };
                }
                if (message.Action == WindowAction.Reply)
                {
                    if (replies.TryGetValue(message.Id, out var reply)) reply.TrySetResult(message);
                }
                else receive(message);
            }
        }
        catch (Exception error) when (error is IOException or ObjectDisposedException or OperationCanceledException or JsonException) { }
        finally
        {
            Dispose();
            disconnected();
        }
    }

    private async Task<WindowMessage> ReadEnvelopeAsync(int length, CancellationToken token)
    {
        var pooled = length <= MaximumPooledEnvelopeLength;
        var buffer = pooled ? ArrayPool<byte>.Shared.Rent(length) : GC.AllocateUninitializedArray<byte>(length);
        var envelope = buffer.AsMemory(0, length);
        try
        {
            await input.ReadExactlyAsync(envelope, token).ConfigureAwait(false);
            return JsonSerializer.Deserialize(envelope.Span, Json.WindowMessage)
                ?? throw new InvalidDataException("Invalid window message.");
        }
        finally
        {
            if (pooled)
            {
                // Translation text can be private. Clear the bytes before returning them to the pool.
                envelope.Span.Clear();
                ArrayPool<byte>.Shared.Return(buffer);
            }
        }
    }

    private async Task SendAsync(WindowMessage message, CancellationToken requestToken = default)
    {
        var token = closing.Token;
        await writer.WaitAsync(token).ConfigureAwait(false);
        try
        {
            requestToken.ThrowIfCancellationRequested();
            var payload = message.Payload;
            var data = JsonSerializer.SerializeToUtf8Bytes(message, Json.WindowMessage);
            if (data.Length > MaximumFrameLength || payload?.Length > MaximumPayloadLength)
                throw new InvalidOperationException("窗口消息过大。");
            requestToken.ThrowIfCancellationRequested();
            // Send screenshot bytes verbatim after the small JSON envelope.
            var header = new byte[2 * sizeof(int)];
            BinaryPrimitives.WriteInt32LittleEndian(header, data.Length);
            BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(sizeof(int)), payload?.Length ?? 0);
            await output.WriteAsync(header, token).ConfigureAwait(false);
            await output.WriteAsync(data, token).ConfigureAwait(false);
            if (payload is { Length: > 0 }) await output.WriteAsync(payload, token).ConfigureAwait(false);
            await output.FlushAsync(token).ConfigureAwait(false);
        }
        finally { writer.Release(); }
    }

    public async Task TrySendAsync(WindowMessage message)
    {
        try { await SendAsync(message).ConfigureAwait(false); }
        catch (Exception error) when (error is IOException or ObjectDisposedException or OperationCanceledException) { }
    }

    public async Task<WindowMessage> RequestAsync(WindowMessage message, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (Volatile.Read(ref disposed) != 0) throw new IOException("Luqri 后台进程已断开。");
        var id = Guid.NewGuid();
        var reply = new TaskCompletionSource<WindowMessage>(TaskCreationOptions.RunContinuationsAsynchronously);
        replies[id] = reply;
        try
        {
            await Task.CompletedTask.ConfigureAwait(ConfigureAwaitOptions.ForceYielding);
            await SendAsync(message with { Id = id }, token).ConfigureAwait(false);
            var result = await reply.Task.WaitAsync(token).ConfigureAwait(false);
            return result.Error is { } error ? throw new InvalidOperationException(error) : result;
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested)
        {
            _ = TrySendAsync(new(WindowAction.Cancel) { Id = id });
            throw;
        }
        finally { replies.TryRemove(id, out _); }
    }

    public void Dispose()
    {
        if (Interlocked.Exchange(ref disposed, 1) != 0) return;
        closing.Cancel();
        input.Dispose();
        output.Dispose();
        foreach (var reply in replies.Values) reply.TrySetException(new IOException("Luqri 后台进程已断开。"));
        closing.Dispose();
    }
}
