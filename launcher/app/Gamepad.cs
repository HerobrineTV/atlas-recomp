using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Threading;
using Avalonia.VisualTree;

namespace AtlasRecomp;

/// <summary>
/// The launcher with a controller: the pad is read with SDL3 (the library the game uses; build\bin or deps\SDL3-*), or
/// with XInput when SDL3 is not there. Its buttons become the keys the window already understands:
///   stick / d-pad up, down  -> Shift+Tab, Tab (the previous / next control)
///   stick / d-pad left, right -> Left, Right (sliders, choices, lists)
///   A (bottom button) -> Enter (press the button, switch the switch, open the list)
///   B (right button)  -> Escape (close the dialog or the open list)
///   LB / RB           -> the previous / next page at the top
/// Only while the launcher window is the active one: a game in front gets the pad to itself.
/// </summary>
public partial class MainWindow
{
    DispatcherTimer? padTimer;
    IntPtr sdlGamepad;
    bool sdlOk, xinputOk = OperatingSystem.IsWindows();      // XInput is Windows only
    readonly bool[] padHeld = new bool[8];
    readonly long[] padNext = new long[8];

    // the eight inputs: 0 up, 1 down, 2 left, 3 right, 4 A, 5 B, 6 LB, 7 RB
    void StartGamepad()
    {
        sdlOk = TryLoadSdl();
        padTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(16) };
        padTimer.Tick += (_, _) => PollPad();
        padTimer.Start();
    }

    bool TryLoadSdl()
    {
        try
        {
            var dll = !OperatingSystem.IsWindows() ? null : new[] { Path.Combine(Repo, "build", "bin", "SDL3.dll") }
                .Concat(Directory.Exists(Path.Combine(Repo, "deps")) ? Directory.GetDirectories(Path.Combine(Repo, "deps"), "SDL3-*").Select(d => Path.Combine(d, "lib", "x64", "SDL3.dll")) : [])
                .FirstOrDefault(File.Exists);
            IntPtr h = IntPtr.Zero;
            if (dll != null ? !NativeLibrary.TryLoad(dll, out h)
                : OperatingSystem.IsWindows() || !LinuxSdl().Any(l => NativeLibrary.TryLoad(l, out h)))
                return false;
            Sdl.Bind(h);
            Sdl.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");      // read it ourselves; only used while we are active
            return Sdl.Init(0x2000 /* SDL_INIT_GAMEPAD */);
        }
        catch { return false; }
    }

    /// Linux: the system's SDL3 (package libsdl3 / SDL3), else the one Steam brings (SteamOS).
    static IEnumerable<string> LinuxSdl()
    {
        yield return "libSDL3.so.0";
        yield return "libSDL3.so";
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        foreach (var root in new[] { ".local/share/Steam", ".steam/root", ".steam/steam" })
        {
            var lib = Path.Combine(home, root, "ubuntu12_64", "libSDL3.so.0");
            if (File.Exists(lib)) yield return lib;
        }
    }

    void PollPad()
    {
        if (!IsActive) { Array.Clear(padHeld); return; }
        var now = Environment.TickCount64;
        var st = new bool[8];
        if (!ReadSdl(st) && !ReadXInput(st)) return;
        for (int i = 0; i < 8; i++)
        {
            if (!st[i]) { padHeld[i] = false; continue; }
            bool repeats = i <= 3;                          // directions repeat while held
            if (!padHeld[i]) { padHeld[i] = true; padNext[i] = now + 380; PadPress(i); }
            else if (repeats && now >= padNext[i]) { padNext[i] = now + 110; PadPress(i); }
        }
    }

    bool ReadSdl(bool[] st)
    {
        if (!sdlOk) return false;
        try
        {
            Sdl.UpdateGamepads();
            if (sdlGamepad == IntPtr.Zero || !Sdl.GamepadConnected(sdlGamepad))
            {
                sdlGamepad = IntPtr.Zero;
                var ids = Sdl.GetGamepads(out int n);
                if (ids != IntPtr.Zero)
                {
                    if (n > 0) sdlGamepad = Sdl.OpenGamepad((uint)Marshal.ReadInt32(ids));
                    Sdl.Free(ids);
                }
                if (sdlGamepad == IntPtr.Zero) return false;
            }
            short lx = Sdl.Axis(sdlGamepad, 0), ly = Sdl.Axis(sdlGamepad, 1);
            st[0] = Sdl.Button(sdlGamepad, 11) || ly < -16000;
            st[1] = Sdl.Button(sdlGamepad, 12) || ly > 16000;
            st[2] = Sdl.Button(sdlGamepad, 13) || lx < -16000;
            st[3] = Sdl.Button(sdlGamepad, 14) || lx > 16000;
            st[4] = Sdl.Button(sdlGamepad, 0);              // south: A on an Xbox pad, B on a Nintendo layout (its position counts)
            st[5] = Sdl.Button(sdlGamepad, 1);              // east
            st[6] = Sdl.Button(sdlGamepad, 9);
            st[7] = Sdl.Button(sdlGamepad, 10);
            return true;
        }
        catch { sdlOk = false; return false; }
    }

    bool ReadXInput(bool[] st)
    {
        if (!xinputOk) return false;
        try
        {
            for (uint i = 0; i < 4; i++)
            {
                if (XInput.GetState(i, out var s) != 0) continue;
                var b = s.Gamepad.Buttons;
                st[0] = (b & 0x0001) != 0 || s.Gamepad.ThumbLY > 16000;
                st[1] = (b & 0x0002) != 0 || s.Gamepad.ThumbLY < -16000;
                st[2] = (b & 0x0004) != 0 || s.Gamepad.ThumbLX < -16000;
                st[3] = (b & 0x0008) != 0 || s.Gamepad.ThumbLX > 16000;
                st[4] = (b & 0x1000) != 0;
                st[5] = (b & 0x2000) != 0;
                st[6] = (b & 0x0100) != 0;
                st[7] = (b & 0x0200) != 0;
                return true;
            }
        }
        catch { xinputOk = false; }
        return false;
    }

    void PadPress(int what)
    {
        var focused = FocusManager?.GetFocusedElement() as Control;
        switch (what)
        {
            case 0: MoveFocus(-1); break;
            case 1: MoveFocus(1); break;
            case 2: if (WantsArrows(focused)) SendKey(Key.Left); else MoveFocus(-1); break;
            case 3: if (WantsArrows(focused)) SendKey(Key.Right); else MoveFocus(1); break;
            case 4:
                if (focused is ComboBox cb) cb.IsDropDownOpen = !cb.IsDropDownOpen;
                else if (focused is ToggleSwitch ts) ts.IsChecked = !(ts.IsChecked ?? false);
                else if (focused is Button b && b.IsEffectivelyEnabled) b.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                else SendKey(Key.Enter);
                break;
            case 5:
                if (focused is ComboBox { IsDropDownOpen: true } open) open.IsDropDownOpen = false;
                else if (overlay.IsVisible) CloseModal();
                else SendKey(Key.Escape);
                break;
            case 6: NavStep(-1); break;
            case 7: NavStep(1); break;
        }
    }

    /// <summary>Controls that use left / right themselves (a slider, a list, a text field); elsewhere they move on.</summary>
    static bool WantsArrows(Control? c) => c is Slider or ComboBox or TextBox or ListBox;

    /// <summary>The next / previous control of the open dialog, else of the top bar and the page: in the order they are
    /// laid out, only what can be seen and used (not the window's own hidden caption buttons).</summary>
    void MoveFocus(int dir)
    {
        Visual scope = overlay.IsVisible ? overlay : root;
        var list = scope.GetVisualDescendants().OfType<Control>().Where(c =>
            c.Focusable && c.IsTabStop && c.IsEffectivelyVisible && c.IsEffectivelyEnabled && c.Bounds.Width > 2 && c.Bounds.Height > 2
            && c is not ScrollViewer && !c.GetVisualAncestors().Any(a => a.GetType().Name is "CaptionButtons" or "TitleBar")).ToList();
        if (list.Count == 0) return;
        var cur = FocusManager?.GetFocusedElement() as Control;
        int i = cur == null ? -1 : list.IndexOf(cur);
        if (i < 0)                                   // focus in nothing of this scope: start at the page's first control
            i = dir > 0 ? Math.Max(-1, list.FindIndex(c => c.GetVisualAncestors().Contains(pageHost)) - 1) : list.Count;
        var next = list[((i + dir) % list.Count + list.Count) % list.Count];
        next.Focus(NavigationMethod.Tab);
        next.BringIntoView();
    }

    /// <summary>LB / RB: the page left or right of this one at the top (not while a dialog is open).</summary>
    void NavStep(int dir)
    {
        if (overlay.IsVisible || !tabs.IsVisible) return;
        var ids = tabs.Children.OfType<Button>().Select(b => b.Tag as string).Where(t => t != null).ToList();
        int i = ids.IndexOf(page);
        if (i < 0 || ids.Count == 0) return;
        Nav(ids[(i + dir + ids.Count) % ids.Count]!);
    }

    /// <summary>A key press as if typed, to the focused control (the window's own navigation sees it bubble up).</summary>
    void SendKey(Key key, KeyModifiers mods = KeyModifiers.None)
    {
        var target = FocusManager?.GetFocusedElement() as Interactive ?? this;
        target.RaiseEvent(new KeyEventArgs { RoutedEvent = KeyDownEvent, Key = key, KeyModifiers = mods, Source = target });
        target.RaiseEvent(new KeyEventArgs { RoutedEvent = KeyUpEvent, Key = key, KeyModifiers = mods, Source = target });
    }

    static class Sdl
    {
        delegate bool InitFn(uint flags);
        delegate bool SetHintFn([MarshalAs(UnmanagedType.LPUTF8Str)] string name, [MarshalAs(UnmanagedType.LPUTF8Str)] string value);
        delegate void VoidFn();
        delegate IntPtr GetGamepadsFn(out int count);
        delegate IntPtr OpenFn(uint id);
        delegate bool ConnFn(IntPtr pad);
        delegate bool ButtonFn(IntPtr pad, int button);
        delegate short AxisFn(IntPtr pad, int axis);
        delegate void FreeFn(IntPtr p);
        static InitFn? init; static SetHintFn? hint; static VoidFn? update; static GetGamepadsFn? list; static OpenFn? open;
        static ConnFn? conn; static ButtonFn? button; static AxisFn? axis; static FreeFn? free;

        static T F<T>(IntPtr lib, string name) where T : Delegate => Marshal.GetDelegateForFunctionPointer<T>(NativeLibrary.GetExport(lib, name));

        public static void Bind(IntPtr lib)
        {
            init = F<InitFn>(lib, "SDL_Init"); hint = F<SetHintFn>(lib, "SDL_SetHint"); update = F<VoidFn>(lib, "SDL_UpdateGamepads");
            list = F<GetGamepadsFn>(lib, "SDL_GetGamepads"); open = F<OpenFn>(lib, "SDL_OpenGamepad"); conn = F<ConnFn>(lib, "SDL_GamepadConnected");
            button = F<ButtonFn>(lib, "SDL_GetGamepadButton"); axis = F<AxisFn>(lib, "SDL_GetGamepadAxis"); free = F<FreeFn>(lib, "SDL_free");
        }
        public static bool Init(uint f) => init!(f);
        public static void SetHint(string n, string v) => hint!(n, v);
        public static void UpdateGamepads() => update!();
        public static IntPtr GetGamepads(out int n) => list!(out n);
        public static IntPtr OpenGamepad(uint id) => open!(id);
        public static bool GamepadConnected(IntPtr p) => conn!(p);
        public static bool Button(IntPtr p, int b) => button!(p, b);
        public static short Axis(IntPtr p, int a) => axis!(p, a);
        public static void Free(IntPtr p) => free!(p);
    }

    static class XInput
    {
        [StructLayout(LayoutKind.Sequential)]
        public struct Pad { public ushort Buttons; public byte LT, RT; public short ThumbLX, ThumbLY, ThumbRX, ThumbRY; }
        [StructLayout(LayoutKind.Sequential)]
        public struct State { public uint Packet; public Pad Gamepad; }
        [DllImport("xinput1_4.dll", EntryPoint = "XInputGetState")]
        public static extern uint GetState(uint index, out State state);
    }
}
