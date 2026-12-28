using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;
using PDCLauncher.Core;
using PDCModCreator;

namespace PDCModCreator;

public partial class MainWindow : Window
{
    private enum CreatorTab { Mod, Text, Graphics, Textures, Characters, Audio }

    private static readonly string[] CharacterBodies =
    {
        "Cust_Man_00", "Cust_Man_01", "Cust_Man_02",
        "Cust_Man_03", "Cust_Man_04", "Cust_Man_05",
        "Cust_Fem_00", "Cust_Fem_01",
    };

    private static readonly string[] CharacterShirts =
    {
        "01", "02", "03", "04", "05", "06", "07", "08", "09",
        "10", "11", "12", "13", "14", "15", "16", "17",
    };

    private static readonly string[] CharacterSkins = { "01", "02", "03" };
    private static readonly string[] CharacterMaleHairs =
        Enumerable.Range(0, 17).Select(i => $"Hair_Male_{i:00}").ToArray();
    private static readonly string[] CharacterFemHairs =
        Enumerable.Range(1, 15).Select(i => $"Fem_Hair_{i:00}").ToArray();
    private static readonly string[] CharacterEyeballs = { "01", "02", "03", "04" };
    private static readonly string[] CharacterSkinParts = { "Head (face)", "Arms" };
    private static readonly string[] CharacterPreviewViews = { "Full body", "Head close-up" };

    private sealed class CharacterEntry
    {
        public string Id { get; set; } = "";
        public string Prefix { get; set; } = "";
        public string First { get; set; } = "";
        public string Last { get; set; } = "";
        public string Nickname { get; set; } = "";
        public string Body { get; set; } = "Cust_Man_00";
        public string Shirt { get; set; } = "05";
        public string SkinAsset { get; set; } = "";
        public string HairAsset { get; set; } = "";
        public string EyeballAsset { get; set; } = "";
        public string ShirtTexture { get; set; } = "";
        public string SkinHeadTexture { get; set; } = "";
        public string SkinArmsTexture { get; set; } = "";
        public string WalkoutSong { get; set; } = "";
        public int Rank { get; set; } = 50;
        public double Average { get; set; } = 90.0;
        public int Weight { get; set; } = 24;
        public int Nationality { get; set; }
        public override string ToString() =>
            string.IsNullOrWhiteSpace(First) && string.IsNullOrWhiteSpace(Last)
                ? Id : $"{First} {Last} ({Id})";
    }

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

    private const string HudTextureAsset = "GUIMenu/Hud.guiBE";

    private static readonly string[] TextureSources =
    {
        "Arena env texture", "Match HUD scoreboard (Hud.guiBE)",
    };

    private sealed class TextureItem
    {
        public string Name { get; }
        public string Info { get; }
        public long Size { get; }
        public string DisplayName { get; }
        public string Details => $"{Info} — {Name}";
        public TextureItem(string name, string info, long size)
        {
            Name = name;
            Info = info;
            Size = size;
            DisplayName = name.Replace('\\', '/').Split('/').Last();
        }
    }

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
    private string? _selectedTextureFile;
    private string? _selectedTvLogoFile;
    private string? _selectedCharacterShirtFile;
    private string? _selectedCharacterSkinFile;
    private string? _selectedCharacterWavFile;
    private bool _loadingCharacter;
    private List<CharacterEntry> _characters = new();
    private string? _loadedTextFile;
    private string? _loadedTextureAsset;
    private List<TextItem> _allText = new();
    private List<SongItem> _allSongs = new();
    private List<TextureItem> _allTextures = new();
    private readonly Dictionary<string, List<TextureItem>> _textureCache = new(StringComparer.OrdinalIgnoreCase);
    private bool _songsLoaded;
    private DispatcherTimer? _previewTimer;
    private bool _previewBusy;
    private bool _previewQueued;
    private string? _previewOutputPath;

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
        TextureSourceBox.ItemsSource = TextureSources;
        TextureEnvBox.ItemsSource = EnvNames;
        CharacterBodyBox.ItemsSource = CharacterBodies;
        CharacterShirtBox.ItemsSource = CharacterShirts;
        CharacterSkinBox.ItemsSource = CharacterSkins;
        CharacterEyeballBox.ItemsSource = CharacterEyeballs;
        CharacterSkinPartBox.ItemsSource = CharacterSkinParts;
        CharacterPreviewViewBox.ItemsSource = CharacterPreviewViews;

        CharTargetBox.SelectedItem = "Taylor";
        CharSourceBox.SelectedItem = "A_Jenkins";
        BoardEnvBox.SelectedItem = "env_03";
        BoardSourceBox.SelectedItem = "trainer";
        ArenaTargetBox.SelectedItem = "env_03";
        ArenaSourceBox.SelectedItem = "env_01";
        FmvNameBox.SelectedIndex = 0;
        TextFileBox.SelectedIndex = 0;
        TextureSourceBox.SelectedIndex = 0;
        TextureEnvBox.SelectedItem = "env_03";
        CharacterBodyBox.SelectedItem = "Cust_Man_00";
        CharacterShirtBox.SelectedItem = "05";
        CharacterSkinBox.SelectedItem = "01";
        CharacterEyeballBox.SelectedItem = "01";
        CharacterSkinPartBox.SelectedIndex = 0;
        CharacterPreviewViewBox.SelectedIndex = 0;
        PopulateHairItems("Hair_Male_00");
        ClearCharacterFields();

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
        ModTab.IsEnabled = TextTab.IsEnabled = GraphicsTab.IsEnabled = TexturesTab.IsEnabled =
            CharactersTab.IsEnabled = AudioTab.IsEnabled = !busy;
        ModsPanel.IsEnabled = TextPanel.IsEnabled = GraphicsPanel.IsEnabled = TexturesPanel.IsEnabled =
            CharactersPanel.IsEnabled = AudioPanel.IsEnabled = !busy;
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
        TexturesPanel.Visibility = _tab == CreatorTab.Textures ? Visibility.Visible : Visibility.Collapsed;
        CharactersPanel.Visibility = _tab == CreatorTab.Characters ? Visibility.Visible : Visibility.Collapsed;
        AudioPanel.Visibility = _tab == CreatorTab.Audio ? Visibility.Visible : Visibility.Collapsed;
        var targetWidth = _tab == CreatorTab.Characters ? 1000 : 640;
        if (Math.Abs(Width - targetWidth) > 0.5)
        {
            var centerX = Left + Width / 2.0;
            Width = targetWidth;
            Left = Math.Max(0, centerX - Width / 2.0);
        }
        Height = _tab switch
        {
            CreatorTab.Text => 668,
            CreatorTab.Graphics => 615,
            CreatorTab.Textures => 770,
            CreatorTab.Characters => 900,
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

    private async void TexturesTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _tab = CreatorTab.Textures;
        UpdateTabVisibility();
        await EnsureTexturesLoadedAsync();
    }

    private void CharactersTab_Checked(object sender, RoutedEventArgs e)
    {
        if (!IsLoaded) return;
        _tab = CreatorTab.Characters;
        UpdateTabVisibility();
        LoadCharacters();
        ScheduleCharacterPreview(80);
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
        if (CharacterListBox != null) LoadCharacters();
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

    // ------------------------------------------------------------------ textures tab
    private string SelectedTextureAsset()
    {
        if (TextureSourceBox?.SelectedIndex == 1) return HudTextureAsset;
        var env = TextureEnvBox?.SelectedItem as string ?? "env_03";
        return $"Envs/{env}.xbox360";
    }

    private static TextureItem? PickDefaultTexture(IEnumerable<TextureItem> items, string asset)
    {
        var list = items.ToList();
        if (list.Count == 0) return null;
        var preferred = asset.Equals(HudTextureAsset, StringComparison.OrdinalIgnoreCase)
            ? "scorebar_texture" : "board_eclipse_prolg";
        return list.FirstOrDefault(t => t.Name.Contains(preferred, StringComparison.OrdinalIgnoreCase)) ?? list[0];
    }

    private async Task EnsureTexturesLoadedAsync()
    {
        if (_runner == null || string.IsNullOrWhiteSpace(_gameDir) || _busy) return;
        var asset = SelectedTextureAsset();
        if (string.Equals(_loadedTextureAsset, asset, StringComparison.OrdinalIgnoreCase) && _allTextures.Count > 0)
            return;
        await LoadTexturesAsync(asset);
    }

    private async Task LoadTexturesAsync(string asset)
    {
        if (_runner == null || string.IsNullOrWhiteSpace(_gameDir) || _busy) return;
        if (_textureCache.TryGetValue(asset, out var cached))
        {
            _loadedTextureAsset = asset;
            _allTextures = cached;
            ApplyTextureFilter(PickDefaultTexture(cached, asset)?.Name);
            SetStatus($"Loaded {cached.Count} texture(s) from {asset}.");
            return;
        }
        SetBusy(true);
        SetStatus($"Loading textures from {asset}...");
        var result = await _runner.RunAsync("textures", asset);
        SetBusy(false);
        if (!result.Ok)
        {
            _loadedTextureAsset = null;
            _allTextures = new List<TextureItem>();
            TextureList.ItemsSource = null;
            SelectedTextureText.Text = "No texture selected";
            SetStatus("Error: " + ShortMessage(result.Message));
            return;
        }
        var items = new List<TextureItem>();
        foreach (var rawLine in result.StdOut.Split('\n'))
        {
            var line = rawLine.Trim();
            var parts = Regex.Split(line, @"\s{2,}");
            if (parts.Length < 3) continue;
            if (!long.TryParse(parts[0], out var size)) continue;
            var info = parts[1];
            var name = string.Join("  ", parts.Skip(2));
            items.Add(new TextureItem(name, info, size));
        }
        _textureCache[asset] = items;
        _loadedTextureAsset = asset;
        _allTextures = items;
        if (!string.IsNullOrEmpty(TextureSearchBox.Text))
        {
            _initializing = true;
            TextureSearchBox.Text = "";
            _initializing = false;
        }
        ApplyTextureFilter(PickDefaultTexture(items, asset)?.Name);
        SetStatus(items.Count > 0
            ? $"Loaded {items.Count} texture(s) from {asset}."
            : $"No textures found in {asset}.");
    }

    private void ApplyTextureFilter(string? preferredName = null, bool autoPick = true)
    {
        if (TextureList == null) return;
        var query = TextureSearchBox?.Text?.Trim().ToLowerInvariant() ?? "";
        var previous = preferredName ?? (TextureList.SelectedItem as TextureItem)?.Name;
        var shown = string.IsNullOrEmpty(query)
            ? _allTextures
            : _allTextures.Where(t => t.Name.ToLowerInvariant().Contains(query) ||
                                      t.DisplayName.ToLowerInvariant().Contains(query) ||
                                      t.Info.ToLowerInvariant().Contains(query)).ToList();
        TextureList.ItemsSource = shown;
        TextureItem? pick = null;
        if (!string.IsNullOrEmpty(previous))
            pick = shown.FirstOrDefault(t => string.Equals(t.Name, previous, StringComparison.OrdinalIgnoreCase));
        if (pick == null && autoPick && shown.Count > 0)
            pick = PickDefaultTexture(shown, SelectedTextureAsset());
        TextureList.SelectedItem = pick;
        if (pick != null && TextureList.IsLoaded) TextureList.ScrollIntoView(pick);
        if (pick == null) SelectedTextureText.Text = shown.Count == 0 ? "No matching textures" : "No texture selected";
    }

    private async void TextureSourceBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (TextureEnvBox != null && TextureSourceBox != null)
            TextureEnvBox.IsEnabled = TextureSourceBox.SelectedIndex != 1;
        if (!IsLoaded || _initializing || _runner == null || _busy || _tab != CreatorTab.Textures) return;
        await LoadTexturesAsync(SelectedTextureAsset());
    }

    private async void TextureEnvBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded || _initializing || _runner == null || _busy || _tab != CreatorTab.Textures) return;
        if (TextureSourceBox?.SelectedIndex == 1) return;
        await LoadTexturesAsync(SelectedTextureAsset());
    }

    private void TextureSearchBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (_initializing || !IsLoaded) return;
        ApplyTextureFilter(null, true);
    }

    private void TextureList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (TextureList.SelectedItem is TextureItem item)
            SelectedTextureText.Text = $"{item.Name}  ({item.Info})";
        else
            SelectedTextureText.Text = "No texture selected";
    }

    private async void ExportTexturePngButton_Click(object sender, RoutedEventArgs e)
    {
        if (TextureList.SelectedItem is not TextureItem item)
        {
            SetStatus("Select a texture first.");
            return;
        }
        var dlg = new SaveFileDialog
        {
            Title = "Export texture as PNG (editing guide)",
            Filter = "PNG image (*.png)|*.png",
            FileName = item.DisplayName + ".png",
            DefaultExt = ".png",
            AddExtension = true,
        };
        if (dlg.ShowDialog(this) != true) return;
        var asset = SelectedTextureAsset();
        var args = new List<string> { "texture-get", asset, item.Name, dlg.FileName };
        if (OpaqueGuideCheck.IsChecked == true) args.Add("--opaque");
        var result = await RunToolAsync($"Exporting {item.DisplayName} as PNG...", args.ToArray());
        ShowToolResult(result, result is { Ok: true }
            ? $"Exported PNG: {dlg.FileName}" : "");
    }

    private async void ExportTextureDdsButton_Click(object sender, RoutedEventArgs e)
    {
        if (TextureList.SelectedItem is not TextureItem item)
        {
            SetStatus("Select a texture first.");
            return;
        }
        var dlg = new SaveFileDialog
        {
            Title = "Export raw texture payload as DDS",
            Filter = "DDS texture (*.dds)|*.dds",
            FileName = item.DisplayName + ".dds",
            DefaultExt = ".dds",
            AddExtension = true,
        };
        if (dlg.ShowDialog(this) != true) return;
        var asset = SelectedTextureAsset();
        var result = await RunToolAsync($"Exporting {item.DisplayName} as DDS...",
            "texture-get", asset, item.Name, dlg.FileName);
        ShowToolResult(result, result is { Ok: true }
            ? $"Exported DDS: {dlg.FileName}" : "");
    }

    private async void ExportAllTexturesButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog
        {
            Title = "Choose folder for exported texture PNGs",
        };
        if (dlg.ShowDialog(this) != true) return;
        var asset = SelectedTextureAsset();
        var args = new List<string> { "texture-export-all", asset, dlg.FolderName };
        if (OpaqueGuideCheck.IsChecked == true) args.Add("--opaque");
        var result = await RunToolAsync(
            $"Exporting all PNG textures from {asset} (this can take a minute)...", args.ToArray());
        ShowToolResult(result, result is { Ok: true }
            ? "Bulk export: " + ShortMessage(result.StdOut) : "");
    }

    private void ChooseTextureFileButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose replacement texture (PNG or DDS)",
            Filter = "Images (*.png;*.dds)|*.png;*.dds|PNG image (*.png)|*.png|DDS texture (*.dds)|*.dds|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedTextureFile = dlg.FileName;
        TextureFileText.Text = "Replacement image: " + Path.GetFileName(dlg.FileName);
        TextureFileText.ToolTip = dlg.FileName;
    }

    private async void ReplaceTextureButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (TextureList.SelectedItem is not TextureItem item) { SetStatus("Select a texture first."); return; }
        if (string.IsNullOrWhiteSpace(_selectedTextureFile) || !File.Exists(_selectedTextureFile))
        {
            SetStatus("Choose a replacement PNG or DDS file first.");
            return;
        }
        var mod = _currentMod;
        var asset = SelectedTextureAsset();
        var args = new List<string> { "texture-set", mod, asset, item.Name, _selectedTextureFile };
        if (KeepAlphaCheck.IsChecked == true) args.Add("--keep-alpha");
        var result = await RunToolAsync($"Replacing {item.DisplayName} in '{mod}'...", args.ToArray());
        ShowToolResult(result, result is { Ok: true }
            ? $"Replaced {item.DisplayName} in '{mod}'." : "");
    }

    private async void SwapBoardModelButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var env = TextureEnvBox.SelectedItem as string ?? "env_03";
        var mod = _currentMod;
        var result = await RunToolAsync($"Swapping dartboard model in {env} to trainer board...",
            "dartboard-model", mod, env, "--source", "trainer");
        ShowToolResult(result, result is { Ok: true }
            ? $"Dartboard model, material and textures swapped in {env} (trainer board)." : "");
    }

    private void ChooseTvLogoButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose TV-channel logo image",
            Filter = "Images (*.png;*.jpg;*.jpeg;*.bmp)|*.png;*.jpg;*.jpeg;*.bmp|PNG (*.png)|*.png|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedTvLogoFile = dlg.FileName;
        TvLogoFileText.Text = "TV logo: " + Path.GetFileName(dlg.FileName);
        TvLogoFileText.ToolTip = dlg.FileName;
    }

    private async void SetTvLogoButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        if (string.IsNullOrWhiteSpace(_selectedTvLogoFile) || !File.Exists(_selectedTvLogoFile))
        {
            SetStatus("Choose a TV logo image first.");
            return;
        }
        var mod = _currentMod;
        var result = await RunToolAsync($"Setting TV logo in '{mod}'...",
            "tv-logo", mod, _selectedTvLogoFile);
        if (result is { Ok: true })
        {
            RefreshMods(mod);
            ShowToolResult(result, $"TV logo set in '{mod}' (shown top-right during matches).");
        }
        else ShowToolResult(result, "");
    }

    // ------------------------------------------------------------------ characters tab
    private static string JStr(JsonElement el, string name, string def = "")
    {
        if (!el.TryGetProperty(name, out var p)) return def;
        return p.ValueKind switch
        {
            JsonValueKind.String => p.GetString() ?? def,
            JsonValueKind.Number => p.GetRawText(),
            _ => def,
        };
    }

    private static int JInt(JsonElement el, string name, int def = 0) =>
        el.TryGetProperty(name, out var p) && p.ValueKind == JsonValueKind.Number && p.TryGetInt32(out var v) ? v : def;

    private static double JDouble(JsonElement el, string name, double def = 0) =>
        el.TryGetProperty(name, out var p) && p.ValueKind == JsonValueKind.Number && p.TryGetDouble(out var v) ? v : def;

    private void LoadCharacters(string? selectId = null)
    {
        if (CharacterListBox == null) return;
        var list = new List<CharacterEntry>();
        if (!string.IsNullOrWhiteSpace(_currentMod))
        {
            var path = Path.Combine(_modsDir, _currentMod, "characters.json");
            try
            {
                if (File.Exists(path))
                {
                    using var doc = JsonDocument.Parse(File.ReadAllText(path));
                    if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                        doc.RootElement.TryGetProperty("characters", out var arr) &&
                        arr.ValueKind == JsonValueKind.Array)
                    {
                        foreach (var el in arr.EnumerateArray())
                        {
                            if (el.ValueKind != JsonValueKind.Object) continue;
                            var entry = new CharacterEntry
                            {
                                Id = JStr(el, "id"),
                                Prefix = JStr(el, "prefix"),
                                First = JStr(el, "first"),
                                Last = JStr(el, "last"),
                                Nickname = JStr(el, "nickname"),
                                Body = JStr(el, "body", "Cust_Man_00"),
                                Shirt = JStr(el, "shirt", "05").PadLeft(2, '0'),
                                SkinAsset = JStr(el, "skin_asset"),
                                HairAsset = JStr(el, "hair_asset"),
                                EyeballAsset = JStr(el, "eyeball_asset"),
                                ShirtTexture = JStr(el, "shirt_texture"),
                                SkinHeadTexture = JStr(el, "skin_head_texture"),
                                SkinArmsTexture = JStr(el, "skin_arms_texture"),
                                WalkoutSong = JStr(el, "walkout_song"),
                                Rank = JInt(el, "rank", 50),
                                Average = JDouble(el, "average", 90.0),
                                Weight = JInt(el, "weight", 24),
                                Nationality = JInt(el, "nationality", 0),
                            };
                            if (!string.IsNullOrWhiteSpace(entry.Id)) list.Add(entry);
                        }
                    }
                }
            }
            catch
            {
                // The toolkit reports manifest errors on save; keep the UI usable.
            }
        }
        _characters = list;
        var wanted = selectId ?? (CharacterListBox.SelectedItem as CharacterEntry)?.Id;
        _loadingCharacter = true;
        CharacterListBox.ItemsSource = list;
        CharacterEntry? pick = null;
        if (!string.IsNullOrWhiteSpace(wanted))
            pick = list.FirstOrDefault(c => string.Equals(c.Id, wanted, StringComparison.OrdinalIgnoreCase));
        if (pick == null && list.Count > 0) pick = list[0];
        CharacterListBox.SelectedItem = pick;
        _loadingCharacter = false;
        if (pick != null) PopulateCharacterFields(pick);
        else ClearCharacterFields();
    }

    private static string LastTwoDigits(string s)
    {
        if (s.Length >= 2 && char.IsDigit(s[^1]) && char.IsDigit(s[^2]))
            return s[^2..];
        return "";
    }

    private void PopulateHairItems(string? selected)
    {
        if (CharacterHairBox == null) return;
        var body = CharacterBodyBox?.SelectedItem as string ?? "Cust_Man_00";
        var female = body.StartsWith("Cust_Fem_", StringComparison.OrdinalIgnoreCase);
        var items = female ? CharacterFemHairs : CharacterMaleHairs;
        CharacterHairBox.ItemsSource = items;
        if (!string.IsNullOrWhiteSpace(selected) && items.Contains(selected))
            CharacterHairBox.SelectedItem = selected;
        else
            CharacterHairBox.SelectedItem = female ? "Fem_Hair_01" : "Hair_Male_00";
    }

    private void CharacterBodyBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded || _initializing || _loadingCharacter) return;
        PopulateHairItems(CharacterHairBox?.SelectedItem as string);
        ScheduleCharacterPreview();
    }

    private void ClearCharacterFiles()
    {
        _selectedCharacterShirtFile = null;
        _selectedCharacterSkinFile = null;
        _selectedCharacterWavFile = null;
        if (CharacterShirtFileText != null) CharacterShirtFileText.Text = "Shirt image: none selected";
        if (CharacterSkinFileText != null) CharacterSkinFileText.Text = "Skin image: none selected";
        if (CharacterWavFileText != null) CharacterWavFileText.Text = "Walkout WAV: none selected";
    }

    private void ClearCharacterFields()
    {
        if (CharacterIdBox == null) return;
        CharacterIdBox.Text = CharacterFirstBox.Text = CharacterLastBox.Text = CharacterNickBox.Text = "";
        CharacterRankBox.Text = "50";
        CharacterAverageBox.Text = "90";
        CharacterWeightBox.Text = "24";
        CharacterNationalityBox.Text = "0";
        CharacterBodyBox.SelectedItem = "Cust_Man_00";
        CharacterShirtBox.SelectedItem = "05";
        CharacterSkinBox.SelectedItem = "01";
        CharacterEyeballBox.SelectedItem = "01";
        CharacterSkinPartBox.SelectedIndex = 0;
        PopulateHairItems("Hair_Male_00");
        CharacterInfoText.Text = "New character (not saved yet)";
        ClearCharacterFiles();
        ScheduleCharacterPreview();
    }

    private void PopulateCharacterFields(CharacterEntry c)
    {
        _loadingCharacter = true;
        CharacterIdBox.Text = c.Id;
        CharacterFirstBox.Text = c.First;
        CharacterLastBox.Text = c.Last;
        CharacterNickBox.Text = c.Nickname;
        CharacterRankBox.Text = c.Rank.ToString(CultureInfo.InvariantCulture);
        CharacterAverageBox.Text = c.Average.ToString("0.###", CultureInfo.InvariantCulture);
        CharacterWeightBox.Text = c.Weight.ToString(CultureInfo.InvariantCulture);
        CharacterNationalityBox.Text = c.Nationality.ToString(CultureInfo.InvariantCulture);
        var body = CharacterBodies.Contains(c.Body) ? c.Body : "Cust_Man_00";
        CharacterBodyBox.SelectedItem = body;
        var skin = LastTwoDigits(c.SkinAsset);
        CharacterSkinBox.SelectedItem = CharacterSkins.Contains(skin) ? skin : "01";
        PopulateHairItems(c.HairAsset);
        var eyes = LastTwoDigits(c.EyeballAsset);
        CharacterEyeballBox.SelectedItem = CharacterEyeballs.Contains(eyes) ? eyes : "01";
        var shirt = c.Shirt.PadLeft(2, '0');
        CharacterShirtBox.SelectedItem = CharacterShirts.Contains(shirt) ? shirt : "05";
        CharacterSkinPartBox.SelectedIndex = 0;
        _loadingCharacter = false;
        var tex = string.IsNullOrWhiteSpace(c.ShirtTexture) ? "stock" : c.ShirtTexture;
        var face = string.IsNullOrWhiteSpace(c.SkinHeadTexture) ? "stock" : c.SkinHeadTexture;
        var arms = string.IsNullOrWhiteSpace(c.SkinArmsTexture) ? "stock" : c.SkinArmsTexture;
        var song = string.IsNullOrWhiteSpace(c.WalkoutSong) ? "default walk-in" : c.WalkoutSong;
        var hair = CharacterHairBox.SelectedItem as string ?? "";
        CharacterInfoText.Text =
            $"Body {body} · skin {CharacterSkinBox.SelectedItem} · hair {hair} · eyes {CharacterEyeballBox.SelectedItem} · " +
            $"shirt {shirt} · face tex: {face} · arms tex: {arms} · shirt tex: {tex} · walkout: {song}";
        ClearCharacterFiles();
        ScheduleCharacterPreview(40);
    }

    private void CharacterList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loadingCharacter) return;
        if (CharacterListBox.SelectedItem is CharacterEntry c) PopulateCharacterFields(c);
    }

    private void NewCharacterButton_Click(object sender, RoutedEventArgs e)
    {
        _loadingCharacter = true;
        CharacterListBox.SelectedItem = null;
        _loadingCharacter = false;
        ClearCharacterFields();
        CharacterInfoText.Text = "New character (not saved yet)";
        CharacterIdBox.Focus();
    }

    private static bool IsInt(string s, out int value) =>
        int.TryParse(s.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out value);

    private static bool IsFloat(string s, out double value) =>
        double.TryParse(s.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out value);

    private async void SaveCharacterButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var id = CharacterIdBox.Text.Trim();
        var first = CharacterFirstBox.Text.Trim();
        var last = CharacterLastBox.Text.Trim();
        if (id.Length == 0 || first.Length == 0 || last.Length == 0)
        {
            SetStatus("Character ID, first name and last name are required.");
            return;
        }
        if (!IsInt(CharacterRankBox.Text, out var rank) ||
            !IsFloat(CharacterAverageBox.Text, out var average) ||
            !IsInt(CharacterWeightBox.Text, out var weight) ||
            !IsInt(CharacterNationalityBox.Text, out var nationality))
        {
            SetStatus("Rank, average, weight and nationality must be numbers.");
            return;
        }
        var body = CharacterBodyBox.SelectedItem as string ?? "Cust_Man_00";
        var shirt = CharacterShirtBox.SelectedItem as string ?? "05";
        var skin = CharacterSkinBox.SelectedItem as string ?? "01";
        var hair = CharacterHairBox.SelectedItem as string
                   ?? (body.StartsWith("Cust_Fem_", StringComparison.OrdinalIgnoreCase)
                       ? "Fem_Hair_01" : "Hair_Male_00");
        var eyeballs = CharacterEyeballBox.SelectedItem as string ?? "01";
        var eyePrefix = body.StartsWith("Cust_Fem_", StringComparison.OrdinalIgnoreCase)
            ? "Cust_Fem_eyeball_" : "Cust_Man_eyeball_";
        var args = new List<string>
        {
            "character-add", _currentMod, id, "--no-activate",
            "--first", first, "--last", last, "--nickname", CharacterNickBox.Text.Trim(),
            "--body", body, "--shirt", shirt,
            "--skin-asset", $"{body}_Skin_{skin}",
            "--hair-asset", hair,
            "--eyeball-asset", $"{eyePrefix}{eyeballs}",
            "--rank", rank.ToString(CultureInfo.InvariantCulture),
            "--average", average.ToString(CultureInfo.InvariantCulture),
            "--weight", weight.ToString(CultureInfo.InvariantCulture),
            "--nationality", nationality.ToString(CultureInfo.InvariantCulture),
        };
        var shirtFile = _selectedCharacterShirtFile;
        var skinFile = _selectedCharacterSkinFile;
        var wavFile = _selectedCharacterWavFile;
        var hasShirtFile = !string.IsNullOrWhiteSpace(shirtFile) && File.Exists(shirtFile);
        var hasSkinFile = !string.IsNullOrWhiteSpace(skinFile) && File.Exists(skinFile);
        if (hasShirtFile)
        {
            args.Add("--shirt-texture"); args.Add(shirtFile!);
        }
        if (hasSkinFile)
        {
            var skinFlag = CharacterSkinPartBox.SelectedIndex == 1 ? "--arms-texture" : "--face-texture";
            args.Add(skinFlag); args.Add(skinFile!);
        }
        if (!string.IsNullOrWhiteSpace(wavFile) && File.Exists(wavFile))
        {
            args.Add("--walkout"); args.Add(wavFile);
        }
        var busy = hasShirtFile || hasSkinFile
            ? "Saving character and encoding texture(s)..." : "Saving character...";
        var result = await RunToolAsync(busy, args.ToArray());
        if (result is { Ok: true })
        {
            LoadCharacters(id);
            SetStatus($"Saved character '{id}' in mod '{_currentMod}'.");
        }
        else ShowToolResult(result, "");
    }

    private void ChooseCharacterShirtButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose shirt texture (PNG or DDS)",
            Filter = "Images (*.png;*.dds)|*.png;*.dds|PNG image (*.png)|*.png|DDS texture (*.dds)|*.dds|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedCharacterShirtFile = dlg.FileName;
        CharacterShirtFileText.Text = "Shirt image: " + Path.GetFileName(dlg.FileName);
        CharacterShirtFileText.ToolTip = dlg.FileName;
        ScheduleCharacterPreview();
    }

    private async void ExportCharacterShirtButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var id = CharacterIdBox.Text.Trim();
        if (id.Length == 0) { SetStatus("Select a character or enter its ID first."); return; }
        var dlg = new SaveFileDialog
        {
            Title = "Export shirt texture as PNG (editing guide)",
            Filter = "PNG image (*.png)|*.png",
            FileName = id + "_shirt.png",
            DefaultExt = ".png",
            AddExtension = true,
        };
        if (dlg.ShowDialog(this) != true) return;
        var result = await RunToolAsync("Exporting shirt texture...",
            "character-shirt-export", _currentMod, id, dlg.FileName);
        ShowToolResult(result, result is { Ok: true } ? $"Exported shirt texture: {dlg.FileName}" : "");
    }

    private async void SetCharacterShirtButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var id = CharacterIdBox.Text.Trim();
        if (id.Length == 0) { SetStatus("Select a character or enter its ID first."); return; }
        if (string.IsNullOrWhiteSpace(_selectedCharacterShirtFile) || !File.Exists(_selectedCharacterShirtFile))
        {
            SetStatus("Choose a shirt PNG or DDS first.");
            return;
        }
        var result = await RunToolAsync("Encoding shirt texture (DXT5)...",
            "character-shirt", _currentMod, id, _selectedCharacterShirtFile);
        if (result is { Ok: true })
        {
            LoadCharacters(id);
            SetStatus($"Shirt texture updated for '{id}' in '{_currentMod}'.");
        }
        else ShowToolResult(result, "");
    }

    private static string CharacterSkinPartName(int index) => index == 1 ? "arms" : "head";

    private void ChooseCharacterSkinButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose head/face or arms texture (PNG or DDS)",
            Filter = "Images (*.png;*.dds)|*.png;*.dds|PNG image (*.png)|*.png|DDS texture (*.dds)|*.dds|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedCharacterSkinFile = dlg.FileName;
        CharacterSkinFileText.Text = "Skin image: " + Path.GetFileName(dlg.FileName);
        CharacterSkinFileText.ToolTip = dlg.FileName;
        ScheduleCharacterPreview();
    }

    private async void ExportCharacterSkinButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var id = CharacterIdBox.Text.Trim();
        if (id.Length == 0) { SetStatus("Select a character or enter its ID first."); return; }
        var part = CharacterSkinPartName(CharacterSkinPartBox.SelectedIndex);
        var dlg = new SaveFileDialog
        {
            Title = $"Export {part} texture as PNG (editing guide)",
            Filter = "PNG image (*.png)|*.png",
            FileName = $"{id}_{part}.png",
            DefaultExt = ".png",
            AddExtension = true,
        };
        if (dlg.ShowDialog(this) != true) return;
        var result = await RunToolAsync($"Exporting {part} texture...",
            "character-skin-export", _currentMod, id, part, dlg.FileName);
        ShowToolResult(result, result is { Ok: true } ? $"Exported {part} texture: {dlg.FileName}" : "");
    }

    private async void SetCharacterSkinButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var id = CharacterIdBox.Text.Trim();
        if (id.Length == 0) { SetStatus("Select a character or enter its ID first."); return; }
        if (string.IsNullOrWhiteSpace(_selectedCharacterSkinFile) || !File.Exists(_selectedCharacterSkinFile))
        {
            SetStatus("Choose a head/face or arms PNG or DDS first.");
            return;
        }
        var part = CharacterSkinPartName(CharacterSkinPartBox.SelectedIndex);
        var result = await RunToolAsync($"Encoding {part} texture (DXT5)...",
            "character-skin-texture", _currentMod, id, part, _selectedCharacterSkinFile);
        if (result is { Ok: true })
        {
            LoadCharacters(id);
            SetStatus($"{char.ToUpperInvariant(part[0])}{part[1..]} texture updated for '{id}' in '{_currentMod}'.");
        }
        else ShowToolResult(result, "");
    }

    private void ChooseCharacterWavButton_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Choose walkout song (PCM or float WAV)",
            Filter = "WAV audio (*.wav)|*.wav|All files (*.*)|*.*",
        };
        if (dlg.ShowDialog(this) != true) return;
        _selectedCharacterWavFile = dlg.FileName;
        CharacterWavFileText.Text = "Walkout WAV: " + Path.GetFileName(dlg.FileName);
        CharacterWavFileText.ToolTip = dlg.FileName;
    }

    private async void SetCharacterWavButton_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(_currentMod)) { SetStatus("Select or create a mod first."); return; }
        var id = CharacterIdBox.Text.Trim();
        if (id.Length == 0) { SetStatus("Select a character or enter its ID first."); return; }
        if (string.IsNullOrWhiteSpace(_selectedCharacterWavFile) || !File.Exists(_selectedCharacterWavFile))
        {
            SetStatus("Choose a walkout WAV first.");
            return;
        }
        var result = await RunToolAsync("Setting walkout song...",
            "character-song", _currentMod, id, _selectedCharacterWavFile);
        if (result is { Ok: true })
        {
            LoadCharacters(id);
            SetStatus($"Walkout song set for '{id}' in '{_currentMod}'.");
        }
        else ShowToolResult(result, "");
    }

    // ------------------------------------------------------------------ character live preview
    private string CharacterPreviewOutputPath => _previewOutputPath ??= Path.Combine(
        Path.GetTempPath(), $"pdc_char_preview_{Environment.ProcessId}.png");

    private void ScheduleCharacterPreview(int delayMs = 350)
    {
        if (!IsLoaded || _initializing || _tab != CreatorTab.Characters) return;
        _previewTimer ??= CreatePreviewTimer();
        _previewTimer.Stop();
        _previewTimer.Interval = TimeSpan.FromMilliseconds(Math.Max(20, delayMs));
        _previewTimer.Start();
    }

    private DispatcherTimer CreatePreviewTimer()
    {
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(350) };
        timer.Tick += (_, _) =>
        {
            timer.Stop();
            _ = RefreshCharacterPreviewAsync();
        };
        return timer;
    }

    private void CharacterPreviewOption_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded || _initializing || _loadingCharacter) return;
        ScheduleCharacterPreview();
    }

    private void CharacterPreviewAngleSlider_ValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (CharacterPreviewAngleText != null)
            CharacterPreviewAngleText.Text = $"View angle: {Math.Round(e.NewValue)}°";
        if (!IsLoaded || _initializing) return;
        ScheduleCharacterPreview();
    }

    private void CharacterPreviewViewButton_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button { Tag: string tag } &&
            double.TryParse(tag, NumberStyles.Float, CultureInfo.InvariantCulture, out var angle))
        {
            if (Math.Abs((CharacterPreviewAngleSlider?.Value ?? double.NaN) - angle) < 0.01)
                ScheduleCharacterPreview();
            else if (CharacterPreviewAngleSlider != null)
                CharacterPreviewAngleSlider.Value = angle;
        }
    }

    private void SetCharacterPreviewStatus(string? text, bool showOverlay, bool clearImage = false)
    {
        if (CharacterPreviewStatusText == null) return;
        CharacterPreviewStatusText.Text = text ?? "";
        CharacterPreviewStatusText.Visibility = showOverlay ? Visibility.Visible : Visibility.Collapsed;
        if (clearImage && CharacterPreviewImage != null) CharacterPreviewImage.Source = null;
    }

    private List<string>? BuildCharacterPreviewArgs()
    {
        if (_runner == null || string.IsNullOrWhiteSpace(_gameDir)) return null;
        var body = CharacterBodyBox.SelectedItem as string ?? "Cust_Man_00";
        var shirt = CharacterShirtBox.SelectedItem as string ?? "05";
        var skin = CharacterSkinBox.SelectedItem as string ?? "01";
        var female = body.StartsWith("Cust_Fem_", StringComparison.OrdinalIgnoreCase);
        var hair = CharacterHairBox.SelectedItem as string ?? (female ? "Fem_Hair_01" : "Hair_Male_00");
        var eyes = CharacterEyeballBox.SelectedItem as string ?? "01";
        var eyePrefix = female ? "Cust_Fem_eyeball_" : "Cust_Man_eyeball_";
        var view = CharacterPreviewViewBox.SelectedIndex == 1 ? "head" : "full";
        var size = view == "head" ? "320x320" : "360x470";
        var angle = CharacterPreviewAngleSlider?.Value ?? -20.0;
        var mod = string.IsNullOrWhiteSpace(_currentMod) ? "-" : _currentMod!;
        var args = new List<string>
        {
            "character-preview", mod, CharacterPreviewOutputPath,
            "--body", body, "--skin", skin, "--hair", hair,
            "--eyeball", eyePrefix + eyes, "--shirt", shirt,
            "--angle", angle.ToString("0.##", CultureInfo.InvariantCulture),
            "--view", view, "--size", size,
        };
        var id = CharacterIdBox.Text.Trim();
        if (id.Length > 0 && mod != "-")
        {
            args.Add("--id"); args.Add(id);
        }
        if (!string.IsNullOrWhiteSpace(_selectedCharacterShirtFile) &&
            File.Exists(_selectedCharacterShirtFile))
        {
            args.Add("--shirt-texture"); args.Add(_selectedCharacterShirtFile!);
        }
        if (!string.IsNullOrWhiteSpace(_selectedCharacterSkinFile) &&
            File.Exists(_selectedCharacterSkinFile))
        {
            var flag = CharacterSkinPartBox.SelectedIndex == 1 ? "--arms-texture" : "--face-texture";
            args.Add(flag); args.Add(_selectedCharacterSkinFile!);
        }
        return args;
    }

    private async Task RefreshCharacterPreviewAsync()
    {
        if (!IsLoaded || _tab != CreatorTab.Characters) return;
        if (_runner == null || string.IsNullOrWhiteSpace(_gameDir))
        {
            SetCharacterPreviewStatus("Preview unavailable: game folder or Python toolkit is not configured.", true);
            return;
        }
        if (_previewBusy)
        {
            _previewQueued = true;
            return;
        }
        _previewBusy = true;
        try
        {
            var attempts = 0;
            do
            {
                _previewQueued = false;
                var args = BuildCharacterPreviewArgs();
                if (args == null) return;
                var outPath = CharacterPreviewOutputPath;
                try { if (File.Exists(outPath)) File.Delete(outPath); } catch { }
                if (CharacterPreviewImage.Source == null)
                    SetCharacterPreviewStatus("Rendering preview…", true);
                var result = await _runner.RunAsync(args.ToArray());
                if (!IsLoaded) return;
                if (!result.Ok)
                {
                    SetCharacterPreviewStatus("Preview failed: " + ShortMessage(result.Message), true, true);
                    break;
                }
                if (!File.Exists(outPath))
                {
                    SetCharacterPreviewStatus("Preview failed: no image was produced.", true, true);
                    break;
                }
                try
                {
                    var bytes = File.ReadAllBytes(outPath);
                    using var ms = new MemoryStream(bytes);
                    var bmp = new BitmapImage();
                    bmp.BeginInit();
                    bmp.CacheOption = BitmapCacheOption.OnLoad;
                    bmp.StreamSource = ms;
                    bmp.EndInit();
                    bmp.Freeze();
                    CharacterPreviewImage.Source = bmp;
                    SetCharacterPreviewStatus(null, false);
                }
                catch (Exception ex)
                {
                    SetCharacterPreviewStatus("Preview failed to load: " + ex.Message, true, true);
                }
                attempts++;
            } while (_previewQueued && attempts < 4);
        }
        finally
        {
            _previewBusy = false;
        }
        if (_previewQueued) ScheduleCharacterPreview(40);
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
