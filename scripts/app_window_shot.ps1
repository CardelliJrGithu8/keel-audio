# Captures a standalone app's real window: what no headless test can see - the window's real size and
# scale, the fonts' real metrics, and input that arrives outside the scene (docs/TESTING.md, "A real
# window"). The app starts on the null audio backend unless -RealDevices is given, so no sound card is
# opened. The script reads the title and the window menu's own commands, captures the client area,
# optionally chooses one of those commands (the settings sheet, say) and captures again, then closes the
# app. PrintWindow draws the client area even while the session is locked, at the display's real scale.
#
#   powershell -ExecutionPolicy Bypass -File scripts\app_window_shot.ps1 -Exe <app.exe> -Out <prefix>
#       [-MenuCommand "Audio and MIDI settings"] [-AppArgs "--input null:input"] [-RealDevices]
#
# Writes <prefix>-window.png, and <prefix>-command.png when a command was chosen. Prints the title, the
# menu's last commands with their check marks, and each capture's size. Exit 1 when no window appeared
# or the command is not in the menu. On 2026-09-25 this found three faults in the settings sheet that
# five headless tests had passed: lists squashed in a small window, a height guessed from the tests'
# nominal font metrics, and an editor tooltip left above the sheet.
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$MenuCommand = "",
    [string]$AppArgs = "",
    [int]$Seconds = 30,
    [switch]$RealDevices
)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class KeelWindowShot {
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr window, StringBuilder text, int count);
    [DllImport("user32.dll")] public static extern IntPtr GetSystemMenu(IntPtr window, bool revert);
    [DllImport("user32.dll")] public static extern int GetMenuItemCount(IntPtr menu);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetMenuString(IntPtr menu, uint item, StringBuilder text, int count, uint flags);
    [DllImport("user32.dll")] public static extern uint GetMenuItemID(IntPtr menu, int position);
    [DllImport("user32.dll")] public static extern uint GetMenuState(IntPtr menu, uint id, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr window, out Rect rect);
}
"@
# Per-monitor v2, so that the client rectangle and the capture are in the window's own device pixels.
[void][KeelWindowShot]::SetThreadDpiAwarenessContext([IntPtr](-4))

function Save-Client([IntPtr]$window, [string]$path) {
    $rect = New-Object KeelWindowShot+Rect
    [void][KeelWindowShot]::GetClientRect($window, [ref]$rect)
    $width = [Math]::Max(1, $rect.Right - $rect.Left)
    $height = [Math]::Max(1, $rect.Bottom - $rect.Top)
    $bitmap = New-Object System.Drawing.Bitmap $width, $height
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $dc = $graphics.GetHdc()
    $drawn = [KeelWindowShot]::PrintWindow($window, $dc, 3) # PW_CLIENTONLY | PW_RENDERFULLCONTENT
    $graphics.ReleaseHdc($dc)
    $graphics.Dispose()
    $bitmap.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    "captured $path ($width x $height, drawn $drawn)"
}

$arguments = "--seconds $Seconds"
if (-not $RealDevices) {
    $arguments = "--output null:output $arguments"
}
if ($AppArgs -ne "") {
    $arguments = "$arguments $AppArgs"
}
$process = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru
$window = [IntPtr]::Zero
for ($i = 0; $i -lt 150 -and $window -eq [IntPtr]::Zero; $i++) {
    Start-Sleep -Milliseconds 100
    $process.Refresh()
    $window = $process.MainWindowHandle
}
if ($window -eq [IntPtr]::Zero) {
    "no window appeared within 15 s"
    if (-not $process.HasExited) { $process.Kill() }
    exit 1
}
Start-Sleep -Milliseconds 1500 # the first frames, and the editor's first layout

$title = New-Object System.Text.StringBuilder 512
[void][KeelWindowShot]::GetWindowText($window, $title, 512)
"title: $($title.ToString())"
$menu = [KeelWindowShot]::GetSystemMenu($window, $false)
$count = [KeelWindowShot]::GetMenuItemCount($menu)
$commandId = 0
for ($i = [Math]::Max(0, $count - 4); $i -lt $count; $i++) {
    $text = New-Object System.Text.StringBuilder 256
    [void][KeelWindowShot]::GetMenuString($menu, [uint32]$i, $text, 256, 0x400) # MF_BYPOSITION
    $id = [KeelWindowShot]::GetMenuItemID($menu, $i)
    if ($text.Length -eq 0) { continue } # a separator
    $checked = ([KeelWindowShot]::GetMenuState($menu, $id, 0) -band 0x8) -ne 0 # MF_CHECKED
    "menu: '$($text.ToString())' (id 0x$('{0:X}' -f $id)$(if ($checked) { ', checked' }))"
    if ($MenuCommand -ne "" -and $text.ToString().StartsWith($MenuCommand)) { $commandId = $id }
}

Save-Client $window "$Out-window.png"
$status = 0
if ($MenuCommand -ne "") {
    if ($commandId -eq 0) {
        "no window-menu command starts with '$MenuCommand'"
        $status = 1
    } else {
        [void][KeelWindowShot]::PostMessage($window, 0x0112, [IntPtr]$commandId, [IntPtr]::Zero) # WM_SYSCOMMAND
        Start-Sleep -Milliseconds 1500
        Save-Client $window "$Out-command.png"
    }
}
[void][KeelWindowShot]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) # WM_CLOSE
if ($process.WaitForExit(10000)) {
    "the app exited with $($process.ExitCode)"
} else {
    "the app did not exit within 10 s; ended it"
    $process.Kill()
}
exit $status
