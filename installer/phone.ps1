# Runs on the PC: talks to the phone's Windows over "Files over USB", the way the Explorer does. Used by the tab "Update" of the installer window.
#   phone.ps1 -Read <file>              saves what the phone says about itself (apps\f6files\PhoneInfo.cs). Waits up to -Wait seconds until the files are shown
#   phone.ps1 -Send <kit> -Read <file>  sends the small kit, tells what to do on the phone, and waits until the phone has restarted and reports this kit's version
#   phone.ps1 -Follow <kit> -Read <file>   after install.ps1 -Repair: says what the phone is doing until its result is there. While the drivers are off the phone cannot talk to the PC,
#                                       so its coming and going on USB is all there is to see until Windows runs with the new ones
#                                       -Update: the same after install.ps1 -Update
# Ends with 0 when it worked. Lines with "NOW:" are for the person at the phone.
param([Parameter(Mandatory)][string]$Read, [string]$Send, [string]$Follow, [switch]$Update, [int]$Wait = 90, [int]$Minutes = 30)
$ErrorActionPreference = 'Stop'; $shell = New-Object -ComObject Shell.Application; $quiet = 0x614      # no progress window, yes to all, no questions
function Get-Phone { $shell.NameSpace(17).Items() | Where-Object { $_.Name -eq 'Poco F6' -and -not $_.IsFileSystem } | Select-Object -First 1 }
# The Explorer leaves out the endings it knows ("phone" instead of "phone.json"), depending on its settings
function Test-Name([string]$shown, [string]$name) { $shown -like $name -or $shown -eq [IO.Path]::GetFileNameWithoutExtension($name) }
function Get-Inside($item, [string[]]$path) { foreach ($n in $path) { if (-not $item) { return }; $item = @($item.GetFolder.Items()) | Where-Object { Test-Name $_.Name $n } | Select-Object -First 1 }; $item }
# Reads a small file on the phone directly. A copy by the Explorer would do too, but when the phone restarts in the middle of it, the Explorer shows an error window, whatever it is told
Add-Type -TypeDefinition @"
using System; using System.IO; using System.Runtime.InteropServices; using System.Runtime.InteropServices.ComTypes;
public static class PhoneFile {
    [ComImport, Guid("43826d1e-e718-42ee-bc55-a1e261c37bfe"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellItem { [PreserveSig] int BindToHandler(IBindCtx c, [In] ref Guid how, [In] ref Guid i, [MarshalAs(UnmanagedType.Interface)] out object o); }
    [DllImport("shell32.dll", PreserveSig = false)] static extern void SHGetIDListFromObject([MarshalAs(UnmanagedType.IUnknown)] object u, out IntPtr p);
    [DllImport("shell32.dll", PreserveSig = false)] static extern void SHCreateItemFromIDList(IntPtr p, [In] ref Guid i, [MarshalAs(UnmanagedType.Interface)] out object o);
    public static byte[] Read(object folderItem) {
        Guid item = new Guid("43826d1e-e718-42ee-bc55-a1e261c37bfe"), how = new Guid("1cebb3ab-7c10-499a-a417-92ca16c4cb83"), stream = new Guid("0000000c-0000-0000-C000-000000000046");      // BHID_Stream, IStream
        object o = null, s = null; IntPtr p = IntPtr.Zero, n = Marshal.AllocCoTaskMem(4);
        try {
            SHGetIDListFromObject(folderItem, out p); SHCreateItemFromIDList(p, ref item, out o); int r = ((IShellItem)o).BindToHandler(null, ref how, ref stream, out s); if (r < 0) Marshal.ThrowExceptionForHR(r);
            MemoryStream m = new MemoryStream(); byte[] b = new byte[65536];
            while (true) { Marshal.WriteInt32(n, 0); ((IStream)s).Read(b, b.Length, n); int k = Marshal.ReadInt32(n); if (k <= 0) return m.ToArray(); m.Write(b, 0, k); if (m.Length > 1 << 20) throw new IOException("the report is too long"); }
        } finally { if (p != IntPtr.Zero) Marshal.FreeCoTaskMem(p); Marshal.FreeCoTaskMem(n); if (s != null) Marshal.ReleaseComObject(s); if (o != null) Marshal.ReleaseComObject(o); }
    }
}
"@
function Get-Report {      # $null: the phone shows nothing (yet), or went away in the middle
    $t = try { $f = Get-Inside (Get-Phone) 'Drive ?', 'Users', 'Public', 'F6WoA', 'phone.json'; if ($f) { [Text.Encoding]::UTF8.GetString([PhoneFile]::Read($f)) | ConvertFrom-Json } } catch { $null }
    if ($t.format -eq 1) { [IO.File]::WriteAllText($Read, ($t | ConvertTo-Json)); $t }
}
# connected, with the files shown? An old file transfer program shows them, but does not know the report yet
function Wait-Files([int]$seconds) {
    $until = (Get-Date).AddSeconds($seconds); $said = ''
    while ($true) {
        $p = Get-Phone; $open = try { [bool](Get-Inside $p 'My files') } catch { $false }; if ($open) { return $true }; if ((Get-Date) -gt $until) { return $false }
        $m = if ($p) { 'NOW: Tap "Show files" on the phone. No question there? Unplug the cable and plug it in again.' } else { 'NOW: Connect the phone with the USB cable, with Windows running on it and unlocked.' }; if ($m -ne $said) { Write-Host $m; $said = $m }; Start-Sleep 1
    }
}
if (Test-Path $Read) { Remove-Item -LiteralPath $Read -Force }
if ($Follow) {
    $want = ([IO.File]::ReadAllText("$Follow\setup\packages.json") | ConvertFrom-Json).project; $t0 = Get-Date; function Get-Age { $s = [int]((Get-Date) - $t0).TotalSeconds; "$([math]::Floor($s / 60)):$('{0:00}' -f ($s % 60))" }
    function Test-Usb { @(Get-CimInstance Win32_PnPEntity -Filter "DeviceID LIKE 'USB\\VID[_]1209&PID[_]000%' AND Present = TRUE" -ErrorAction SilentlyContinue).Count -gt 0 }
    if ($Update) { Write-Host 'NOW: Hold Power for about 10 seconds until the phone restarts, then let go. The rest runs by itself.' }
    $on = $false; $ever = $false; $said = ''; $tick = 0; "$(Get-Age)  the phone puts the drivers in and restarts once$(if (-not $Update) { ' or twice' }). Its own screen shows each step; it can talk to the PC again only at the end"
    while (((Get-Date) - $t0).TotalMinutes -lt $Minutes) {
        Start-Sleep 2; $now = Test-Usb; if ($now -ne $on) { $on = $now; if ($on) { $ever = $true; "$(Get-Age)  the phone is connected again: Windows runs with the new drivers" } else { $said = ''; "$(Get-Age)  the phone restarts" } }
        $min = [int][math]::Floor(((Get-Date) - $t0).TotalMinutes); if ($min -gt $tick) { $tick = $min; if (-not $on) { "$(Get-Age)  still working on the phone" }; if ($min -eq 15 -and -not $ever) { Write-Host 'NOW: This takes longer than it should. What does the phone''s screen say?' } }
        if (-not $on) { continue }
        $p = Get-Phone; $open = try { [bool](Get-Inside $p 'My files') } catch { $false }; if (-not $open) { if ($said -ne 'ask') { $said = 'ask'; Write-Host 'NOW: Unlock the phone and tap "Show files", so that the result can be read.' }; continue }
        $r = Get-Report; if (-not $r) { continue }
        if ($r.update -like 'stopped*') { "STOP: the phone did not finish the $(if ($Update) { 'update' } else { 'repair' }): $($r.update)"; exit 1 }
        if ($r.project -eq $want -and $r.update -like 'done*') { if ($r.update -ne 'done') { "STOP: $(if ($Update) { 'updated' } else { 'repaired' }), but the check on the phone says: $($r.update). Look at C:\f6woa\update.log there."; exit 1 }; "$(if ($Update) { 'UPDATED' } else { 'REPAIRED' }): the phone has version $want, everything right."; exit 0 }
        if ($said -ne 'check') { $said = 'check'; Write-Host 'NOW: The phone checks itself, this takes about two minutes. Leave it on.' }
    }
    "STOP: no result after $Minutes minutes. Look at the phone; its log is C:\f6woa\update.log."; exit 1
}
if (-not (Wait-Files $Wait)) { 'STOP: the phone does not show its files.'; exit 1 }; 'phone found'
if (-not $Send) {
    for ($i = 0; $i -lt 8; $i++) { $r = Get-Report; if ($r) { break }; Start-Sleep 1 }
    if ($r) { "The phone has version $(if ($r.project) { $r.project } else { 'unknown (older than 2027.1.2)' }), $(@($r.drivers.PSObject.Properties).Count) driver packages." } else { [IO.File]::WriteAllText($Read, '{"format":0}'); 'The phone cannot say yet what it has: its file transfer program is older than 2027.1.2. An update brings everything, and the phone itself leaves out what it has already.' }
    exit 0
}

$want = ([IO.File]::ReadAllText("$Send\setup\packages.json") | ConvertFrom-Json).project; $zip = "$Send.zip"; $side = "$Send.files"; foreach ($f in $zip, $side) { if (Test-Path $f) { Remove-Item -LiteralPath $f -Recurse -Force } }
Add-Type -AssemblyName System.IO.Compression.FileSystem; [IO.Compression.ZipFile]::CreateFromDirectory($Send, $zip, 'Fastest', $false)
try {
    New-Item -ItemType Directory $side | Out-Null; Move-Item -LiteralPath $zip "$side\package.zip"; Copy-Item "$Send\setup\update.ps1" "$side\install.ps1"; [IO.File]::WriteAllText("$side\checksum.txt", (Get-FileHash "$side\package.zip").Hash)
    [IO.File]::WriteAllLines("$side\UPDATE.cmd", @('@echo off', 'rem Installs the update that the PC has put here. Windows asks for permission.', 'set F6U=%~dp0install.ps1', 'powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command "Start-Process powershell.exe -Verb RunAs -ArgumentList (''-NoProfile -ExecutionPolicy Bypass -File \"'' + $env:F6U + ''\"'')"'))
    $load = Get-Inside (Get-Phone) 'My files', 'Downloads'; if (-not $load) { 'STOP: the phone shows no folder "Downloads".'; exit 1 }
    # a new folder each time: on a phone the Explorer asks before it overwrites, whatever it is told. The phone deletes all of them after the update
    $mine = (Get-FileHash "$side\package.zip").Hash.Substring(0, 12); $name = "F6_update_$($mine.Substring(0, 4))"; $load.GetFolder.NewFolder($name); for ($i = 0; $i -lt 20; $i++) { $to = Get-Inside (Get-Phone) 'My files', 'Downloads', $name; if ($to) { break }; Start-Sleep -Milliseconds 500 }; if (-not $to) { 'STOP: the folder could not be made on the phone.'; exit 1 }
    "sending $([math]::Max(1, [math]::Round((Get-Item "$side\package.zip").Length / 1MB))) MB ..."; $to = $to.GetFolder
    # the phone asks as soon as UPDATE.cmd is there, so that one comes last. Whether the large file is complete, the phone finds out by its checksum
    foreach ($n in 'package.zip', 'checksum.txt', 'install.ps1', 'UPDATE.cmd') { $lost = 'STOP: the phone went away while the update was being sent. Nothing was installed. Connect it again and try once more.'; try { $to.CopyHere("$side\$n", $quiet) } catch { if (-not (Get-Phone)) { $lost; exit 1 }; throw }
        for ($i = 0; $i -lt 240; $i++) { Start-Sleep -Milliseconds 500; if (-not (Get-Phone)) { $lost; exit 1 }; $there = try { @($to.Items()) | Where-Object { Test-Name $_.Name $n } } catch { $null }; if ($there) { break } } }
    'sent'; Write-Host ('NOW: On the phone tap "Install now", then "Yes". No question there? Open Downloads, ' + $name + ' and start UPDATE there. The phone restarts once: then unlock it and tap "Show files" again. The result comes about two minutes later.')
    $until = (Get-Date).AddMinutes($Minutes); $gone = $false; $said = ''
    while ((Get-Date) -lt $until) {
        Start-Sleep 3; $p = Get-Phone
        if (-not $p) { if (-not $gone) { $gone = $true; 'the phone is restarting' }; $said = ''; continue }
        $open = try { [bool](Get-Inside $p 'My files') } catch { $false }; if (-not $open) { if ($gone -and $said -ne 'ask') { $said = 'ask'; Write-Host 'NOW: The phone is back. Unlock it and tap "Show files" once more, so that the result can be read.' }; continue }
        $r = Get-Report; if (-not $r) { continue }
        if ($r.package -ne $mine) { continue }      # not started yet, or the result of an earlier update
        if ($r.update -like 'stopped*') { "STOP: the phone did not finish the update: $($r.update)"; exit 1 }
        if ($r.project -eq $want -and $r.update -like 'done*') { if ($r.update -ne 'done') { "STOP: updated, but the check on the phone says: $($r.update). Look at C:\f6woa\update.log there."; exit 1 }; "UPDATED: the phone has version $want, everything right."; exit 0 }
        if ($gone -and $said -ne 'check') { $said = 'check'; Write-Host 'NOW: The phone checks itself, this takes about two minutes. Leave it on.' }
    }
    "STOP: no result after $Minutes minutes. Look at the phone, then press `"Look at the phone`"."; exit 1
} finally { foreach ($f in $zip, $side) { if (Test-Path $f) { Remove-Item -LiteralPath $f -Recurse -Force -ErrorAction SilentlyContinue } } }      # it holds keys of this phone
