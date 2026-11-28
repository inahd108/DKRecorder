using System.Collections.Specialized;
using System.Reflection;
using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;

namespace DKRecorder.Views;

/// <summary>Settings sheet shown over any layout. Switching layout here rebuilds the window in the new skin.</summary>
public sealed partial class SettingsOverlay : UserControl
{
    public event EventHandler? CloseRequested;

    public SettingsOverlay()
    {
        InitializeComponent();
        AppVersionText.Text = $"DKRecorder {Assembly.GetExecutingAssembly().GetName().Version?.ToString(3)}";

        var current = LayoutManager.Current;
        PickStudio.IsChecked = current == UiLayout.Studio;
        PickFocus.IsChecked = current == UiLayout.Focus;
        PickConsole.IsChecked = current == UiLayout.Console;
        foreach (var pick in new[] { PickStudio, PickFocus, PickConsole })
        {
            pick.Checked += OnLayoutPicked;
        }

        BindChoice(new[] { CodecH264, CodecHevc }, UiSettings.Current.Codec, v =>
        {
            UiSettings.Current.Codec = v;
            _ = UiActions.ApplyEncoderSettingsAsync();
        });
        BindChoice(new[] { QualitySmall, QualityBalanced, QualityHigh, QualityMax }, UiSettings.Current.Quality, v =>
        {
            UiSettings.Current.Quality = v;
            _ = UiActions.ApplyEncoderSettingsAsync();
        });
        BindChoice(new[] { Replay30, Replay60, Replay120, Replay300 }, UiSettings.Current.ReplaySeconds.ToString(),
            v => _ = UiActions.SetReplayLengthAsync(int.Parse(v)));
        BindChoice(new[] { Bitrate3000, Bitrate4500, Bitrate6000, Bitrate8000 }, UiSettings.Current.StreamBitrate.ToString(),
            v => UiSettings.Current.StreamBitrate = int.Parse(v));
        BindChoice(new[] { ServiceTwitch, ServiceYouTube, ServiceCustom }, UiSettings.Current.StreamService, v =>
        {
            UiSettings.Current.StreamService = v;
            ShowStreamServer();
        });
        _loadingStream = true;
        StreamKeyBox.Password = SecretStore.Unprotect(UiSettings.Current.StreamKeyProtected);
        ShowStreamServer();
        _loadingStream = false;

        Loaded += async (_, _) =>
        {
            State.Adapters.CollectionChanged += OnAdaptersChanged;
            State.Audio.Inputs.CollectionChanged += OnAudioDevicesChanged;
            State.Audio.Outputs.CollectionChanged += OnAudioDevicesChanged;
            PopulateGpuChoices();
            PopulateAudioDevices();
            MultitrackSwitch.IsChecked = State.Audio.Multitrack;
            ReplaySwitch.IsChecked = State.ReplayActive;
            ReplayStartupSwitch.IsChecked = UiSettings.Current.ReplayOnStartup;
            AppAudioSwitch.IsChecked = State.Audio.App.Enabled;
            UpdateEngineDetails();
            // Focus the selected card, so keyboard users start there and no second card looks selected.
            var selected = current switch { UiLayout.Focus => PickFocus, UiLayout.Console => PickConsole, _ => PickStudio };
            selected.Focus(FocusState.Programmatic);

            // Headsets come and go: list what's plugged in now.
            if (State.IsConnected)
            {
                try
                {
                    await State.Audio.RefreshDevicesAsync();
                }
                catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
                {
                    AppLog.Warn($"Listing audio devices failed: {ex.Message}");
                }
            }
        };
        Unloaded += (_, _) =>
        {
            State.Adapters.CollectionChanged -= OnAdaptersChanged;
            State.Audio.Inputs.CollectionChanged -= OnAudioDevicesChanged;
            State.Audio.Outputs.CollectionChanged -= OnAudioDevicesChanged;
        };
    }

    private void OnMultitrackClick(object sender, RoutedEventArgs e) => State.Audio.SetMultitrack(MultitrackSwitch.IsChecked == true);

    private bool _loadingStream;

    /// <summary>Twitch and YouTube use fixed (encrypted) ingest addresses; Custom takes any rtmp(s):// address.</summary>
    private void ShowStreamServer()
    {
        var custom = UiSettings.Current.StreamService == "custom";
        _loadingStream = true;
        StreamServerBox.IsEnabled = custom;
        StreamServerBox.Text = custom ? UiSettings.Current.StreamCustomServer : State.StreamServer;
        _loadingStream = false;
        StreamKeyHint.Text = UiSettings.Current.StreamService switch
        {
            "youtube" => "Find it in YouTube Studio → Create → Go live → Stream → Stream key.",
            "custom" => "From your streaming server or service. The address starts with rtmp:// or rtmps://.",
            _ => "Find it on Twitch: Creator Dashboard → Settings → Stream → Primary stream key.",
        };
        State.RaiseStreamSettings();
    }

    private void OnStreamServerChanged(object sender, TextChangedEventArgs e)
    {
        if (_loadingStream || UiSettings.Current.StreamService != "custom")
        {
            return;
        }
        UiSettings.Current.StreamCustomServer = StreamServerBox.Text.Trim();
        UiSettings.Save();
        State.RaiseStreamSettings();
    }

    private void OnStreamKeyChanged(object sender, RoutedEventArgs e)
    {
        if (_loadingStream)
        {
            return;
        }
        UiSettings.Current.StreamKeyProtected = SecretStore.Protect(StreamKeyBox.Password.Trim());
        UiSettings.Save();
        State.RaiseStreamSettings();
    }

    private void OnReplayStartupClick(object sender, RoutedEventArgs e)
    {
        UiSettings.Current.ReplayOnStartup = ReplayStartupSwitch.IsChecked == true;
        UiSettings.Save();
    }

    private async void OnReplayClick(object sender, RoutedEventArgs e)
    {
        if (!await UiActions.SetReplayBufferAsync(ReplaySwitch.IsChecked == true))
        {
            ReplaySwitch.IsChecked = State.ReplayActive; // spring back
        }
    }
    private void OnAppAudioClick(object sender, RoutedEventArgs e) => State.Audio.App.SetEnabled(AppAudioSwitch.IsChecked == true);

    private void OnAudioDevicesChanged(object? sender, NotifyCollectionChangedEventArgs e) => PopulateAudioDevices();

    private void PopulateAudioDevices()
    {
        FillDevices(OutputDeviceList, State.Audio.Outputs, State.Audio.Desktop, "OutputDevice");
        FillDevices(InputDeviceList, State.Audio.Inputs, State.Audio.Mic, "InputDevice");
    }

    private static void FillDevices(StackPanel panel, IEnumerable<AudioDevice> devices, AudioSource source, string group)
    {
        panel.Children.Clear();
        var list = devices.ToList();
        var defaultName = list.FirstOrDefault(d => d.IsDefault)?.Name;
        Add(defaultName is null ? "Windows default" : $"Windows default ({defaultName})", "");
        foreach (var device in list)
        {
            Add(device.Name, device.Id);
        }
        if (source.DeviceId.Length > 0 && list.All(d => d.Id != source.DeviceId))
        {
            Add("Saved device (not connected)", source.DeviceId); // keep the choice visible until it returns
        }

        void Add(string label, string id)
        {
            var radio = new RadioButton
            {
                Content = label,
                GroupName = group,
                Tag = id,
                Style = (Style)Application.Current.Resources["DkRadioStyle"],
                IsChecked = id == source.DeviceId,
            };
            radio.Checked += (s, _) => source.SetDevice((string)((RadioButton)s).Tag);
            panel.Children.Add(radio);
        }
    }

    public AppState State => App.State;

    private void OnLayoutPicked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag } && Enum.TryParse<UiLayout>(tag, out var layout) &&
            layout != LayoutManager.Current)
        {
            // Rebuild after this event completes. The window then reopens settings in the new skin.
            DispatcherQueue.TryEnqueue(() => App.Window?.ShowLayout(layout, reopenSettings: true));
        }
    }

    /// <summary>Checks the radio whose Tag matches `current` and saves the setting when another is picked.</summary>
    private static void BindChoice(RadioButton[] radios, string current, Action<string> save)
    {
        foreach (var radio in radios)
        {
            radio.IsChecked = Equals(radio.Tag as string, current);
            radio.Checked += (s, _) =>
            {
                save((string)((RadioButton)s).Tag);
                UiSettings.Save();
            };
        }
    }

    private void OnAdaptersChanged(object? sender, NotifyCollectionChangedEventArgs e) => PopulateGpuChoices();

    private void PopulateGpuChoices()
    {
        PreviewGpuList.Children.Clear();
        AddGpuChoice("Automatic", null);
        foreach (var adapter in State.Adapters)
        {
            AddGpuChoice($"{adapter.Name} ({adapter.Kind.ToLowerInvariant()})", adapter.Luid);
        }
    }

    private void AddGpuChoice(string label, string? luid)
    {
        var radio = new RadioButton
        {
            Content = label,
            GroupName = "PreviewGpu",
            Tag = luid,
            Style = (Style)Application.Current.Resources["DkRadioStyle"],
            IsChecked = Equals(luid, State.PreviewAdapterLuid),
        };
        radio.Checked += (s, _) => State.PreviewAdapterLuid = ((RadioButton)s).Tag as string;
        PreviewGpuList.Children.Add(radio);
    }

    private void UpdateEngineDetails()
    {
        EngineDetails.Text = State.IsConnected
            ? $"Version {State.EngineVersion} · process {State.EnginePid} · keeps running when this window closes"
            : "The engine runs in the background and keeps recording when this window is closed.";
    }

    private async void OnRestartEngine(object sender, RoutedEventArgs e) => await State.RestartEngineAsync();
    private void OnOpenLogs(object sender, RoutedEventArgs e) => UiActions.OpenLogsFolder();
    private void OnClose(object sender, RoutedEventArgs e) => CloseRequested?.Invoke(this, EventArgs.Empty);
    private void OnScrimTapped(object sender, TappedRoutedEventArgs e) => CloseRequested?.Invoke(this, EventArgs.Empty);
}
