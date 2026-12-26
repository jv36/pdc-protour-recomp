using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace PDCLauncher.Core;

/// <summary>
/// Line-delimited JSON client for the PDC online server (accounts/lobbies/stats).
/// One short-lived TCP connection per request; see server/pdc_server.py for the protocol.
/// </summary>
public sealed class ServerClient(string server, int timeoutMs = 5000)
{
    private const int Pbkdf2Iterations = 120000;

    public string Server { get; } = server;

    private static string DeriveProof(string password, string saltHex)
    {
        var salt = Convert.FromHexString(saltHex);
        var hash = Rfc2898DeriveBytes.Pbkdf2(Encoding.UTF8.GetBytes(password), salt,
            Pbkdf2Iterations, HashAlgorithmName.SHA256, 32);
        return Convert.ToHexString(hash).ToLowerInvariant();
    }

    private static (string Host, int Port) SplitServer(string server)
    {
        var idx = server.LastIndexOf(':');
        if (idx > 0 && int.TryParse(server[(idx + 1)..], out var port))
            return (server[..idx], port);
        return (server, 27020);
    }

    private async Task<JsonElement> RequestAsync(object payload, CancellationToken ct = default)
    {
        var (host, port) = SplitServer(Server);
        using var client = new TcpClient();
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
        timeout.CancelAfter(timeoutMs);
        try
        {
            await client.ConnectAsync(host, port, timeout.Token).ConfigureAwait(false);
        }
        catch (Exception)
        {
            throw new ServerException("Server unreachable");
        }

        await using var stream = client.GetStream();
        var line = JsonSerializer.Serialize(payload) + "\n";
        await stream.WriteAsync(Encoding.UTF8.GetBytes(line), timeout.Token).ConfigureAwait(false);

        using var reader = new StreamReader(stream, Encoding.UTF8);
        var responseLine = await reader.ReadLineAsync(timeout.Token).ConfigureAwait(false);
        if (string.IsNullOrWhiteSpace(responseLine))
            throw new ServerException("Empty response");

        using var doc = JsonDocument.Parse(responseLine);
        var root = doc.RootElement.Clone();
        if (!root.TryGetProperty("ok", out var ok) || !ok.GetBoolean())
        {
            var err = root.TryGetProperty("error", out var e) ? e.GetString() : "unknown_error";
            throw new ServerException(DescribeError(err));
        }
        return root;
    }

    private static string DescribeError(string? err) => err switch
    {
        "name_taken" => "That name is already taken.",
        "bad_credentials" => "Wrong username or password.",
        "no_such_user" => "No account with that name.",
        "bad_username" => "Name must be 3-15 characters: letters, digits or _",
        "bad_token" => "Session expired, please sign in again.",
        "relay_full" => "Server has no free relay slots right now.",
        _ => err ?? "Server error",
    };

    private static AccountInfo AccountFrom(JsonElement root) => new(
        root.GetProperty("name").GetString() ?? "",
        root.GetProperty("xuid").GetString() ?? "",
        root.GetProperty("wins").GetInt32(),
        root.GetProperty("losses").GetInt32());

    public async Task<LoginResult> RegisterAsync(string user, string password, CancellationToken ct = default)
    {
        var salt = Convert.ToHexString(RandomNumberGenerator.GetBytes(16)).ToLowerInvariant();
        var proof = DeriveProof(password, salt);
        await RequestAsync(new { cmd = "register", user, salt, proof }, ct).ConfigureAwait(false);
        return await LoginAsync(user, password, ct).ConfigureAwait(false);
    }

    public async Task<LoginResult> LoginAsync(string user, string password, CancellationToken ct = default)
    {
        var saltResp = await RequestAsync(new { cmd = "auth_salt", user }, ct).ConfigureAwait(false);
        var proof = DeriveProof(password, saltResp.GetProperty("salt").GetString()!);
        var resp = await RequestAsync(new { cmd = "login", user, proof }, ct).ConfigureAwait(false);
        return new LoginResult(resp.GetProperty("token").GetString()!, AccountFrom(resp));
    }

    public async Task<LoginResult> TokenLoginAsync(string token, CancellationToken ct = default)
    {
        var resp = await RequestAsync(new { cmd = "token_login", token }, ct).ConfigureAwait(false);
        return new LoginResult(token, AccountFrom(resp));
    }

    public async Task<AccountInfo> RefreshAccountAsync(string token, CancellationToken ct = default)
    {
        var resp = await RequestAsync(new { cmd = "token_login", token }, ct).ConfigureAwait(false);
        return AccountFrom(resp);
    }
}
