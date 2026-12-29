using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace PDCLauncher.Core;

/// <summary>
/// Line-delimited JSON client for the PDC online server (accounts/lobbies/stats/tournaments).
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
        "no_open_tournament" => "No open tournament to join. Ask the host to create one first.",
        "no_such_tournament" => "That tournament no longer exists.",
        "tournament_not_open" => "That tournament has already started or finished.",
        "tournament_full" => "That tournament is full (8 players max).",
        "need_two_players" => "At least two players are needed to start.",
        "not_tournament_host" => "Only the tournament host can start it.",
        _ => err ?? "Server error",
    };

    private static int IntOr(JsonElement e, string name, int def = 0) =>
        e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Number
            ? v.GetInt32() : def;

    private static double DoubleOr(JsonElement e, string name, double def = 0) =>
        e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Number
            ? v.GetDouble() : def;

    private static string? StrOr(JsonElement e, string name) =>
        e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String
            ? v.GetString() : null;

    private static AccountInfo AccountFrom(JsonElement root) => new(
        StrOr(root, "name") ?? "",
        StrOr(root, "xuid") ?? "",
        IntOr(root, "wins"),
        IntOr(root, "losses"),
        IntOr(root, "legs_won"),
        IntOr(root, "legs_played"),
        DoubleOr(root, "three_dart_avg"),
        IntOr(root, "lwat"),
        IntOr(root, "tournaments_won"));

    private static TournamentInfo? TournamentFrom(JsonElement root)
    {
        if (!root.TryGetProperty("tournament", out var tour) || tour.ValueKind != JsonValueKind.Object)
            return null;
        var players = new List<string>();
        if (root.TryGetProperty("players", out var pl) && pl.ValueKind == JsonValueKind.Array)
            foreach (var p in pl.EnumerateArray())
                if (p.GetString() is { } s) players.Add(s);
        var matches = new List<TournamentMatchInfo>();
        if (root.TryGetProperty("matches", out var ml) && ml.ValueKind == JsonValueKind.Array)
        {
            foreach (var m in ml.EnumerateArray())
            {
                matches.Add(new TournamentMatchInfo(
                    IntOr(m, "id"), IntOr(m, "round"), IntOr(m, "slot"),
                    StrOr(m, "p1"), StrOr(m, "p2"), StrOr(m, "winner"),
                    m.TryGetProperty("lobby_open", out var lo) && lo.ValueKind == JsonValueKind.True));
            }
        }
        bool championYou = root.TryGetProperty("champion_you", out var cy) &&
                           cy.ValueKind == JsonValueKind.True;
        return new TournamentInfo(
            IntOr(root, "tournament_id"), StrOr(root, "name") ?? "Tournament",
            StrOr(root, "host") ?? "", IntOr(root, "game_mode", 1), IntOr(root, "sets", 1),
            IntOr(root, "legs", 3), StrOr(root, "status") ?? "open", StrOr(root, "champion"),
            players, matches, StrOr(root, "you"), StrOr(root, "role"), StrOr(root, "opponent"),
            championYou);
    }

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
        var proof = DeriveProof(password, StrOr(saltResp, "salt") ?? "");
        var resp = await RequestAsync(new { cmd = "login", user, proof }, ct).ConfigureAwait(false);
        return new LoginResult(StrOr(resp, "token") ?? "", AccountFrom(resp));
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

    public async Task<IReadOnlyList<LeaderboardRow>> LeaderboardAsync(int board = 0, CancellationToken ct = default)
    {
        var resp = await RequestAsync(new { cmd = "leaderboard", board }, ct).ConfigureAwait(false);
        var rows = new List<LeaderboardRow>();
        if (resp.TryGetProperty("rows", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var r in arr.EnumerateArray())
            {
                rows.Add(new LeaderboardRow(
                    StrOr(r, "name") ?? "", IntOr(r, "wins"), IntOr(r, "losses"),
                    IntOr(r, "legs_won"), IntOr(r, "legs_played"), IntOr(r, "lwat"),
                    DoubleOr(r, "three_dart_avg")));
            }
        }
        return rows;
    }

    public async Task<TournamentInfo?> CreateTournamentAsync(string token, int gameMode, int sets, int legs,
        string? name = null, CancellationToken ct = default)
    {
        var resp = await RequestAsync(new
        {
            cmd = "create_tournament", token, game_mode = gameMode, sets, legs,
            name = string.IsNullOrWhiteSpace(name) ? null : name.Trim(),
        }, ct).ConfigureAwait(false);
        return TournamentFrom(resp);
    }

    public async Task<TournamentInfo?> JoinTournamentAsync(string token, int tournamentId = 0,
        CancellationToken ct = default)
    {
        var resp = await RequestAsync(new { cmd = "join_tournament", token, tournament_id = tournamentId },
            ct).ConfigureAwait(false);
        return TournamentFrom(resp);
    }

    public async Task<TournamentInfo?> StartTournamentAsync(string token, int tournamentId = 0,
        CancellationToken ct = default)
    {
        var resp = await RequestAsync(new { cmd = "start_tournament", token, tournament_id = tournamentId },
            ct).ConfigureAwait(false);
        return TournamentFrom(resp);
    }

    public async Task<TournamentInfo?> TournamentStatusAsync(string token, int tournamentId = 0,
        CancellationToken ct = default)
    {
        var resp = await RequestAsync(new { cmd = "tournament_status", token, tournament_id = tournamentId },
            ct).ConfigureAwait(false);
        return TournamentFrom(resp);
    }
}
