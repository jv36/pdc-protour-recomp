using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Microsoft.Win32;
using PDCLauncher.Core;

namespace PDCLauncher;

public partial class MainWindow : Window
{
    private LauncherSettings _settings = new();
    private string _token = "";
    private AccountInfo? _account;
    private string? _gameExe;
    private string? _gameDataPath;
    private bool _editingGameFiles;
    private bool _settingsTab;
    private bool _modsTab;
    private bool _loadingSettings;
    private string? _modsRoot;
    private TournamentInfo? _tournament;

    private static readonly ComboOption[] OnlineModeOptions =
    {
        new("Standard 1v1", "standard"),
        new("Party game", "party"),
        new("Online tournament (Play It Your Way)", "tournament"),
    };

    private static readonly (int Id, string Name)[] AllGames =
    {
        (1, "Standard 301"), (2, "Standard 501"), (3, "Standard 701"),
        (4, "301 - Double In"), (5, "501 - Double In"), (6, "701 - Double In"),
        (7, "Around The Clock"), (8, "Around The Clock - Doubles 'n' Trebles"),
        (9, "Black 'n' White"), (10, "Cricket US"), (11, "Cricket UK"),
        (12, "Fives"), (13, "Half It"), (14, "Killer"), (15, "Knockout"),
        (16, "Odd Man In"), (17, "Shanghai"), (18, "Twenty One"),
    };

    private static string GameName(int id) =>
        AllGames.FirstOrDefault(g => g.Id == id).Name ?? $"Game {id}";

    private sealed record ComboOption(string Label, string Value)
    {
        public override string ToString() => Label;
    }

    private static readonly string[] StandardResolutions =
        { "1280x720", "1600x900", "1920x1080", "2560x1440", "3840x2160" };

    [DllImport("user32.dll")]
    private static extern int GetSystemMetrics(int index);

    private static string DesktopResolution()
    {
        // SM_CXSCREEN / SM_CYSCREEN give the primary display's pixel size.
        var w = GetSystemMetrics(0);
        var h = GetSystemMetrics(1);
        return w >= 640 && h >= 480 ? $"{w}x{h}" : "1920x1080";
    }

    private static string FormatResolution(string value)
    {
        var parts = value.Split('x');
        return parts.Length == 2 ? $"{parts[0]} × {parts[1]}" : value;
    }

    public MainWindow()
    {
        InitializeComponent();
        Loaded += async (_, _) => await InitializeAsync();
    }

    private void SetBusy(bool busy)
    {
        LoginButton.IsEnabled = RegisterButton.IsEnabled = !busy;
        PlayButton.IsEnabled = PlayOfflineButton.IsEnabled = RefreshButton.IsEnabled = LogoutButton.IsEnabled = !busy;
        ServerBox.IsEnabled = UserBox.IsEnabled = PassBox.IsEnabled = !busy;
        ChooseIsoButton.IsEnabled = ChooseFolderButton.IsEnabled = SetupBackButton.IsEnabled = !busy;
        PlayTab.IsEnabled = SettingsTab.IsEnabled = ModsTab.IsEnabled = !busy;
        SettingsPanel.IsEnabled = ModsPanel.IsEnabled = !busy;
        OnlineModeBox.IsEnabled = GameChoiceBox.IsEnabled = !busy;
        TournamentSetsBox.IsEnabled = TournamentLegsBox.IsEnabled = !busy;
        CreateTournamentButton.IsEnabled = JoinTournamentButton.IsEnabled = StartTournamentButton.IsEnabled = !busy;
    }

    private void SetStatus(string text)
    {
        StatusText.Text = text;
        StatusText.Visibility = string.IsNullOrWhiteSpace(text) ? Visibility.Collapsed : Visibility.Visible;
    }

    private void RefreshGameState()
    {
        var (exe, data) = GameInstaller.Resolve(_settings);
        _gameExe = exe;
        _gameDataPath = data;
    }

    private async Task InitializeAsync()
    {
        _settings = LauncherSettings.Load();
        ServerBox.Text = _settings.Server;
        UserBox.Text = _settings.LastUser;
        RefreshGameState();
        LoadSettingsControls();

        if (!string.IsNullOrEmpty(_settings.Token))
        {
            SetBusy(true);
            try
            {
                var client = new ServerClient(_settings.Server);
                var res = await client.TokenLoginAsync(_settings.Token);
                _token = res.Token;
                _account = res.Account;
            }
            catch
            {
                _settings.Token = "";
                _settings.Save();
            }
            finally
            {
                SetBusy(false);
            }
        }
        ApplyView();
        if (_gameDataPath == null) return;
        if (_account == null) PassBox.Focus();
    }

    private void ApplyView(string status = "")
    {
        SetupPanel.Visibility = LoginPanel.Visibility = AccountPanel.Visibility = SettingsPanel.Visibility = ModsPanel.Visibility = Visibility.Collapsed;
        if (_modsTab)
        {
            ModsPanel.Visibility = Visibility.Visible;
            ServerRow.Visibility = Visibility.Collapsed;
            GameFilesButton.Visibility = Visibility.Collapsed;
            RefreshMods();
            SetStatus(status);
            return;
        }
        if (_settingsTab)
        {
            SettingsPanel.Visibility = Visibility.Visible;
            ServerRow.Visibility = Visibility.Collapsed;
            GameFilesButton.Visibility = _gameDataPath != null ? Visibility.Visible : Visibility.Collapsed;
            if (_gameDataPath != null)
                GameFilesButton.Content = _account != null ? "Install location…" : "Game files…";
            SetStatus(status);
            return;
        }
        ServerRow.Visibility = Visibility.Visible;
        if (_gameDataPath == null || _editingGameFiles)
        {
            SetupPanel.Visibility = Visibility.Visible;
            SetupBackButton.Visibility = _gameDataPath != null ? Visibility.Visible : Visibility.Collapsed;
            GameFilesButton.Visibility = Visibility.Collapsed;
            SetStatus(status);
            return;
        }
        GameFilesButton.Visibility = Visibility.Visible;
        if (_account != null)
        {
            NameText.Text = _account.Name;
            RecordText.Text = _account.FullRecord;
            AccountPanel.Visibility = Visibility.Visible;
            GameFilesButton.Content = "Install location…";
        }
        else
        {
            LoginPanel.Visibility = Visibility.Visible;
            GameFilesButton.Content = "Game files…";
        }
        SetStatus(status);
    }

    private static int ResolutionWidth(string value)
    {
        var parts = value.Split('x');
        return parts.Length == 2 && int.TryParse(parts[0], out var w) ? w : 0;
    }

    private void SelectOption(ComboBox box, string value)
    {
        if (box.ItemsSource is not IEnumerable<ComboOption> items) return;
        box.SelectedItem = items.FirstOrDefault(o => o.Value == value) ?? items.FirstOrDefault();
    }

    private void LoadSettingsControls()
    {
        _loadingSettings = true;
        var desktop = DesktopResolution();
        var resolutions = new List<string>(StandardResolutions);
        if (!resolutions.Contains(desktop)) resolutions.Add(desktop);
        resolutions.Sort((a, b) => ResolutionWidth(a).CompareTo(ResolutionWidth(b)));
        ResolutionBox.ItemsSource = resolutions
            .Select(r => new ComboOption(FormatResolution(r) + (r == desktop ? " (Desktop)" : ""), r))
            .ToList();
        DisplayModeBox.ItemsSource = new[]
        {
            new ComboOption("Borderless fullscreen", "Borderless"),
            new ComboOption("Exclusive fullscreen", "Exclusive"),
            new ComboOption("Windowed", "Windowed"),
        };
        QualityBox.ItemsSource = new[]
        {
            new ComboOption("Performance", "Performance"),
            new ComboOption("Balanced", "Balanced"),
            new ComboOption("High (2× + FXAA)", "High"),
            new ComboOption("Ultra (2× + FXAA Extreme)", "Ultra"),
        };
        if (string.IsNullOrWhiteSpace(_settings.Resolution)) _settings.Resolution = desktop;
        SelectOption(DisplayModeBox, _settings.DisplayMode);
        SelectOption(ResolutionBox, _settings.Resolution);
        SelectOption(QualityBox, _settings.RenderQuality);
        VSyncCheck.IsChecked = _settings.VSync;
        SkipIntroCheck.IsChecked = _settings.SkipIntro;
        OnlineModeBox.ItemsSource = OnlineModeOptions;
        OnlineModeBox.SelectedItem = OnlineModeOptions[0];
        var setsOptions = new List<ComboOption>
        {
            new("1", "1"), new("3", "3"), new("5", "5"),
        };
        var legsOptions = new List<ComboOption>
        {
            new("1", "1"), new("3", "3"), new("5", "5"),
        };
        TournamentSetsBox.ItemsSource = setsOptions;
        TournamentSetsBox.SelectedItem = setsOptions[0];
        TournamentLegsBox.ItemsSource = legsOptions;
        TournamentLegsBox.SelectedItem = legsOptions[1];
        _settings.DisplayMode = (DisplayModeBox.SelectedItem as ComboOption)?.Value ?? "Borderless";
        _settings.Resolution = (ResolutionBox.SelectedItem as ComboOption)?.Value ?? desktop;
        _settings.RenderQuality = (QualityBox.SelectedItem as ComboOption)?.Value ?? "Balanced";
        _loadingSettings = false;
    }

    private void SaveSettingsFromControls()
    {
        if (_loadingSettings) return;
        _settings.DisplayMode = (DisplayModeBox.SelectedItem as ComboOption)?.Value ?? "Borderless";
        _settings.Resolution = (ResolutionBox.SelectedItem as ComboOption)?.Value ?? DesktopResolution();
        _settings.RenderQuality = (QualityBox.SelectedItem as ComboOption)?.Value ?? "Balanced";
        _settings.VSync = VSyncCheck.IsChecked == true;
        _settings.SkipIntro = SkipIntroCheck.IsChecked == true;
        _settings.Save();
    }

    private void SettingCombo_SelectionChanged(object sender, SelectionChangedEventArgs e) => SaveSettingsFromControls();

    private void SettingCheck_Click(object sender, RoutedEventArgs e) => SaveSettingsFromControls();

    private void PlayTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _settingsTab = false;
        _modsTab = false;
        Height = 700;
        ApplyView();
    }

    private void SettingsTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _settingsTab = true;
        _modsTab = false;
        Height = 485;
        ApplyView();
    }

    private void ModsTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _settingsTab = false;
        _modsTab = true;
        Height = 540;
        ApplyView();
    }

    private void RefreshMods(string? selectName = null)
    {
        if (ModsList == null) return;
        _modsRoot = ModManager.ResolveModsRoot(_settings, _gameDataPath);
        ModsPathText.Text = string.IsNullOrWhiteSpace(_modsRoot) ? "Game files are not configured yet." : _modsRoot;
        if (string.IsNullOrWhiteSpace(_modsRoot))
        {
            ModsList.ItemsSource = null;
            ModsEmptyText.Visibility = Visibility.Visible;
            ModsEmptyText.Text = "Install or select the game files first, then come back to manage mods.";
            UpdateModButtons();
            return;
        }
        var mods = ModManager.List(_modsRoot);
        var selected = selectName ?? (ModsList.SelectedItem as ModEntry)?.Name;
        ModsList.ItemsSource = mods;
        ModsEmptyText.Text = "No mods installed yet. Use Install mod (.zip) or copy a mod folder here.";
        ModsEmptyText.Visibility = mods.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        if (!string.IsNullOrWhiteSpace(selected))
            ModsList.SelectedItem = mods.FirstOrDefault(m =>
                string.Equals(m.Name, selected, StringComparison.OrdinalIgnoreCase));
        UpdateModButtons();
    }

    private void UpdateModButtons()
    {
        var selected = ModsList.SelectedItem as ModEntry;
        ModUpButton.IsEnabled = selected != null && selected.Enabled;
        ModDownButton.IsEnabled = selected != null && selected.Enabled;
        RemoveModButton.IsEnabled = selected != null;
    }

    private void ModsList_SelectionChanged(object sender, SelectionChangedEventArgs e) => UpdateModButtons();

    private void ModEnabled_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not CheckBox { DataContext: ModEntry mod } check) return;
        if (string.IsNullOrWhiteSpace(_modsRoot)) return;
        var enable = check.IsChecked == true;
        try
        {
            ModManager.SetEnabled(_modsRoot, mod.Name, enable);
            RefreshMods(mod.Name);
            SetStatus($"{(enable ? "Enabled" : "Disabled")} mod '{mod.Name}'.");
        }
        catch (Exception ex)
        {
            RefreshMods(mod.Name);
            SetStatus("Mod update failed: " + ex.Message);
        }
    }

    private void InstallModButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_modsRoot)) RefreshMods();
        if (string.IsNullOrWhiteSpace(_modsRoot)) return;
        var dlg = new OpenFileDialog
        {
            Title = "Install mod archive",
            Filter = "Mod archives (*.zip)|*.zip|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        try
        {
            var name = ModManager.InstallZip(_modsRoot, dlg.FileName);
            RefreshMods(name);
            SetStatus($"Installed mod '{name}'.");
        }
        catch (Exception ex)
        {
            SetStatus("Install failed: " + ex.Message);
        }
    }

    private void OpenModsFolderButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_modsRoot)) RefreshMods();
        if (string.IsNullOrWhiteSpace(_modsRoot)) return;
        try
        {
            Directory.CreateDirectory(_modsRoot);
            Process.Start(new ProcessStartInfo("explorer.exe", $"\"{_modsRoot}\"") { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            SetStatus("Could not open mods folder: " + ex.Message);
        }
    }

    private void ModUpButton_Click(object sender, RoutedEventArgs e) => MoveSelectedMod(-1);

    private void ModDownButton_Click(object sender, RoutedEventArgs e) => MoveSelectedMod(1);

    private void MoveSelectedMod(int delta)
    {
        if (ModsList.SelectedItem is not ModEntry selected || string.IsNullOrWhiteSpace(_modsRoot)) return;
        if (!selected.Enabled)
        {
            SetStatus("Enable the mod before changing its priority.");
            return;
        }
        if (ModManager.Move(_modsRoot, selected.Name, delta))
        {
            RefreshMods(selected.Name);
            SetStatus($"Moved mod '{selected.Name}' {(delta < 0 ? "up" : "down")}.");
        }
        else
        {
            SetStatus(delta < 0 ? "Already at highest priority." : "Already at lowest active priority.");
        }
    }

    private void RemoveModButton_Click(object sender, RoutedEventArgs e)
    {
        if (ModsList.SelectedItem is not ModEntry selected || string.IsNullOrWhiteSpace(_modsRoot)) return;
        var confirm = MessageBox.Show(this,
            $"Remove mod '{selected.Name}' and delete its folder from the mods directory?",
            "Remove mod", MessageBoxButton.YesNo, MessageBoxImage.Warning);
        if (confirm != MessageBoxResult.Yes) return;
        try
        {
            ModManager.Remove(_modsRoot, selected.Name);
            RefreshMods();
            SetStatus($"Removed mod '{selected.Name}'.");
        }
        catch (Exception ex)
        {
            SetStatus("Remove failed: " + ex.Message);
        }
    }

    private ServerClient CurrentClient() => new(ServerBox.Text.Trim());

    private void ShowAccount(string token, AccountInfo account)
    {
        _token = token;
        _account = account;
        _settings.Server = ServerBox.Text.Trim();
        _settings.LastUser = account.Name;
        _settings.Token = token;
        _settings.Save();
        _editingGameFiles = false;
        _tournament = null;
        PassBox.Clear();
        ApplyView();
        if (OnlineModeBox.SelectedItem is ComboOption opt && opt.Value == "tournament")
            _ = RefreshTournamentAsync();
        else
            UpdateTournamentStatus();
    }

    private void ShowLogin(string status)
    {
        _token = "";
        _account = null;
        _tournament = null;
        _settings.Token = "";
        _settings.Save();
        _editingGameFiles = false;
        ApplyView(status);
        UpdateTournamentStatus();
    }

    private async Task PickInstallAndInstallAsync(string source)
    {
        var check = GameData.Validate(source);
        if (!check.Ok)
        {
            SetStatus(check.Message);
            return;
        }
        var initial = Directory.Exists(_settings.InstallDir)
            ? _settings.InstallDir
            : Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        var dlg = new OpenFolderDialog
        {
            Title = "Where do you want to install the game?",
            InitialDirectory = initial,
        };
        if (dlg.ShowDialog(this) != true) return;
        var installDir = Path.GetFullPath(dlg.FolderName);
        if (string.Equals(installDir.TrimEnd('\\'), Path.GetFullPath(AppContext.BaseDirectory).TrimEnd('\\'),
                StringComparison.OrdinalIgnoreCase))
        {
            SetStatus("Please pick a separate folder for the game install.");
            return;
        }

        SetBusy(true);
        var progress = new Progress<string>(msg => SetStatus(msg));
        try
        {
            await Task.Run(() => GameInstaller.InstallAsync(check.Path, installDir, progress));
            _settings.InstallDir = installDir;
            _settings.GameDataDir = "";
            _settings.GameExe = "";
            _settings.Save();
            RefreshGameState();
            _editingGameFiles = false;
            ApplyView($"Game installed to {installDir}");
            if (_account == null) PassBox.Focus();
        }
        catch (Exception ex)
        {
            SetStatus("Install failed: " + ex.Message);
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async Task AuthAsync(bool register)
    {
        var user = UserBox.Text.Trim();
        var pass = PassBox.Password;
        if (user.Length < 3 || pass.Length < 1)
        {
            SetStatus("Enter a username and password.");
            return;
        }
        SetBusy(true);
        SetStatus(register ? "Creating account..." : "Signing in...");
        try
        {
            var client = CurrentClient();
            var res = register
                ? await client.RegisterAsync(user, pass)
                : await client.LoginAsync(user, pass);
            ShowAccount(res.Token, res.Account);
        }
        catch (ServerException ex)
        {
            SetStatus(ex.Message);
        }
        catch (Exception ex)
        {
            SetStatus("Error: " + ex.Message);
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async void ChooseIsoButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Select your PDC World Championship Darts: Pro Tour Xbox 360 image",
            // Content is validated (GDFX magic + default.xex), so trimmed/optimized .xiso images work too.
            Filter = "Xbox 360 disc image (*.iso;*.xiso;*.img)|*.iso;*.xiso;*.img|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) == true) await PickInstallAndInstallAsync(dlg.FileName);
    }

    private async void ChooseFolderButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog
        {
            Title = "Select the extracted game folder (contains default.xex)",
        };
        if (dlg.ShowDialog(this) == true) await PickInstallAndInstallAsync(dlg.FolderName);
    }

    private void SetupBackButton_Click(object sender, RoutedEventArgs e)
    {
        _editingGameFiles = false;
        ApplyView();
    }

    private void GameFilesButton_Click(object sender, RoutedEventArgs e)
    {
        _editingGameFiles = true;
        if (_settingsTab)
        {
            _settingsTab = false;
            PlayTab.IsChecked = true;
        }
        ApplyView();
    }

    private void Window_MouseLeftButtonDown(object sender, MouseButtonEventArgs e) => DragMove();

    private void CloseButton_Click(object sender, RoutedEventArgs e) => Close();

    private async void LoginButton_Click(object sender, RoutedEventArgs e) => await AuthAsync(false);

    private async void RegisterButton_Click(object sender, RoutedEventArgs e) => await AuthAsync(true);

    private async void PassBox_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter) await AuthAsync(false);
    }

    private async void RefreshButton_Click(object sender, RoutedEventArgs e)
    {
        if (_account == null) return;
        SetBusy(true);
        try
        {
            var acc = await CurrentClient().RefreshAccountAsync(_token);
            _account = acc;
            ApplyView();
            if (OnlineModeBox.SelectedItem is ComboOption opt && opt.Value == "tournament")
                await RefreshTournamentAsync();
        }
        catch (ServerException ex)
        {
            SetStatus(ex.Message);
        }
        finally
        {
            SetBusy(false);
        }
    }

    private void LogoutButton_Click(object sender, RoutedEventArgs e) => ShowLogin("");

    private void OnlineMode_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded) return;
        if (OnlineModeBox.SelectedItem is not ComboOption opt) return;
        var isParty = opt.Value == "party";
        var isTournament = opt.Value == "tournament";
        GameChoiceRow.Visibility = isParty || isTournament ? Visibility.Visible : Visibility.Collapsed;
        TournamentPanel.Visibility = isTournament ? Visibility.Visible : Visibility.Collapsed;
        if (isParty || isTournament)
        {
            var current = (GameChoiceBox.SelectedItem as ComboOption)?.Value;
            var games = isParty ? AllGames.Where(g => g.Id >= 7) : AllGames;
            var items = games.Select(g => new ComboOption(g.Name, g.Id.ToString())).ToList();
            GameChoiceBox.ItemsSource = items;
            GameChoiceBox.SelectedItem = items.FirstOrDefault(o => o.Value == current) ?? items.FirstOrDefault();
        }
        if (isTournament && _account != null)
            _ = RefreshTournamentAsync();
        else
            UpdateTournamentStatus();
    }

    private static int SelectedComboInt(ComboBox box, int fallback)
    {
        return box.SelectedItem is ComboOption opt && int.TryParse(opt.Value, out var v) ? v : fallback;
    }

    private void UpdateTournamentStatus()
    {
        if (TournamentStatusText == null) return;
        if (_tournament == null)
        {
            TournamentStatusText.Text =
                "Create a tournament or join an open one. Up to 8 players, single elimination.";
            return;
        }
        var t = _tournament;
        var rules = $"{GameName(t.GameMode)}, {t.Sets} set(s), {t.Legs} leg(s)";
        if (t.Status == "open")
        {
            var who = t.Players.Count == 0 ? "no players yet" : string.Join(", ", t.Players);
            TournamentStatusText.Text =
                $"{t.Name} (id {t.Id}) - open, rules: {rules}. Players: {who}. " +
                $"Share the server; friends click Join, then the host clicks Start.";
        }
        else if (t.Status == "active")
        {
            if (t.Role == "host")
                TournamentStatusText.Text =
                    $"You are HOME (host) vs {t.Opponent} - {rules}. In game choose Online -> Create Match " +
                    "and wait on the match screen.";
            else if (t.Role == "guest")
                TournamentStatusText.Text =
                    $"You are AWAY (guest) at {t.Opponent} - {rules}. In game choose Online -> Quick Match " +
                    "once your opponent has opened the match.";
            else
                TournamentStatusText.Text =
                    $"{t.Name} is in progress ({rules}). You have no match right now; " +
                    "if you were eliminated, wait for the next tournament.";
        }
        else if (t.Status == "completed")
        {
            TournamentStatusText.Text = t.ChampionYou
                ? $"You are the champion of {t.Name}!"
                : $"{t.Name} is complete. Champion: {t.Champion ?? "unknown"}.";
        }
        else
        {
            TournamentStatusText.Text = $"{t.Name}: {t.Status}";
        }
    }

    private async Task RefreshTournamentAsync()
    {
        if (_account == null) return;
        try
        {
            var info = await CurrentClient().TournamentStatusAsync(_token, _tournament?.Id ?? 0);
            if (info != null) _tournament = info;
        }
        catch (ServerException ex)
        {
            if (_tournament == null) TournamentStatusText.Text = ex.Message;
        }
        UpdateTournamentStatus();
    }

    private async void CreateTournamentButton_Click(object sender, RoutedEventArgs e)
    {
        if (_account == null) return;
        SetBusy(true);
        try
        {
            var mode = SelectedComboInt(GameChoiceBox, 2);
            var sets = SelectedComboInt(TournamentSetsBox, 1);
            var legs = SelectedComboInt(TournamentLegsBox, 3);
            var info = await CurrentClient().CreateTournamentAsync(_token, mode, sets, legs);
            if (info != null) _tournament = info;
            UpdateTournamentStatus();
        }
        catch (ServerException ex)
        {
            TournamentStatusText.Text = ex.Message;
        }
        catch (Exception ex)
        {
            TournamentStatusText.Text = "Error: " + ex.Message;
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async void JoinTournamentButton_Click(object sender, RoutedEventArgs e)
    {
        if (_account == null) return;
        SetBusy(true);
        try
        {
            var info = await CurrentClient().JoinTournamentAsync(_token, 0);
            if (info != null) _tournament = info;
            UpdateTournamentStatus();
        }
        catch (ServerException ex)
        {
            TournamentStatusText.Text = ex.Message;
        }
        catch (Exception ex)
        {
            TournamentStatusText.Text = "Error: " + ex.Message;
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async void StartTournamentButton_Click(object sender, RoutedEventArgs e)
    {
        if (_account == null) return;
        SetBusy(true);
        try
        {
            var info = await CurrentClient().StartTournamentAsync(_token, _tournament?.Id ?? 0);
            if (info != null) _tournament = info;
            UpdateTournamentStatus();
        }
        catch (ServerException ex)
        {
            TournamentStatusText.Text = ex.Message;
        }
        catch (Exception ex)
        {
            TournamentStatusText.Text = "Error: " + ex.Message;
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async void PlayButton_Click(object sender, RoutedEventArgs e)
    {
        if (_account == null) return;
        if (_gameDataPath == null || _gameExe == null) { _editingGameFiles = true; ApplyView(); return; }
        try
        {
            SaveSettingsFromControls();
            _settings.Server = ServerBox.Text.Trim();
            _settings.Save();
            // Refresh runtime binaries from the launcher payload when present (updates without
            // reinstalling the game files or touching the cache).
            if (!string.IsNullOrEmpty(_settings.InstallDir))
                GameInstaller.SyncPayload(_settings.InstallDir);

            var modeOpt = OnlineModeBox.SelectedItem as ComboOption;
            var modeValue = modeOpt?.Value ?? "standard";
            int? gameMode = null, sets = null, legs = null;
            string launchStatus = $"Launching game as {_account.Name}...";
            if (modeValue == "party")
            {
                gameMode = SelectedComboInt(GameChoiceBox, 7);
                launchStatus = $"Launching party game ({GameName(gameMode.Value)}): choose Online -> " +
                               "Create Match (host) or Quick Match (join)...";
            }
            else if (modeValue == "tournament")
            {
                var info = await CurrentClient().TournamentStatusAsync(_token, _tournament?.Id ?? 0);
                if (info != null) _tournament = info;
                UpdateTournamentStatus();
                if (_tournament == null || _tournament.Status != "active" || _tournament.Role == null)
                {
                    SetStatus("Tournament is not ready: create/join/start it and make sure you have a match.");
                    return;
                }
                gameMode = _tournament.GameMode;
                sets = _tournament.Sets;
                legs = _tournament.Legs;
                launchStatus = _tournament.Role == "host"
                    ? $"Launching tournament as HOME vs {_tournament.Opponent}: choose Create Match..."
                    : $"Launching tournament as AWAY at {_tournament.Opponent}: choose Quick Match...";
            }
            var proc = GameLauncher.Launch(_account.Name, _account.Xuid, _settings.Server, _token,
                _gameExe, _gameDataPath, _settings, gameMode, sets, legs);
            SetStatus(proc != null ? launchStatus : "Could not launch game.");
        }
        catch (Exception ex)
        {
            SetStatus(ex.Message);
        }
    }

    private void PlayOfflineButton_Click(object sender, RoutedEventArgs e)
    {
        if (_gameDataPath == null || _gameExe == null) { _editingGameFiles = true; ApplyView(); return; }
        try
        {
            SaveSettingsFromControls();
            if (!string.IsNullOrEmpty(_settings.InstallDir))
                GameInstaller.SyncPayload(_settings.InstallDir);
            var proc = GameLauncher.LaunchOffline(_gameExe, _gameDataPath, _settings);
            SetStatus(proc != null ? "Launching game offline..." : "Could not launch game.");
        }
        catch (Exception ex)
        {
            SetStatus(ex.Message);
        }
    }
}
