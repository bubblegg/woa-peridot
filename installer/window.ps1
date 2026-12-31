# The installer window (started by Install.cmd). It only collects answers and runs the same scripts that docs\INSTALL.md describes, one step after the other.
#   -Settings <file>   where the answers are kept        -Pictures <folder>   for tests: saves a picture of every page and closes
param([string]$Settings, [string]$Pictures)
$ErrorActionPreference = 'Stop'; Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Windows.Forms
$repo = Split-Path $PSScriptRoot; $work = "$repo\work"; New-Item -ItemType Directory -Force $work | Out-Null; if (-not $Settings) { $Settings = "$work\installer.json" }
$S = @{ Tools = ''; Backup = ''; Iso = ''; Kit = ''; Country = ''; Done = @() }
if (Test-Path $Settings) { $j = [IO.File]::ReadAllText($Settings) | ConvertFrom-Json; foreach ($k in @($S.Keys)) { if ($null -ne $j.$k) { $S[$k] = $j.$k } }; $S.Done = @($S.Done) }
if (-not $S.Country) { $S.Country = "$((Get-ItemProperty 'HKCU:\Control Panel\International\Geo' -ErrorAction SilentlyContinue).Name)" }
if ($S.Country -notmatch '^[A-Z]{2}$') { $S.Country = (New-Object Globalization.RegionInfo (Get-Culture).Name).TwoLetterISORegionName }
if (-not $S.Tools) { $S.Tools = "$work\platform-tools" }; if (-not $S.Backup) { $S.Backup = "$repo\backup" }      # prepare.ps1 puts the tools there
function Save-Settings { [IO.File]::WriteAllText($Settings, ($S | ConvertTo-Json)) }
$py = "$work\python\python.exe"; function Get-Tool([string]$n) { foreach ($e in '.exe', '.cmd') { if ($S.Tools -and (Test-Path "$($S.Tools)\$n$e")) { return "$($S.Tools)\$n$e" } } }

[xml]$x = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" Title="Windows on the Poco F6" Width="1040" Height="740" MinWidth="900" MinHeight="640" WindowStartupLocation="CenterScreen" Background="#15181D" Foreground="#E9EDF2" FontFamily="Segoe UI" FontSize="14" UseLayoutRounding="True">
<Window.Resources>
 <Style TargetType="Button"><Setter Property="Foreground" Value="White"/><Setter Property="Background" Value="#2F6FED"/><Setter Property="Padding" Value="18,9"/><Setter Property="Margin" Value="0,0,10,0"/><Setter Property="FontWeight" Value="SemiBold"/><Setter Property="Cursor" Value="Hand"/>
  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Border x:Name="b" Background="{TemplateBinding Background}" CornerRadius="6" Padding="{TemplateBinding Padding}"><ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/></Border>
   <ControlTemplate.Triggers><Trigger Property="IsMouseOver" Value="True"><Setter TargetName="b" Property="Opacity" Value="0.85"/></Trigger><Trigger Property="IsKeyboardFocused" Value="True"><Setter TargetName="b" Property="BorderBrush" Value="White"/><Setter TargetName="b" Property="BorderThickness" Value="2"/></Trigger><Trigger Property="IsEnabled" Value="False"><Setter TargetName="b" Property="Opacity" Value="0.35"/></Trigger></ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter></Style>
 <Style x:Key="Quiet" TargetType="Button" BasedOn="{StaticResource {x:Type Button}}"><Setter Property="Background" Value="#343B46"/></Style>
 <Style TargetType="TextBox"><Setter Property="Background" Value="#20252D"/><Setter Property="Foreground" Value="#E9EDF2"/><Setter Property="CaretBrush" Value="White"/><Setter Property="BorderBrush" Value="#465061"/><Setter Property="Padding" Value="8,6"/></Style>
 <Style TargetType="RadioButton"><Setter Property="Foreground" Value="#E9EDF2"/><Setter Property="Margin" Value="0,0,0,10"/><Setter Property="VerticalContentAlignment" Value="Center"/><Setter Property="FontSize" Value="15"/></Style>
</Window.Resources>
<Grid><Grid.ColumnDefinitions><ColumnDefinition Width="270"/><ColumnDefinition/></Grid.ColumnDefinitions>
 <Border Background="#1B1F26" Padding="18"><DockPanel>
  <TextBlock DockPanel.Dock="Top" Text="Poco F6" FontSize="24" FontWeight="Bold"/><TextBlock DockPanel.Dock="Top" Text="Windows 11 installer" Foreground="#AEB8C6" Margin="0,0,0,18"/>
  <Border DockPanel.Dock="Bottom" Background="#262C36" CornerRadius="6" Padding="12"><StackPanel><TextBlock Text="Phone" Foreground="#AEB8C6" FontSize="12"/><TextBlock x:Name="Phone" Text="looking ..." FontWeight="SemiBold" TextWrapping="Wrap"/></StackPanel></Border>
  <StackPanel x:Name="Steps"/></DockPanel></Border>
 <Grid Grid.Column="1" Margin="28,22"><Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/><RowDefinition Height="*"/></Grid.RowDefinitions>
  <StackPanel><TextBlock x:Name="Head" FontSize="24" FontWeight="SemiBold"/><TextBlock x:Name="Text" TextWrapping="Wrap" Foreground="#C6CED9" Margin="0,8,0,16" LineHeight="21"/></StackPanel>
  <StackPanel Grid.Row="1">
   <Grid x:Name="Files" Margin="0,0,0,14"><Grid.ColumnDefinitions><ColumnDefinition Width="190"/><ColumnDefinition/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions><Grid.RowDefinitions><RowDefinition Height="46"/><RowDefinition Height="46"/><RowDefinition Height="46"/></Grid.RowDefinitions>
    <TextBlock Text="Windows 11 ARM64 image" VerticalAlignment="Center" FontWeight="SemiBold"/><TextBox x:Name="Iso" Grid.Column="1" VerticalAlignment="Center"/><Button x:Name="IsoB" Grid.Column="2" Content="Choose" Padding="12,6" Margin="8,0,0,0" VerticalAlignment="Center"/>
    <TextBlock Grid.Row="1" Text="Country (two letters)" VerticalAlignment="Center"/><StackPanel Grid.Row="1" Grid.Column="1" Orientation="Horizontal"><TextBox x:Name="Country" Width="60" MaxLength="2" CharacterCasing="Upper" VerticalAlignment="Center"/><TextBlock Text="taken from this PC; decides the allowed Wi-Fi channels" Foreground="#AEB8C6" VerticalAlignment="Center" Margin="12,0,0,0"/></StackPanel>
    <TextBlock Grid.Row="2" Text="Backup is kept in" VerticalAlignment="Center"/><TextBox x:Name="Backup" Grid.Row="2" Grid.Column="1" VerticalAlignment="Center"/><Button x:Name="BackupB" Grid.Row="2" Grid.Column="2" Content="Change" Style="{StaticResource Quiet}" Padding="12,6" Margin="8,0,0,0" VerticalAlignment="Center"/></Grid>
   <StackPanel x:Name="Space" Margin="0,0,0,14">
    <RadioButton x:Name="Keep" GroupName="a" Content="Keep Android and share the space" IsChecked="True"/><RadioButton x:Name="Drop" GroupName="a" Content="Remove Android, Windows gets everything"/><RadioButton x:Name="Only" GroupName="a" Content="Remove Windows, only Android"/>
    <Grid Height="54" Margin="0,8,0,8"><Grid.ColumnDefinitions><ColumnDefinition x:Name="ColA" Width="1*"/><ColumnDefinition x:Name="ColW" Width="1*"/></Grid.ColumnDefinitions>
     <Border x:Name="BarA" Background="#2C6E49" CornerRadius="6,0,0,6"><TextBlock x:Name="TxtA" HorizontalAlignment="Center" VerticalAlignment="Center" FontWeight="SemiBold" Foreground="White"/></Border><Border Grid.Column="1" Background="#2F6FED" CornerRadius="6"><TextBlock x:Name="TxtW" HorizontalAlignment="Center" VerticalAlignment="Center" FontWeight="SemiBold" Foreground="White"/></Border></Grid>
    <Slider x:Name="Size" TickFrequency="8" IsSnapToTickEnabled="False" SmallChange="1" LargeChange="16" AutomationProperties.Name="Space for Windows in GB"/><TextBlock x:Name="SpaceNote" Foreground="#AEB8C6" TextWrapping="Wrap" Margin="0,6,0,0"/></StackPanel>
  </StackPanel>
  <StackPanel Grid.Row="2" Margin="0,0,0,14"><StackPanel Orientation="Horizontal"><Button x:Name="Go"/><Button x:Name="Side" Style="{StaticResource Quiet}"/><Button x:Name="Have" Content="I already have one" Style="{StaticResource Quiet}"/><Button x:Name="Next" Content="Next step" Style="{StaticResource Quiet}"/></StackPanel>
   <Border x:Name="NoteB" CornerRadius="6" Padding="14,10" Margin="0,14,0,0" Background="#262C36"><TextBlock x:Name="Note" TextWrapping="Wrap" FontSize="15" FontWeight="SemiBold"/></Border></StackPanel>
  <TextBox x:Name="Log" Grid.Row="3" IsReadOnly="True" FontFamily="Consolas" FontSize="12.5" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Auto" Background="#101318" BorderThickness="0" AutomationProperties.Name="What is happening"/>
 </Grid></Grid></Window>
'@
$win = [Windows.Markup.XamlReader]::Load((New-Object Xml.XmlNodeReader $x)); $ui = @{}; foreach ($n in $x.SelectNodes('//*[@*[local-name()="Name"]]')) { $k = $n.GetAttribute('Name', 'http://schemas.microsoft.com/winfx/2006/xaml'); if ($k) { $ui[$k] = $win.FindName($k) } }
function Get-Color([string]$c) { [Windows.Media.BrushConverter]::new().ConvertFromString($c) }

$ps = 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File'
$steps = @(
    @{ Id = 'files'; Head = 'Get ready'; Go = 'Prepare'; Text = "Choose your Windows 11 ARM64 image (version 26H2 or newer). Everything else is fetched for you.`n`nThe phone needs an unlocked bootloader and a custom recovery that gives the PC access (OrangeFox or TWRP for peridot). It is tested before anything is changed." }
    @{ Id = 'backup'; Head = 'Back up the phone'; Go = 'Start the backup'; Need = 'recovery'; Text = "Saves every partition except your apps, photos and files (about 11 GB). It holds this phone's own calibration, which nobody can give you again. Copy the folder to a second place afterwards.`n`nYou have a backup of this phone from an earlier run, made before Windows was on it? Then use that one. Otherwise the phone must be in the recovery: switch it off, then hold Volume Up and Power." }
    @{ Id = 'get'; Head = 'Get the parts'; Go = 'Download'; Text = "Downloads the compilers from Microsoft and LLVM and the official Qualcomm drivers, about 2.8 GB, and checks every file. Also makes a signing certificate of your own for the drivers. By downloading you accept the terms of the makers (Microsoft, Qualcomm through Dell, LLVM, Git, Project Silicium)." }
    @{ Id = 'kit'; Head = 'Build your kit'; Go = 'Build'; Text = "Puts the drivers and the start image together, made for your phone only. This takes one to five minutes. Never give the kit to anybody: it holds keys and addresses of your phone." }
    @{ Id = 'room'; Head = 'Make room for Windows'; Go = 'Erase and make room'; Need = 'recovery'; Text = "What should be on the phone? Whatever you choose, all apps, photos and files on it are deleted, and so is a Windows that is on it now.`nThe phone must be in the recovery." }
    @{ Id = 'win'; Head = 'Copy Windows'; Go = 'Copy Windows'; Need = 'fastboot'; Text = "Copies Windows and your kit to the phone, 10 to 30 minutes. Windows will ask for permission first: please press Yes.`nThe phone must be in fastboot (it is there after the last step)." }
    @{ Id = 'keep'; Head = 'Install Windows'; Go = 'Install Windows'; Need = 'fastboot'; Text = "Hold Power for about 10 seconds until the phone restarts, and keep holding Volume Down until fastboot appears. Then press the button.`n`nIt writes the start image into the phone (Android's is replaced, it is in your backup), and Windows starts by itself from then on. The phone then sets itself up for about 10 minutes, restarts several times and shows each step. Leave it alone until it says DONE. You can unplug it from the PC, but keep it charged." })
$cur = 0; $job = $null; $seen = 0L; $quiet = 0; $needCompiler = $false; $before = ''

# the space that can be shared, from the phone's own table in the backup
function Get-Total {
    $f = "$($S.Backup)\gpt_sda_first1M.img"; if (-not $S.Backup -or -not (Test-Path $f)) { return 0 }
    $s = [IO.File]::OpenRead($f); $b = New-Object byte[] 12288; [void]$s.Read($b, 0, 12288); $s.Close(); $o = 8192 + 30 * 128; [math]::Floor(([math]::Floor(([BitConverter]::ToInt64($b, 4096 + 48) + 1) / 256) * 256 - [BitConverter]::ToInt64($b, $o + 32)) * 4096 / 1GB)
}
function Show-Space {
    $t = $script:total; if ($t -lt 88) { $ui.SpaceNote.Text = 'The backup is needed first: it says how large the phone is.'; return }
    $keep = [bool]$ui.Keep.IsChecked; $only = [bool]$ui.Only.IsChecked; $w = if ($keep) { [int]$ui.Size.Value } elseif ($only) { 0 } else { $t }; $a = $t - $w
    $ui.Size.IsEnabled = $keep; $ui.ColA.Width = New-Object Windows.GridLength($a, 'Star'); $ui.ColW.Width = New-Object Windows.GridLength($w, 'Star'); $ui.TxtA.Text = "Android $a GB"; $ui.TxtW.Text = "Windows $w GB"; $ui.Go.Content = $(if ($only) { 'Remove Windows' } else { 'Erase and make room' })
    $ui.SpaceNote.Text = $(if ($keep) { 'Android starts empty, like a new phone. One of the two starts by itself; to change over you need the PC for now.' } elseif ($only) { 'Puts the original layout back. Android starts empty, like a new phone.' } else { 'Android does not start any more. If you want it back later, come here again and choose "Remove Windows".' })
}
function Set-Note([string]$t, [string]$c = '#262C36') { $ui.Note.Text = $t; $ui.NoteB.Background = Get-Color $c; $ui.NoteB.Visibility = $(if ($t) { 'Visible' } else { 'Collapsed' }) }
function Test-Done([int]$i) { $S.Done -contains $steps[$i].Id }
function Test-Open([int]$i) { for ($k = 0; $k -lt $i; $k++) { if (-not (Test-Done $k)) { return $false } }; $true }      # a step opens when all before it are done
function Show-Steps {
    $ui.Steps.Children.Clear()
    for ($i = 0; $i -lt $steps.Count; $i++) {
        $d = $S.Done -contains $steps[$i].Id; $b = New-Object Windows.Controls.Button; $b.Style = $win.FindResource('Quiet'); $b.Margin = '0,0,0,6'; $b.Padding = '12,9'; $b.Background = Get-Color $(if ($i -eq $cur) { '#2F6FED' } else { '#1B1F26' }); $b.Tag = $i; $b.IsEnabled = -not $job -and (Test-Open $i)
        $t = New-Object Windows.Controls.TextBlock; $t.Width = 200; $t.Text = "$(if ($d) { [char]0x2713 } else { $i + 1 })   $($steps[$i].Head)"; $b.Content = $t; $b.Add_Click({ $script:cur = [int]$this.Tag; Show-Page }); [void]$ui.Steps.Children.Add($b)
    }
}
function Show-Page {
    while (-not (Test-Open $cur)) { $script:cur-- }; $p = $steps[$cur]; $ui.Head.Text = $p.Head; $ui.Text.Text = $p.Text; $ui.Go.Content = $p.Go; $ui.Files.Visibility = $(if ($p.Id -eq 'files') { 'Visible' } else { 'Collapsed' }); $ui.Space.Visibility = $(if ($p.Id -eq 'room') { 'Visible' } else { 'Collapsed' })
    $ui.Side.Visibility = $(if ($p.Id -in 'room', 'backup' -or ($p.Id -eq 'files' -and $needCompiler)) { 'Visible' } else { 'Collapsed' }); $ui.Side.Content = $(if ($p.Id -eq 'files') { 'Install the compiler' } else { 'Start the recovery' }); $ui.Have.Visibility = $(if ($p.Id -eq 'backup') { 'Visible' } else { 'Collapsed' }); $ui.Next.Visibility = $(if ($cur -lt $steps.Count - 1) { 'Visible' } else { 'Collapsed' })
    if ($p.Id -eq 'room') { $ui.Only.Visibility = $(if (Test-Path "$($S.Backup)\new_table\plan.txt") { 'Visible' } else { 'Collapsed' }); $script:total = [int](Get-Total); if ($total -ge 88) { $v = $ui.Size.Value; $ui.Size.Minimum = 64; $ui.Size.Maximum = $total - 25; if ($v -lt 64) { $ui.Size.Value = [math]::Round($total / 2) } }; Show-Space }
    foreach ($b in 'Go', 'Side', 'Have') { $ui[$b].IsEnabled = -not $job }; $ui.Next.IsEnabled = -not $job -and (Test-Done $cur)
    Set-Note $(if ($S.Done -contains $p.Id) { 'Done.' } else { '' }) '#1F4D36'; Show-Steps
}

# One job at a time. Its output goes to a file that the window follows, also when the job runs with administrator rights.
function Start-Job1([string]$id, [string[]]$cmds, [switch]$Admin) {
    $script:jobId = $id; $script:out = "$work\installer_$id.log"; $c = "$work\installer_job.cmd"; [IO.File]::WriteAllText($out, ''); $script:seen = 0L; $ui.Log.Clear()
    $l = @('@echo off', 'chcp 65001 >nul', 'set PYTHONUTF8=1', 'set PYTHONUNBUFFERED=1', "cd /d `"$repo`""); foreach ($q in $cmds) { $l += "$q >>`"$out`" 2>&1 <nul"; $l += 'if not "%errorlevel%"=="0" goto bad' }; $l += ">>`"$out`" echo EXIT=0", 'exit /b 0', ':bad', ">>`"$out`" echo EXIT=1", 'exit /b 1'
    [IO.File]::WriteAllLines($c, [string[]]$l); $a = @{ FilePath = 'cmd.exe'; ArgumentList = "/c `"`"$c`"`""; WindowStyle = 'Hidden'; PassThru = $true }; if ($Admin) { $a.Verb = 'RunAs' }
    try { $script:job = Start-Process @a } catch { $script:job = $null; Show-Page; Set-Note 'Windows did not get your permission, nothing was started.' '#7A4A12'; return }
    $shared.Pause = $true; Show-Page; Set-Note 'Working ...'
}
function Read-Output {
    if (-not $out -or -not (Test-Path $out)) { return }; $f = [IO.File]::Open($out, 'Open', 'Read', 'ReadWrite'); try { if ($f.Length -le $seen) { return }; $f.Position = $seen; $b = New-Object byte[] ($f.Length - $seen); $n = $f.Read($b, 0, $b.Length); $script:seen += $n } finally { $f.Close() }
    $t = [Text.Encoding]::UTF8.GetString($b, 0, $n); $ui.Log.AppendText(($t -replace 'EXIT=\d\s*', '')); $ui.Log.ScrollToEnd()
    if ($t -match 'NOW: (.+)') { Set-Note $Matches[1].Trim() '#8A5A00' }; if ($t -match 'phone found') { Set-Note 'The phone is connected. You can let go of the buttons; the rest runs by itself.' }
    if ($t -match 'NEED COMPILER') { $script:needCompiler = $true } elseif ($t -match 'compiler: installed') { $script:needCompiler = $false }
    if ($t -match 'EXIT=(\d)') { $ok = $Matches[1] -eq '0'; $id = $jobId; $script:job = $null; $shared.Pause = $false; if ($id -eq 'backup' -and -not $ok -and $before) { $S.Backup = $before }; $script:before = ''; if ($ok -and $id -and $id -ne 'side') { $S.Done = @(@($S.Done) + $id | Select-Object -Unique); Save-Settings }; Show-Page; if ($ok) { Set-Note $(if ($id -in 'side', 'keep') { $(if ($t -match 'WINDOWS REMOVED') { 'Windows is removed. Now choose "Format data" in the recovery, then start Android.' } elseif ($id -eq 'keep') { 'The phone installs Windows now. Follow it on the phone; nothing is left to do here.' } else { 'Done.' }) } else { 'Done. Go on with "Next step".' }) '#1F4D36' } else { Set-Note 'That did not work. The last lines below say why. Nothing goes on by itself; you can try again.' '#7A2A2A'; if ($id -eq 'files' -and $needCompiler) { Set-Note "Microsoft's free compiler is missing. Press `"Install the compiler`" (about 3 GB, Windows asks for permission; you accept Microsoft's licence with it), then `"Prepare`" again." '#8A5A00' } } }
}
function Read-Fields { foreach ($k in 'Backup', 'Iso', 'Country') { $S[$k] = $ui[$k].Text.Trim().Trim('"') }; if (-not $S.Kit) { $S.Kit = "$work\kit" }; Save-Settings }
function Confirm-It([string]$t) { [Windows.MessageBox]::Show($win, $t, 'Poco F6', 'YesNo', 'Warning', 'No') -eq 'Yes' }

function Start-Step {
    $p = $steps[$cur]; $adb = Get-Tool adb; $fb = Get-Tool fastboot; $b = $S.Backup
    if ($p.Id -ne 'files' -and -not ($adb -and $fb)) { Set-Note 'First do the step "Get ready".' '#7A4A12'; return }
    # step "win": the installer waits by itself, also for a phone that shows its storage already
    if ($p.Need -and $shared.Phone -ne $p.Need -and -not ($p.Id -eq 'win' -and $shared.Phone -eq 'none')) { Set-Note "The phone has to be in $(if ($p.Need -eq 'recovery') { 'the recovery' } else { 'fastboot' }) for this." '#7A4A12'; return }
    switch ($p.Id) {
        'files' {
            Read-Fields; $bad = @(); if (-not $S.Iso -or -not (Test-Path $S.Iso -PathType Leaf)) { $bad += 'choose the Windows image' }; if ($S.Country -notmatch '^[A-Z]{2}$') { $bad += 'the country needs two letters, for example DE' }; if (-not $S.Backup) { $bad += 'choose a folder for the backup' }
            if ($bad) { Set-Note (($bad | ForEach-Object { "- $_" }) -join "`n") '#7A2A2A' } else { Start-Job1 files @("$ps installer\prepare.ps1") }
        }
        'backup' { Start-Job1 backup @("$ps partition\backup.ps1 -Out `"$b`" -Adb `"$adb`"") }
        'get' { Start-Job1 get @("`"$py`" -I build\get.py --yes", "$ps build\make_cert.ps1") }
        'kit' { if (Test-Path $S.Kit) { $S.Kit = "$work\kit_$(Get-Date -Format yyyyMMdd_HHmm)"; Save-Settings }; Start-Job1 kit @("`"$py`" -I build\kit.py --backup `"$b`" --country $($S.Country) --out `"$($S.Kit)`"") }
        'room' {
            if ($ui.Only.IsChecked) {
                if (Confirm-It "This deletes Windows and everything in it: programs, files and settings. It cannot be brought back.`n`nRemove Windows?") { $S.Done = @($S.Done | Where-Object { $_ -notin 'room', 'win', 'keep' }); Save-Settings; Start-Job1 side @("$ps partition\partition.ps1 -Backup `"$b`" -Adb `"$adb`" -Undo -Yes") }; return
            }
            $how = if ($ui.Keep.IsChecked) { "-WindowsGB $([int]$ui.Size.Value)" } else { '-RemoveAndroid' }
            if (Confirm-It "This deletes ALL apps, photos and files on the phone, and a Windows that is on it now. They are not in the backup and cannot be brought back.`n`n$(if ($ui.Keep.IsChecked) { "$($ui.TxtW.Text), $($ui.TxtA.Text) (empty)" } else { 'Windows gets everything, Android is removed.' })`n`nErase now?") { Start-Job1 room @("$ps partition\partition.ps1 -Backup `"$b`" -Adb `"$adb`" -Python `"$py`" $how -Yes"); if ($job) { $S.Done = @($S.Done | Where-Object { $_ -notin 'room', 'win', 'keep' }); Save-Settings; Show-Steps } }
        }
        'win' { if (Confirm-It "This formats the Windows partition of the phone. If there is a Windows on it already, everything in it is deleted.`n`nGo on?") { Start-Job1 win @("$ps `"$($S.Kit)\setup\install.ps1`" -Iso `"$($S.Iso)`" -Fastboot `"$fb`" -Yes") -Admin } }
        'keep' { Start-Job1 keep @("$ps `"$($S.Kit)\setup\make_permanent.ps1`" -Backup `"$b`" -Adb `"$adb`" -Fastboot `"$fb`"") }
    }
}
function Start-Side {
    if ($steps[$cur].Id -eq 'files') { Start-Job1 side @("$ps installer\prepare.ps1 -Compiler") -Admin; return }
    if ($shared.Phone -ne 'fastboot') { Set-Note 'Hold Volume Up while the phone starts, or bring it to fastboot first (hold Volume Down).' '#7A4A12' } else {
        # the recovery starts with the kernel in boot_a: if Windows was made permanent, Android's start image has to go back there first
        $c = @("`"$(Get-Tool fastboot)`" reboot recovery"); if ($steps[$cur].Id -eq 'room') { $c = @("`"$(Get-Tool fastboot)`" flash boot_a `"$($S.Backup)\boot_a.img`"") + $c }; Start-Job1 side $c
    }
}
function Use-Backup {
    $d = New-Object Windows.Forms.FolderBrowserDialog; $d.Description = 'Folder with the backup of this phone'; if (Test-Path $S.Backup) { $d.SelectedPath = $S.Backup }
    if ($d.ShowDialog() -eq 'OK') { Set-Backup $d.SelectedPath }
}
function Set-Backup([string]$f) { $script:before = $S.Backup; $S.Backup = $f; Save-Settings; $ui.Backup.Text = $f; Start-Job1 backup @("$ps partition\check_backup.ps1 -Backup `"$f`"") }

# Where is the phone? Asked in the background every two seconds, but never while a step is running
$shared = [hashtable]::Synchronized(@{ Tools = $S.Tools; Phone = ''; Pause = $false; Stop = $false })
$rs = [runspacefactory]::CreateRunspace(); $rs.Open(); $rs.SessionStateProxy.SetVariable('h', $shared); $bg = [powershell]::Create(); $bg.Runspace = $rs
[void]$bg.AddScript({ while (-not $h.Stop) { if (-not $h.Pause -and $h.Tools) { $r = 'none'; foreach ($q in @('fastboot', 'devices'), @('adb', 'devices')) { foreach ($e in '.exe', '.cmd') { $f = "$($h.Tools)\$($q[0])$e"; if (Test-Path $f) { $o = (cmd.exe /c "`"$f`" $($q[1]) 2>&1") -join "`n"; if ($q[0] -eq 'fastboot' -and $o -match '\sfastboot') { $r = 'fastboot' } elseif ($o -match '\s(recovery|sideload|unauthorized|device)\s*$') { $r = $Matches[1] }; break } }; if ($r -ne 'none') { break } }; $h.Phone = $r }; Start-Sleep 2 } }); [void]$bg.BeginInvoke()
$names = @{ none = 'not found'; fastboot = 'in fastboot'; recovery = 'in the recovery'; device = 'running Android'; unauthorized = 'please allow this PC on the phone'; sideload = 'in a recovery without access for the PC'; '' = 'looking ...' }

foreach ($k in 'Backup', 'Iso', 'Country') { $ui[$k].Text = $S[$k] }
foreach ($k in 'Backup') { $ui["${k}B"].Tag = $k; $ui["${k}B"].Add_Click({ $d = New-Object Windows.Forms.FolderBrowserDialog; if ($d.ShowDialog() -eq 'OK') { $ui[$this.Tag].Text = $d.SelectedPath } }) }
$ui.IsoB.Add_Click({ $d = New-Object Microsoft.Win32.OpenFileDialog; $d.Filter = 'Windows image|*.iso'; if ($d.ShowDialog()) { $ui.Iso.Text = $d.FileName } })
$ui.Go.Add_Click({ Start-Step }); $ui.Side.Add_Click({ Start-Side }); $ui.Have.Add_Click({ Use-Backup }); $ui.Only.Add_Checked({ Show-Space }); $ui.Next.Add_Click({ $script:cur++; Show-Page }); $ui.Size.Add_ValueChanged({ Show-Space }); $ui.Keep.Add_Checked({ Show-Space }); $ui.Drop.Add_Checked({ Show-Space })
$timer = New-Object Windows.Threading.DispatcherTimer; $timer.Interval = [TimeSpan]::FromMilliseconds(300); $timer.Add_Tick({ $ui.Phone.Text = $(if ($job) { 'busy with this step' } else { $names["$($shared.Phone)"] }); if ($job) { $gone = try { $job.HasExited } catch { $false }; Read-Output; if ($job -and $gone) { $script:quiet++; if ($quiet -gt 5) { [IO.File]::AppendAllText($out, "The step ended without a result.`r`nEXIT=1`r`n") } } else { $script:quiet = 0 } } })
$win.Add_Closing({ if ($job -and -not (Confirm-It "A step is still running. Closing the window does not stop it.`n`nClose anyway?")) { $_.Cancel = $true } })
while ($cur -lt $steps.Count - 1 -and $S.Done -contains $steps[$cur].Id) { $cur++ }; Show-Page
if ($Pictures) {
    $win.WindowStartupLocation = 'Manual'; $win.Left = -3000; $win.ShowInTaskbar = $false; $win.Show(); $q = { param($n) $win.UpdateLayout(); $r = New-Object Windows.Media.Imaging.RenderTargetBitmap([int]$win.ActualWidth, [int]$win.ActualHeight, 96, 96, [Windows.Media.PixelFormats]::Pbgra32); $r.Render($win); $e = New-Object Windows.Media.Imaging.PngBitmapEncoder; $e.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($r)); $f = [IO.File]::Create("$Pictures\$n.png"); $e.Save($f); $f.Close() }
    for ($i = 0; $i -lt $steps.Count; $i++) { $script:cur = $i; Show-Page; & $q "page$($i + 1)"; if ($steps[$i].Id -eq 'room') { $ui.Drop.IsChecked = $true; Show-Space; & $q 'page5b' } }; $win.Close()
} else { $timer.Start(); [void]$win.ShowDialog() }
$shared.Stop = $true; $timer.Stop()
