namespace PDCLauncher.Core;

public sealed record AccountInfo(string Name, string Xuid, int Wins, int Losses)
{
    public string Record => $"{Wins}W - {Losses}L";
}

public sealed record LoginResult(string Token, AccountInfo Account);

public sealed class ServerException(string message) : Exception(message);
