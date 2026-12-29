namespace PDCLauncher.Core;

public sealed record AccountInfo(string Name, string Xuid, int Wins, int Losses,
    int LegsWon = 0, int LegsPlayed = 0, double ThreeDartAvg = 0, int Lwat = 0,
    int TournamentsWon = 0)
{
    public string Record => $"{Wins}W - {Losses}L";
    public string FullRecord => $"{Wins}W - {Losses}L  ·  3-dart avg {ThreeDartAvg:0.00}";
}

public sealed record LoginResult(string Token, AccountInfo Account);

public sealed record LeaderboardRow(string Name, int Wins, int Losses, int LegsWon, int LegsPlayed,
    int Lwat, double ThreeDartAvg);

public sealed record TournamentMatchInfo(int Id, int Round, int Slot, string? P1, string? P2,
    string? Winner, bool LobbyOpen);

public sealed record TournamentInfo(int Id, string Name, string Host, int GameMode, int Sets, int Legs,
    string Status, string? Champion, IReadOnlyList<string> Players,
    IReadOnlyList<TournamentMatchInfo> Matches, string? You, string? Role, string? Opponent,
    bool ChampionYou);

public sealed class ServerException(string message) : Exception(message);
