using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DKRecorder.Views;

/// <summary>Recordings in Videos\DKRecorder, shared by every layout.</summary>
public sealed partial class LibraryView : UserControl
{
    public LibraryView()
    {
        InitializeComponent();
        Loaded += (_, _) =>
        {
            State.RefreshLibrary();
            UpdateEmpty();
        };
    }

    public AppState State => App.State;

    public string FolderText => Library.Folder;

    private void UpdateEmpty() => Empty.Visibility = State.Recordings.Count == 0 ? Visibility.Visible : Visibility.Collapsed;

    private void OnRefresh(object sender, RoutedEventArgs e)
    {
        State.RefreshLibrary();
        UpdateEmpty();
    }

    private void OnOpenFolder(object sender, RoutedEventArgs e) => UiActions.OpenRecordingsFolder();

    private void OnOpenItem(object sender, RoutedEventArgs e)
    {
        if (sender is Button { Tag: string path })
        {
            App.Window?.OpenClip(path);
        }
    }
}
