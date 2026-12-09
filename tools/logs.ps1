# Reads Windhawk logs (OutputDebugString) the way DebugView does, without a window.
# Prints the lines of one mod (or all [WH] lines with -All) and appends them to a file.
#
#   powershell -File tools/logs.ps1 [-Mod better-sound-panel] [-Out logs/shellhost.log] [-All]
#
# Run it from an elevated shell. Only one debug-output reader can run at a time: close DebugView and
# the log panel of the Windhawk editor first.

param(
    [string]$Mod = "better-sound-panel",
    [string]$Out = (Join-Path $PSScriptRoot "..\logs\shellhost.log"),
    [switch]$All
)

$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class DbWin {
    [StructLayout(LayoutKind.Sequential)]
    struct SECURITY_ATTRIBUTES { public int nLength; public IntPtr lpSecurityDescriptor; public bool bInheritHandle; }

    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool ConvertStringSecurityDescriptorToSecurityDescriptorW(string sddl, uint rev, out IntPtr sd, IntPtr size);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateEventW(ref SECURITY_ATTRIBUTES sa, bool manual, bool initial, string name);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFileMappingW(IntPtr file, ref SECURITY_ATTRIBUTES sa, uint protect, uint hi, uint lo, string name);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern IntPtr MapViewOfFile(IntPtr map, uint access, uint hi, uint lo, UIntPtr size);
    [DllImport("kernel32.dll")]
    static extern bool SetEvent(IntPtr h);
    [DllImport("kernel32.dll")]
    static extern uint WaitForSingleObject(IntPtr h, uint ms);

    static IntPtr bufferReady, dataReady, view;

    public static void Open() {
        // Everyone may write; low integrity processes too. Explorer is not elevated, this reader is.
        IntPtr sd;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW("D:(A;;GA;;;WD)S:(ML;;NW;;;LW)", 1, out sd, IntPtr.Zero))
            throw new Exception("SDDL " + Marshal.GetLastWin32Error());
        var sa = new SECURITY_ATTRIBUTES { nLength = Marshal.SizeOf(typeof(SECURITY_ATTRIBUTES)), lpSecurityDescriptor = sd };
        bufferReady = CreateEventW(ref sa, false, true, "DBWIN_BUFFER_READY");
        if (Marshal.GetLastWin32Error() == 183) throw new Exception("Another debug output reader is running (DebugView, Windhawk editor log)");
        dataReady = CreateEventW(ref sa, false, false, "DBWIN_DATA_READY");
        IntPtr map = CreateFileMappingW(new IntPtr(-1), ref sa, 4 /*PAGE_READWRITE*/, 0, 4096, "DBWIN_BUFFER");
        view = MapViewOfFile(map, 4 /*FILE_MAP_READ*/, 0, 0, new UIntPtr(4096));
        if (bufferReady == IntPtr.Zero || dataReady == IntPtr.Zero || view == IntPtr.Zero)
            throw new Exception("DBWIN objects " + Marshal.GetLastWin32Error());
    }

    // Returns null on timeout.
    public static string Next(uint timeoutMs, out int pid) {
        pid = 0;
        if (WaitForSingleObject(dataReady, timeoutMs) != 0) return null;
        pid = Marshal.ReadInt32(view);
        var bytes = new byte[4092];
        Marshal.Copy(view + 4, bytes, 0, bytes.Length);
        SetEvent(bufferReady);
        int n = Array.IndexOf(bytes, (byte)0);
        // OutputDebugStringW converts to the ANSI code page before writing the buffer.
        return Encoding.Default.GetString(bytes, 0, n < 0 ? bytes.Length : n).TrimEnd('\r', '\n');
    }
}
"@

New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
[DbWin]::Open()
Write-Host "Listening for $(if ($All) { '[WH] lines' } else { "[$Mod]" }) -> $Out"

$needle = if ($All) { "[WH]" } else { "[$Mod]" }
while ($true) {
    $procId = 0
    $line = [DbWin]::Next(1000, [ref]$procId)
    if ($null -eq $line -or -not $line.Contains($needle)) { continue }
    $stamped = "{0:HH:mm:ss.fff} {1,6} {2}" -f (Get-Date), $procId, $line
    Write-Host $stamped
    Add-Content -Path $Out -Value $stamped -Encoding utf8
}
