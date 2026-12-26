using System.Windows;
using System.Windows.Input;
using PDCLauncher.Core;

namespace PDCLauncher;

public partial class MainWindow : Window
{
    private LauncherSettings _settings = new();
    private string _token = "";
    private AccountInfo? _account;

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
    }

    private void SetStatus(string text)
    {
        StatusText.Text = text;
        StatusText.Visibility = string.IsNullOrWhiteSpace(text) ? Visibility.Collapsed : Visibility.Visible;
    }

    private async Task InitializeAsync()
    {
        _settings = LauncherSettings.Load();
        ServerBox.Text = _settings.Server;
        UserBox.Text = _settings.LastUser;
        if (!string.IsNullOrEmpty(_settings.Token))
        {
            SetBusy(true);
            try
            {
                var client = new ServerClient(_settings.Server);
                var res = await client.TokenLoginAsync(_settings.Token);
                ShowAccount(res.Token, res.Account);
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
        if (_account == null) PassBox.Focus();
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

        NameText.Text = account.Name;
        RecordText.Text = $"{account.Wins}W / {account.Losses}L";
        LoginPanel.Visibility = Visibility.Collapsed;
        AccountPanel.Visibility = Visibility.Visible;
        PassBox.Clear();
        SetStatus("");
    }

    private void ShowLogin(string status)
    {
        _token = "";
        _account = null;
        _settings.Token = "";
        _settings.Save();
        AccountPanel.Visibility = Visibility.Collapsed;
        LoginPanel.Visibility = Visibility.Visible;
        SetStatus(status);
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
            NameText.Text = acc.Name;
            RecordText.Text = $"{acc.Wins}W / {acc.Losses}L";
            SetStatus("");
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
        try
        {
            _settings.Server = ServerBox.Text.Trim();
            _settings.Save();
            var proc = GameLauncher.Launch(_account.Name, _account.Xuid, _settings.Server, _token, _settings.GameExe);
            SetStatus(proc != null ? $"Launching game as {_account.Name}..." : "Could not launch game.");
        }
        catch (Exception ex)
        {
            SetStatus(ex.Message);
        }
    }

    private void PlayOfflineButton_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var proc = GameLauncher.LaunchOffline(_settings.GameExe);
            SetStatus(proc != null ? "Launching game offline..." : "Could not launch game.");
        }
        catch (Exception ex)
        {
            SetStatus(ex.Message);
        }
    }
}
