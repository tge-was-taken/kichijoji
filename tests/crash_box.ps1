# powershell -File crash_box.ps1 -Exe kichijoji.exe -LogDir DIR: runs the game in a window with --crash=abort, checks
# that it exits with code 3 and starts the crash screen (the same exe with --crash-screen=), whose (hidden) window exists; closes
# that window (Quit) and checks that the crash screen exits with code 0 and starts no game. Exit 0 when all hold.
param([string]$Exe, [string]$LogDir, [int]$Seconds = 60)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class Win {
  public delegate bool EnumProc(IntPtr window, IntPtr data);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr data);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint id);
  [DllImport("user32.dll")] public static extern int GetWindowTextLength(IntPtr window);
  // The process's top level window with a title; the crash screen runs with --hidden-windows, so none is visible.
  public static IntPtr FindWindow(uint pid) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((w, d) => { uint id; GetWindowThreadProcessId(w, out id); if (id == pid && GetWindowTextLength(w) > 0) { found = w; return false; } return true; }, IntPtr.Zero);
    return found;
  }
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);
}
"@
$name = [IO.Path]::GetFileNameWithoutExtension($Exe)
function Get-Games { Get-CimInstance Win32_Process -Filter "Name = '$name.exe'" }
$p = Start-Process -FilePath $Exe -ArgumentList "--hidden-windows", "--frames=600", "--crash=abort", "--log-dir=$LogDir" -PassThru -NoNewWindow
$null = $p.Handle
$status = 1
$screen = $null
$start = Get-Date
if (-not $p.WaitForExit($Seconds * 1000)) { "the game did not exit within $Seconds s" }
elseif ($p.ExitCode -ne 3) { "exit code $($p.ExitCode), expected 3" }
else {
    while (-not $screen -and ((Get-Date) - $start).TotalSeconds -lt $Seconds) {
        $screen = Get-Games | Where-Object { $_.CommandLine -like "*--crash-screen=*" } | Select-Object -First 1
        if (-not $screen) { Start-Sleep -Milliseconds 200 }
    }
    if (-not $screen) { "no crash screen process within $Seconds s" }
    else {
        $s = Get-Process -Id $screen.ProcessId
        $null = $s.Handle
        $window = [IntPtr]::Zero
        while ($window -eq [IntPtr]::Zero -and -not $s.HasExited -and ((Get-Date) - $start).TotalSeconds -lt $Seconds) {
            Start-Sleep -Milliseconds 200
            $window = [Win]::FindWindow([uint32]$s.Id)
        }
        if ($window -eq [IntPtr]::Zero) {
            "no crash screen window within $Seconds s (exited: $($s.HasExited))"
        } else {
            [void][Win]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)    # WM_CLOSE
            if (-not $s.WaitForExit(10000)) { "crash screen still running 10 s after its window closed" }
            elseif ($s.ExitCode -ne 0) { "crash screen exit code $($s.ExitCode), expected 0" }
            elseif (Get-Games | Where-Object { $_.CommandLine -like "*--load-autosave*" }) { "Quit started the game" }
            else { "exit 3, crash screen shown, Quit ends it"; $status = 0 }
        }
        if (-not $s.HasExited) { taskkill /PID $s.Id /F | Out-Null }
    }
}
if (-not $p.HasExited) { taskkill /PID $p.Id /F | Out-Null }
exit $status
