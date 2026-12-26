using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Microsoft.Win32;
using PDCLauncher.Core;
using PDCModCreator;

namespace PDCModCreator;

public partial class MainWindow : Window
{
    private enum CreatorTab { Mod, Text, Graphics, Audio }

    private static readonly string[] TextFiles =
    {
        "Text/Menu/Menu_En.asrBE", "Text/Menu/Menu_Fr.asrBE", "Text/Menu/Menu_Ge.asrBE",
        "Text/Menu/Menu_Sp.asrBE", "Text/Menu/Menu_It.asrBE", "Text/Menu/Menu_Du.asrBE",
        "Text/Network/Network_En.asrBE", "Text/Network/Network_Fr.asrBE",
        "Text/Network/Network_Ge.asrBE", "Text/Network/Network_Sp.asrBE",
        "Text/Network/Network_It.asrBE", "Text/Network/Network_Du.asrBE",
    };

    private static readonly string[] RosterSlots =
    {
        "A_Hamilton", "A_Lewis", "C_LLoyd", "C_Osborne",
        "Cust_Fem_00", "Cust_Fem_01", "Cust_Man_00", "Cust_Man_01",
        "Cust_Man_02", "Cust_Man_03", "Cust_Man_04", "Cust_Man_05",
        "D_Priestley", "G_Anderson", "J_Klaasen", "J_Wade",
        "K_Painter", "M_King", "P_Manley", "R_Baxter",
        "R_Thornton", "S_Whitlock", "Taylor", "Tjenkins",
        "vanderbarn", "W_Mardle",
    };

    private static readonly string[] ExtraCharacterAssets =
    {
        "A_Jenkins", "A_Tabern", "B_Spendley", "Russ_Bray",
    };

    private static readonly string[] EnvNames =
    {
        "env_01", "env_02", "env_03", "env_04", "env_05", "env_06", "env_07", "env_08",
    };

    private static readonly string[] FmvNames =
    {
        "OG_logo", "PDC_logo", "Redoubt",
        "ENV1_screens", "ENV2_screens", "ENV3_screens", "ENV4_screens",
        "ENV5_screens", "ENV6_screens", "ENV7_screens", "FrontEnd/DartsBG",
    };

    private sealed class TextItem
    {
        public string Key { get; }
        public string Value { get; set; }
        public TextItem(string key, string value) { Key = key; Value = value; }
    }

    private sealed class SongItem
    {
        public string Name { get; }
        public string Display { get; }
        public SongItem(string name, string display) { Name = name; Display = display; }
        public override string ToString() => Display;
    }

    private readonly string? _argGame;
    private readonly string? _argMods;
    private string _gameDir = "";
    private string _modsDir = "";
    private ToolkitRunner? _runner;
    private CreatorTab _tab = CreatorTab.Mod;
    private bool _busy;
    private bool _initializing = true;
    private string? _currentMod;
    private string? _selectedFmvFile;
    private string? _selectedXmaFile;
    private string? _selectedBreakSongFile;
    private string? _loadedTextFile;
    private List<TextItem> _allText = new();
    private List<SongItem> _allSongs = new();
    private bool _songsLoaded;

    public MainWindow()
    {
        InitializeComponent();
        var args = Environment.GetCommandLineArgs();
        for (var i = 1; i + 1 < args.Length; i++)
        {
            if (string.Equals(args[i], "--game", StringComparison.OrdinalIgnoreCase)) _argGame = args[i + 1];
            if (string.Equals(args[i], "--mods-dir", StringComparison.OrdinalIgnoreCase)) _argMods = args[i + 1];
        }
        Loaded += async (_, _) => await InitializeAsync();
    }

    private async Task InitializeAsync()
    {
        ResolvePaths();
        _runner = ToolkitRunner.FindScript() is { } script
            ? new ToolkitRunner(script, _gameDir, _modsDir)
            : null;

        TextFileBox.ItemsSource = TextFiles;
        CharTargetBox.ItemsSource = RosterSlots;
        CharSourceBox.ItemsSource = RosterSlots.Concat(ExtraCharacterAssets).Distinct().ToList();
        BoardEnvBox.ItemsSource = EnvNames;
        BoardSourceBox.ItemsSource = new[] { "trainer" }.Concat(EnvNames).ToList();
        ArenaTargetBox.ItemsSource = EnvNames;
        ArenaSourceBox.ItemsSource = EnvNames;
        FmvNameBox.ItemsSource = FmvNames;

        CharTargetBox.SelectedItem = "Taylor";
        CharSourceBox.SelectedItem = "A_Jenkins";
        BoardEnvBox.SelectedItem = "env_03";
        BoardSourceBox.SelectedItem = "trainer";
        ArenaTargetBox.SelectedItem = "env_03";
        ArenaSourceBox.SelectedItem = "env_01";
        FmvNameBox.SelectedIndex = 0;
        TextFileBox.SelectedIndex = 0;

        ModsPathText.Text = _modsDir;
        _initializing = false;
        RefreshMods();
        UpdateTabVisibility();

        if (_runner == null)
        {
            SetStatus("Python toolkit not found (tools/pdcmod.py). Run from the repo or set PDC_TOOLKIT.");
        }
        else if (string.IsNullOrWhiteSpace(_gameDir))
        {
            SetStatus("Game folder not found. Configure it in the launcher or pass --game <folder>.");
        }
        else
        {
            SetStatus($"Game: {_gameDir}");
        }

        if (_runner != null && !string.IsNullOrWhiteSpace(_gameDir))
        {
            await LoadTextAsync("Text/Menu/Menu_En.asrBE", silent: true);
        }
    }

    private static string? ParseLauncherInstallDir()
    {
        try
        {
            var path = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
                "PDCProTour", "launcher.json");
            if (!File.Exists(path)) return null;
            using var doc = JsonDocument.Parse(File.ReadAllText(path));
            if (doc.RootElement.ValueKind != JsonValueKind.Object) return null;
            if (doc.RootElement.TryGetProperty("InstallDir", out var prop) &&
                prop.ValueKind == JsonValueKind.String)
                return prop.GetString();
        }
        catch
        {
            // ignore malformed settings
        }
        return null;
    }

    private static string NormalizeGameDir(string path)
    {
        try
        {
            var full = Path.GetFullPath(path);
            if (File.Exists(Path.Combine(full, "default.xex")) &&
                string.Equals(Path.GetFileName(full.TrimEnd('\\', '/')), "assets", StringComparison.OrdinalIgnoreCase))
                return Directory.GetParent(full)?.FullName ?? full;
            return full;
        }
        catch
        {
            return path;
        }
    }

    private void ResolvePaths()
    {
        var candidates = new List<string>();
        if (!string.IsNullOrWhiteSpace(_argGame)) candidates.Add(_argGame);
        var envGame = Environment.GetEnvironmentVariable("PDC_GAME_DIR");
        if (!string.IsNullOrWhiteSpace(envGame)) candidates.Add(envGame);
        var installDir = ParseLauncherInstallDir();
        if (!string.IsNullOrWhiteSpace(installDir)) candidates.Add(installDir);
        // Repository fallback: walk up from the binary to a folder with assets/default.xex.
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        for (var i = 0; i < 10 && dir != null; i++, dir = dir.Parent)
        {
            if (File.Exists(Path.Combine(dir.FullName, "assets", "default.xex")))
            {
                candidates.Add(dir.FullName);
                break;
            }
        }
        foreach (var cand in candidates)
        {
            var norm = NormalizeGameDir(cand);
            if (File.Exists(Path.Combine(norm, "assets", "default.xex")) ||
                string.Equals(Path.GetFileName(norm), "assets", StringComparison.OrdinalIgnoreCase) &&
                File.Exists(Path.Combine(norm, "default.xex")))
            {
                // If the user passed the assets folder itself, pdcmod accepts --game too; normalize to parent.
                var assetsDir = Path.Combine(norm, "assets", "default.xex");
                if (File.Exists(assetsDir) || File.Exists(Path.Combine(norm, "default.xex")))
                {
                    _gameDir = norm;
                    break;
                }
            }
            else if (!string.IsNullOrWhiteSpace(_argGame) && Directory.Exists(norm))
            {
                // Let the toolkit report invalid layout if explicitly passed.
                _gameDir = norm;
                break;
            }
        }
        if (!string.IsNullOrWhiteSpace(_argMods)) _modsDir = Path.GetFullPath(_argMods);
        else if (!string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("PDC_MODS_DIR")))
            _modsDir = Path.GetFullPath(Environment.GetEnvironmentVariable("PDC_MODS_DIR")!);
        else if (!string.IsNullOrWhiteSpace(_gameDir)) _modsDir = Path.Combine(_gameDir, "mods");
        else _modsDir = Path.Combine(AppContext.BaseDirectory, "mods");
    }

    private void SetStatus(string text)
    {
        StatusText.Text = text;
        StatusText.Visibility = string.IsNullOrWhiteSpace(text) ? Visibility.Collapsed : Visibility.Visible;
    }

    private void SetBusy(bool busy)
    {
        _busy = busy;
        ModTab.IsEnabled = TextTab.IsEnabled = GraphicsTab.IsEnabled = AudioTab.IsEnabled = !busy;
        ModsPanel.IsEnabled = TextPanel.IsEnabled = GraphicsPanel.IsEnabled = AudioPanel.IsEnabled = !busy;
    }

    private static string ShortMessage(string message, int maxLines = 2)
    {
        var lines = message.Split(new[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries)
            .Select(l => l.Trim()).Where(l => l.Length > 0).Take(maxLines).ToList();
        return string.Join(" ", lines);
    }

    private async Task<ToolResult?> RunToolAsync(string busyMessage, params string[] args)
    {
        if (_runner == null)
        {
            SetStatus("Python toolkit not found (tools/pdcmod.py).");
            return null;
        }
        if (string.IsNullOrWhiteSpace(_gameDir))
        {
            SetStatus("Game folder not configured. Run PDCLauncher setup first.");
            return null;
        }
        if (_busy) return null;
        SetBusy(true);
        SetStatus(busyMessage);
        var result = await _runner.RunAsync(args);
        SetBusy(false);
        return result;
    }

    private void ShowToolResult(ToolResult? result, string successMessage)
    {
        if (result == null) return;
        if (!result.Ok)
        {
            SetStatus("Error: " + ShortMessage(result.Message));
            return;
        }
        SetStatus(string.IsNullOrWhiteSpace(successMessage) ? ShortMessage(result.StdOut) : successMessage);
    }

    private void UpdateTabVisibility()
    {
        ModsPanel.Visibility = _tab == CreatorTab.Mod ? Visibility.Visible : Visibility.Collapsed;
        TextPanel.Visibility = _tab == CreatorTab.Text ? Visibility.Visible : Visibility.Collapsed;
        GraphicsPanel.Visibility = _tab == CreatorTab.Graphics ? Visibility.Visible : Visibility.Collapsed;
        AudioPanel.Visibility = _tab == CreatorTab.Audio ? Visibility.Visible : Visibility.Collapsed;
        Height = _tab switch
        {
            CreatorTab.Text => 668,
            CreatorTab.Graphics => 615,
            CreatorTab.Audio => 612,
            _ => 600,
        };
    }

    private void ModTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _tab = CreatorTab.Mod;
        UpdateTabVisibility();
    }

    private void TextTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _tab = CreatorTab.Text;
        UpdateTabVisibility();
    }

    private void GraphicsTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _tab = CreatorTab.Graphics;
        UpdateTabVisibility();
    }

    private async void AudioTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _tab = CreatorTab.Audio;
        UpdateTabVisibility();
        await EnsureSongsLoadedAsync();
    }

    // ------------------------------------------------------------------ mods tab
    private void RefreshMods(string? selectName = null)
    {
        if (ModsList == null) return;
        ModsPathText.Text = _modsDir;
        var mods = ModManager.List(_modsDir);
        var wanted = selectName ?? _currentMod;
        ModsList.ItemsSource = mods;
        ModsEmptyText.Visibility = mods.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        ModEntry? selected = null;
        if (!string.IsNullOrWhiteSpace(wanted))
            selected = mods.FirstOrDefault(m => string.Equals(m.Name, wanted, StringComparison.OrdinalIgnoreCase));
        if (selected == null && mods.Count > 0) selected = mods[0];
        ModsList.SelectedItem = selected;
        _currentMod = selected?.Name;
        UpdateCurrentModUi();
    }

    private void UpdateCurrentModUi()
    {
        if (CurrentModText == null) return;
        CurrentModText.Text = string.IsNullOrWhiteSpace(_currentMod) ? "No mod selected" : $"Editing: {_currentMod}";
        if (CurrentBreakSongText != null)
        {
            if (string.IsNullOrWhiteSpace(_currentMod))
                CurrentBreakSongText.Text = "Current mod: none selected";
            else
            {
                var entry = (ModsList.ItemsSource as IEnumerable<ModEntry>)?.FirstOrDefault(m =>
                    string.Equals(m.Name, _currentMod, StringComparison.OrdinalIgnoreCase));
                CurrentBreakSongText.Text = entry?.HasSetBreakSong == true
                    ? $"Current mod '{_currentMod}': between-sets song set"
                    : $"Current mod '{_currentMod}': no between-sets song yet";
            }
        }
    }

    private void ModsList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_initializing) return;
        _currentMod = (ModsList.SelectedItem as ModEntry)?.Name;
        UpdateCurrentModUi();
    }

    private void ModEnabled_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not CheckBox { DataContext: ModEntry mod } check) return;
        var enable = check.IsChecked == true;
        try
        {
            ModManager.SetEnabled(_modsDir, mod.Name, enable);
            RefreshMods(mod.Name);
            SetStatus($"{(enable ? "Enabled" : "Disabled")} mod '{mod.Name}'.");
        }
        catch (Exception ex)
        {
            RefreshMods(mod.Name);
            SetStatus("Mod update failed: " + ex.Message);
        }
    }

    private async void CreateModButton_Click(object sender, RoutedEventArgs e)
    {
        var name = NewModNameBox.Text.Trim();
        if (string.IsNullOrWhiteSpace(name))
        {
            SetStatus("Enter a mod name first.");
            return;
        }
        var args = new List<string> { "new", name };
        var desc = NewModDescBox.Text.Trim();
        var author = NewModAuthorBox.Text.Trim();
        if (desc.Length > 0) { args.Add("--description"); args.Add(desc); }
        if (author.Length > 0) { args.Add("--author"); args.Add(author); }
        var result = await RunToolAsync($"Creating mod '{name}'...", args.ToArray());
        if (result is { Ok: true })
        {
            NewModNameBox.Text = NewModDescBox.Text = NewModAuthorBox.Text = "";
            RefreshMods(name);
            ShowToolResult(result, $"Created mod '{name}'.");
        }
        else
        {
            ShowToolResult(result, "");
        }
    }

    private async void PackModButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod))
        {
            SetStatus("Select or create a mod first.");
            return;
        }
        var dlg = new SaveFileDialog
        {
            Title = "Pack mod as zip",
            Filter = "Mod archive (*.zip)|*.zip",
            FileName = _currentMod + ".zip",
        };
        if (dlg.ShowDialog(this) != true) return;
        var mod = _currentMod;
        var result = await RunToolAsync($"Packing '{mod}'...", "pack", mod, dlg.FileName);
        ShowToolResult(result, result is { Ok: true } ? $"Packed '{mod}' -> {dlg.FileName}" : "");
    }

    private void OpenFolderButton_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            Directory.CreateDirectory(_modsDir);
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("explorer.exe",
                $"\"{_modsDir}\"") { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            SetStatus("Could not open folder: " + ex.Message);
        }
    }

    // ------------------------------------------------------------------ text tab
    private async void TextFileBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded || _initializing || _runner == null) return;
        if (TextFileBox.SelectedItem is not string file || string.IsNullOrWhiteSpace(_gameDir)) return;
        await LoadTextAsync(file);
    }

    private async Task LoadTextAsync(string file, bool silent = false)
    {
        if (_runner == null || _busy) return;
        if (string.Equals(_loadedTextFile, file, StringComparison.OrdinalIgnoreCase) && _allText.Count > 0)
        {
            ApplyTextFilter();
            return;
        }
        SetBusy(true);
        if (!silent) SetStatus($"Loading text table {file}...");
        var result = await _runner.RunAsync("text-list", file);
        SetBusy(false);
        if (!result.Ok)
        {
            if (!silent) SetStatus("Error: " + ShortMessage(result.Message));
            return;
        }
        var items = new List<TextItem>();
        foreach (var rawLine in result.StdOut.Split('\n'))
        {
            var line = rawLine.TrimEnd('\r');
            var tab = line.IndexOf('\t');
            if (tab <= 0) continue;
            items.Add(new TextItem(line[..tab], line[(tab + 1)..]));
        }
        _allText = items;
        _loadedTextFile = file;
        ApplyTextFilter();
        if (!silent) SetStatus($"Loaded {items.Count} text keys from {file}.");
    }

    private void ApplyTextFilter()
    {
        var query = TextSearchBox?.Text?.Trim().ToLowerInvariant() ?? "";
        var shown = string.IsNullOrEmpty(query)
            ? _allText
            : _allText.Where(t => t.Key.ToLowerInvariant().Contains(query) ||
                                  t.Value.ToLowerInvariant().Contains(query)).ToList();
        var previous = (TextKeysList.SelectedItem as TextItem)?.Key;
        TextKeysList.ItemsSource = shown;
        if (!string.IsNullOrEmpty(previous))
            TextKeysList.SelectedItem = shown.FirstOrDefault(t => t.Key == previous);
    }

    private void TextSearchBox_TextChanged(object sender, TextChangedEventArgs e) => ApplyTextFilter();

    private void TextKeysList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (TextKeysList.SelectedItem is TextItem item) TextValueBox.Text = item.Value;
    }

    private async void SaveTextButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod))
        {
            SetStatus("Select or create a mod first.");
            return;
        }
        if (TextKeysList.SelectedItem is not TextItem item || TextFileBox.SelectedItem is not string file)
        {
            SetStatus("Select a text key first.");
            return;
        }
        var value = TextValueBox.Text;
        var mod = _currentMod;
        var key = item.Key;
        var result = await RunToolAsync($"Saving '{key}' to '{mod}'...",
            "text-set", mod, key, value, "--file", file);
        if (result is { Ok: true })
        {
            item.Value = value;
            ApplyTextFilter();
            ShowToolResult(result, $"Saved '{key}' to mod '{mod}'.");
        }
        else ShowToolResult(result, "");
    }

    // ------------------------------------------------------------------ graphics tab
    private async void SwapCharacterButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (CharTargetBox.SelectedItem is not string target || CharSourceBox.SelectedItem is not string source) return;
        var mod = _currentMod;
        var result = await RunToolAsync($"Swapping character '{target}' -> {source}...",
            "character-swap", mod, target, source);
        ShowToolResult(result, result is { Ok: true } ? $"Character slot '{target}' now uses {source}." : "");
    }

    private async void SwapBoardButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (BoardEnvBox.SelectedItem is not string env || BoardSourceBox.SelectedItem is not string source) return;
        var mod = _currentMod;
        var result = await RunToolAsync($"Replacing {env} dartboard ({source})...",
            "dartboard-swap", mod, env, "--source", source);
        ShowToolResult(result, result is { Ok: true } ? $"Updated dartboard in {env} ({source})." : "");
    }

    private async void SwapArenaButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (ArenaTargetBox.SelectedItem is not string target || ArenaSourceBox.SelectedItem is not string source) return;
        var mod = _currentMod;
        var args = new List<string> { "arena-swap", mod, target, source };
        if (ArenaLoadingCheck.IsChecked == true) args.Add("--loading-screen");
        var result = await RunToolAsync($"Replacing arena {target} with {source}...", args.ToArray());
        ShowToolResult(result, result is { Ok: true } ? $"Arena {target} replaced with {source}." : "");
    }

    private void ChooseFmvButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose replacement Bink video",
            Filter = "Bink video (*.bik)|*.bik|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedFmvFile = dlg.FileName;
        ChooseFmvButton.Content = Path.GetFileName(dlg.FileName);
        ChooseFmvButton.ToolTip = dlg.FileName;
    }

    private async void SwapFmvButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (FmvNameBox.SelectedItem is not string fmv) { SetStatus("Choose an FMV name."); return; }
        if (string.IsNullOrWhiteSpace(_selectedFmvFile) || !File.Exists(_selectedFmvFile))
        {
            SetStatus("Choose a replacement .bik file first.");
            return;
        }
        var mod = _currentMod;
        var result = await RunToolAsync($"Replacing FMV {fmv}...", "fmv-swap", mod, fmv, _selectedFmvFile);
        ShowToolResult(result, result is { Ok: true } ? $"Replaced FMV {fmv}." : "");
    }

    // ------------------------------------------------------------------ audio tab
    private async Task EnsureSongsLoadedAsync()
    {
        if (_songsLoaded || _runner == null || string.IsNullOrWhiteSpace(_gameDir) || _busy) return;
        SetBusy(true);
        SetStatus("Loading streaming song list...");
        var result = await _runner.RunAsync("songs");
        SetBusy(false);
        if (!result.Ok)
        {
            SetStatus("Error: " + ShortMessage(result.Message));
            return;
        }
        var rx = new Regex(@"^\s*\d+\s+(\S+)\s+(.+?)\s*$");
        var songs = new List<SongItem>();
        foreach (var rawLine in result.StdOut.Split('\n'))
        {
            var line = rawLine.TrimEnd('\r');
            var m = rx.Match(line);
            if (!m.Success) continue;
            var kind = m.Groups[1].Value;
            var name = m.Groups[2].Value;
            var shortName = name.Replace('\\', '/').Split('/').Last();
            songs.Add(new SongItem(name, $"{shortName}  [{kind}]"));
        }
        _allSongs = songs;
        _songsLoaded = songs.Count > 0;
        TargetStreamBox.ItemsSource = songs;
        SourceStreamBox.ItemsSource = songs;
        if (songs.Count > 0) { TargetStreamBox.SelectedIndex = 0; SourceStreamBox.SelectedIndex = 0; }
        SetStatus($"Loaded {songs.Count} streaming songs.");
    }

    private async void SwapSongButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (TargetStreamBox.SelectedItem is not SongItem target || SourceStreamBox.SelectedItem is not SongItem source) return;
        var mod = _currentMod;
        var result = await RunToolAsync($"Swapping song audio into {target.Name}...",
            "song-swap", mod, target.Name, source.Name);
        ShowToolResult(result, result is { Ok: true } ? $"Song audio swapped ({Path.GetFileName(target.Name)} <- {Path.GetFileName(source.Name)})." : "");
    }

    private void ChooseXmaButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose XMA2 WAV",
            Filter = "WAV audio (*.wav)|*.wav|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedXmaFile = dlg.FileName;
        XmaFileText.Text = Path.GetFileName(dlg.FileName);
        XmaFileText.ToolTip = dlg.FileName;
    }

    private async void ImportSongButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (TargetStreamBox.SelectedItem is not SongItem target) { SetStatus("Choose a target stream."); return; }
        if (string.IsNullOrWhiteSpace(_selectedXmaFile) || !File.Exists(_selectedXmaFile))
        {
            SetStatus("Choose an XMA2 WAV file first.");
            return;
        }
        var mod = _currentMod;
        var result = await RunToolAsync($"Importing XMA2 WAV into {target.Name}...",
            "song-import", mod, target.Name, _selectedXmaFile);
        ShowToolResult(result, result is { Ok: true } ? $"Imported XMA2 WAV into {Path.GetFileName(target.Name)}." : "");
    }

    private void ChooseBreakSongButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose between-sets song (PCM or float WAV)",
            Filter = "WAV audio (*.wav)|*.wav|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedBreakSongFile = dlg.FileName;
        ChooseBreakSongButton.Content = Path.GetFileName(dlg.FileName);
        ChooseBreakSongButton.ToolTip = dlg.FileName;
    }

    private async void SetBreakSongButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (string.IsNullOrWhiteSpace(_selectedBreakSongFile) || !File.Exists(_selectedBreakSongFile))
        {
            SetStatus("Choose a PCM WAV file first.");
            return;
        }
        var mod = _currentMod;
        var result = await RunToolAsync($"Setting between-sets song in '{mod}'...",
            "song-setbreak", mod, _selectedBreakSongFile);
        if (result is { Ok: true })
        {
            RefreshMods(mod);
            ShowToolResult(result, $"Between-sets song set in '{mod}'.");
        }
        else ShowToolResult(result, "");
    }

    // ------------------------------------------------------------------ window
    private void Window_MouseLeftButtonDown(object sender, MouseButtonEventArgs e) => DragMove();

    private void CloseButton_Click(object sender, RoutedEventArgs e) => Close();
}
