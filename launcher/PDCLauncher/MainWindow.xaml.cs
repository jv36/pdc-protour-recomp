using System.IO;
using System.Windows;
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
        SetupPanel.Visibility = LoginPanel.Visibility = AccountPanel.Visibility = Visibility.Collapsed;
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
            RecordText.Text = $"{_account.Wins}W / {_account.Losses}L";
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
        PassBox.Clear();
        ApplyView();
    }

    private void ShowLogin(string status)
    {
        _token = "";
        _account = null;
        _settings.Token = "";
        _settings.Save();
        _editingGameFiles = false;
        ApplyView(status);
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

    private void PlayButton_Click(object sender, RoutedEventArgs e)
    {
        if (_account == null) return;
        if (_gameDataPath == null || _gameExe == null) { _editingGameFiles = true; ApplyView(); return; }
        try
        {
            _settings.Server = ServerBox.Text.Trim();
            _settings.Save();
            // Refresh runtime binaries from the launcher payload when present (updates without
            // reinstalling the game files or touching the cache).
            if (!string.IsNullOrEmpty(_settings.InstallDir))
                GameInstaller.SyncPayload(_settings.InstallDir);
            var proc = GameLauncher.Launch(_account.Name, _account.Xuid, _settings.Server, _token, _gameExe, _gameDataPath);
            SetStatus(proc != null ? $"Launching game as {_account.Name}..." : "Could not launch game.");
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
            if (!string.IsNullOrEmpty(_settings.InstallDir))
                GameInstaller.SyncPayload(_settings.InstallDir);
            var proc = GameLauncher.LaunchOffline(_gameExe, _gameDataPath);
            SetStatus(proc != null ? "Launching game offline..." : "Could not launch game.");
        }
        catch (Exception ex)
        {
            SetStatus(ex.Message);
        }
    }
}
