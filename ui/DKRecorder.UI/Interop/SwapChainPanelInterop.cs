using System.Runtime.InteropServices;
using Microsoft.UI.Xaml.Controls;
using WinRT;

namespace DKRecorder.Interop;

/// <summary>
/// Binds a DirectComposition surface handle from another process (the engine) to a SwapChainPanel.
/// Calls ISwapChainPanelNative2::SetSwapChainHandle through the vtable, which avoids built-in COM
/// interop and stays trimming/AOT friendly.
/// </summary>
internal static unsafe class SwapChainPanelInterop
{
    // WinUI 3's microsoft.ui.xaml.media.dxinterop.h (Windows App SDK). Not the UWP
    // windows.ui.xaml.media.dxinterop.h IID: WinUI 3 panels return E_NOINTERFACE for that one.
    private static readonly Guid IID_ISwapChainPanelNative2 = new("88fd8248-10da-4810-bb4c-010dd27faea9");

    // vtable: 0 QueryInterface, 1 AddRef, 2 Release, 3 SetSwapChain(IDXGISwapChain*), 4 SetSwapChainHandle(HANDLE)
    private const int SetSwapChainSlot = 3;
    private const int SetSwapChainHandleSlot = 4;

    public static void SetSwapChainHandle(SwapChainPanel panel, IntPtr surfaceHandle)
    {
        Invoke(panel, SetSwapChainHandleSlot, surfaceHandle);
    }

    /// <summary>Detaches whatever the panel currently shows.</summary>
    public static void Clear(SwapChainPanel panel)
    {
        try
        {
            Invoke(panel, SetSwapChainSlot, IntPtr.Zero);
        }
        catch (COMException)
        {
            // Nothing attached, or the panel is gone. Either way there's nothing to clear.
        }
    }

    private static void Invoke(SwapChainPanel panel, int slot, IntPtr argument)
    {
        var unknown = ((IWinRTObject)panel).NativeObject.ThisPtr;
        var iid = IID_ISwapChainPanelNative2;
        Marshal.ThrowExceptionForHR(Marshal.QueryInterface(unknown, in iid, out var native));
        try
        {
            var vtable = *(IntPtr**)native;
            var fn = (delegate* unmanaged[Stdcall]<IntPtr, IntPtr, int>)vtable[slot];
            Marshal.ThrowExceptionForHR(fn(native, argument));
        }
        finally
        {
            Marshal.Release(native);
        }
    }
}
