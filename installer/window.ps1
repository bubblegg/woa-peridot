# The installer window (started by Install.cmd). It only collects answers and runs the same scripts that docs\INSTALL.md describes.
#   Tab "Install"   one step after the other. A step opens only when the result of every step before it is really there, not just because it worked once
#   Tab "Update"    for a phone that has this Windows: what is on it, what is new, and bringing only that. Windows, programs and files stay
#   Tab "Tools"     saves a full backup or single partitions of the phone, apart from the steps
# Every time it opens it asks GitHub in the background whether there is a newer version, and offers it with one button. So one download is enough for good.
#   -Open update|tools   starts with that tab      -Settings <file>   where the answers are kept      -Fresh   opened again after getting a new version
#   for tests: -Pictures <folder>   saves a picture of every page and closes      -Report <file>   what a phone would say about itself      -From <folder>   a project folder in place of GitHub
param([string]$Settings, [string]$Pictures, [ValidateSet('install', 'update', 'tools')][string]$Open = 'install', [string]$Report, [switch]$Fresh, [string]$From)
$ErrorActionPreference = 'Stop'; Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Windows.Forms
$repo = Split-Path $PSScriptRoot; $work = "$repo\work"; New-Item -ItemType Directory -Force $work | Out-Null; if (-not $Settings) { $Settings = "$work\installer.json" }
# only one window for each folder: two would work on the same files. After getting a new version the old window needs a moment to close
if (-not $Pictures) {
    $lock = New-Object Threading.Mutex($false, "F6Installer_$(($repo.ToLower() -replace '[^a-z0-9]', '_'))"); $mine = try { $lock.WaitOne($(if ($Fresh) { 15000 } else { 1500 })) } catch [Threading.AbandonedMutexException] { $true }
    if (-not $mine) { [void][Windows.MessageBox]::Show('The installer is open already. Please look for its window in the taskbar.', 'Poco F6', 'OK', 'Information'); exit }
}
$S = @{ Tools = ''; Backup = ''; Iso = ''; Kit = ''; Country = ''; Done = @(); Checked = ''; WinKit = ''; Serial = ''; Saved = '' }
if (Test-Path $Settings) { $j = [IO.File]::ReadAllText($Settings) | ConvertFrom-Json; foreach ($k in @($S.Keys)) { if ($null -ne $j.$k) { $S[$k] = $j.$k } }; $S.Done = @($S.Done) }
if (-not $S.Country) { $S.Country = "$((Get-ItemProperty 'HKCU:\Control Panel\International\Geo' -ErrorAction SilentlyContinue).Name)" }
if ($S.Country -notmatch '^[A-Z]{2}$') { $S.Country = (New-Object Globalization.RegionInfo (Get-Culture).Name).TwoLetterISORegionName }
if (-not $S.Tools) { $S.Tools = "$work\platform-tools" }; if (-not $S.Backup) { $S.Backup = "$repo\backup" }; if (-not $S.Saved) { $S.Saved = "$repo\saved" }      # prepare.ps1 puts the tools there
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
  <TextBlock DockPanel.Dock="Top" Text="Poco F6" FontSize="24" FontWeight="Bold"/><TextBlock DockPanel.Dock="Top" Text="Windows 11 installer" Foreground="#AEB8C6" Margin="0,0,0,14"/>
   <Grid DockPanel.Dock="Top" Margin="0,0,0,18"><Grid.ColumnDefinitions><ColumnDefinition/><ColumnDefinition/><ColumnDefinition/></Grid.ColumnDefinitions><Button x:Name="TabI" Content="Install" Padding="4,8" Margin="0,0,3,0"/><Button x:Name="TabU" Grid.Column="1" Content="Update" Padding="4,8" Margin="3,0,3,0"/><Button x:Name="TabT" Grid.Column="2" Content="Tools" Padding="4,8" Margin="3,0,0,0"/></Grid>
  <Border DockPanel.Dock="Bottom" Background="#262C36" CornerRadius="6" Padding="12"><StackPanel><TextBlock Text="Phone" Foreground="#AEB8C6" FontSize="12"/><TextBlock x:Name="Phone" Text="looking ..." FontWeight="SemiBold" TextWrapping="Wrap"/></StackPanel></Border>
  <StackPanel x:Name="Steps"/></DockPanel></Border>
 <Grid Grid.Column="1" Margin="28,22"><Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/><RowDefinition Height="*"/></Grid.RowDefinitions>
  <StackPanel><Border x:Name="News" Visibility="Collapsed" Background="#1F3A66" CornerRadius="6" Padding="14,9" Margin="0,0,0,16"><DockPanel><Button x:Name="NewsGet" DockPanel.Dock="Right" Content="Get the new version" Padding="12,7" Margin="12,0,0,0" VerticalAlignment="Center"/><TextBlock x:Name="NewsT" TextWrapping="Wrap" VerticalAlignment="Center"/></DockPanel></Border><TextBlock x:Name="Head" FontSize="24" FontWeight="SemiBold"/><TextBlock x:Name="Text" TextWrapping="Wrap" Foreground="#C6CED9" Margin="0,8,0,16" LineHeight="21"/></StackPanel>
  <StackPanel Grid.Row="1">
   <StackPanel x:Name="Upd" Visibility="Collapsed">
    <Border Background="#1B1F26" CornerRadius="6" Padding="14,9" Margin="0,0,0,8"><DockPanel><StackPanel DockPanel.Dock="Right" Orientation="Horizontal" VerticalAlignment="Center"><Button x:Name="UpdGet" Content="Get the new version" Padding="12,7" Margin="8,0,0,0"/><Button x:Name="UpdNet" Content="Look on GitHub" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0"/></StackPanel><StackPanel><TextBlock Text="This installer" Foreground="#AEB8C6" FontSize="12"/><TextBlock x:Name="UpdHere" FontWeight="SemiBold" TextWrapping="Wrap"/></StackPanel></DockPanel></Border>
    <Border Background="#1B1F26" CornerRadius="6" Padding="14,9" Margin="0,0,0,8"><DockPanel><StackPanel DockPanel.Dock="Right" Orientation="Horizontal" VerticalAlignment="Center"><Button x:Name="UpdLook" Content="Look at the phone" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0"/></StackPanel><StackPanel><TextBlock Text="Phone" Foreground="#AEB8C6" FontSize="12"/><TextBlock x:Name="UpdPhone" FontWeight="SemiBold" TextWrapping="Wrap"/></StackPanel></DockPanel></Border>
    <Border Background="#1B1F26" CornerRadius="6" Padding="14,9" Margin="0,0,0,8"><DockPanel><StackPanel DockPanel.Dock="Right" Orientation="Horizontal" VerticalAlignment="Center"><Button x:Name="UpdBack" Content="Choose" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0"/></StackPanel><StackPanel><TextBlock Text="Backup of this phone (its keys are needed to build drivers)" Foreground="#AEB8C6" FontSize="12"/><TextBlock x:Name="UpdBackT" FontWeight="SemiBold" TextWrapping="Wrap"/></StackPanel></DockPanel></Border>
    <CheckBox x:Name="Fix" Foreground="#E9EDF2" FontSize="14" Margin="2,2,0,10" VerticalContentAlignment="Center" Content="Repair: bring all drivers anew through fastboot or the recovery, also when Windows does not start"/>
    <ListView x:Name="UpdList" ScrollViewer.HorizontalScrollBarVisibility="Disabled" Height="150" Margin="0,2,0,12" Background="#101318" Foreground="#E9EDF2" BorderThickness="0" FontSize="13" AutomationProperties.Name="Drivers on the phone and in this version">
     <ListView.Resources><Style TargetType="GridViewColumnHeader"><Setter Property="Background" Value="#262C36"/><Setter Property="Foreground" Value="#AEB8C6"/><Setter Property="HorizontalContentAlignment" Value="Left"/><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="GridViewColumnHeader"><Border Background="{TemplateBinding Background}" Padding="8,5"><ContentPresenter/></Border></ControlTemplate></Setter.Value></Setter></Style></ListView.Resources>
     <ListView.ItemContainerStyle><Style TargetType="ListViewItem"><Setter Property="Foreground" Value="{Binding Color}"/><Setter Property="Focusable" Value="False"/><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="ListViewItem"><Border Padding="2,3"><GridViewRowPresenter/></Border></ControlTemplate></Setter.Value></Setter></Style></ListView.ItemContainerStyle>
     <ListView.View><GridView AllowsColumnReorder="False"><GridViewColumn Header="What" Width="318" DisplayMemberBinding="{Binding What}"/><GridViewColumn Header="On the phone" Width="125" DisplayMemberBinding="{Binding Have}"/><GridViewColumn Header="In this version" Width="125" DisplayMemberBinding="{Binding New}"/><GridViewColumn Header="" Width="90" DisplayMemberBinding="{Binding State}"/></GridView></ListView.View></ListView>
   </StackPanel>
   <StackPanel x:Name="Tool" Visibility="Collapsed">
    <Border Background="#1B1F26" CornerRadius="6" Padding="14,9" Margin="0,0,0,8"><DockPanel><Button x:Name="ToolDirB" DockPanel.Dock="Right" Content="Change" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0" VerticalAlignment="Center"/><StackPanel><TextBlock Text="Save to (every run gets a new folder in there)" Foreground="#AEB8C6" FontSize="12"/><TextBlock x:Name="ToolDir" FontWeight="SemiBold" TextWrapping="Wrap"/></StackPanel></DockPanel></Border>
    <StackPanel x:Name="ToolBox"><DockPanel Margin="0,4,0,8"><StackPanel DockPanel.Dock="Right" Orientation="Horizontal"><Button x:Name="ToolOwn" Content="Tick calibration" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0"/><Button x:Name="ToolNone" Content="Untick all" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0"/><Button x:Name="ToolLook" Content="Read the list again" Style="{StaticResource Quiet}" Padding="12,7" Margin="8,0,0,0"/></StackPanel><TextBlock x:Name="ToolSum" VerticalAlignment="Center" FontWeight="SemiBold"/></DockPanel>
     <ScrollViewer Height="180" VerticalScrollBarVisibility="Auto" Background="#101318" Padding="12,8" Margin="0,0,0,14"><StackPanel x:Name="ToolList"/></ScrollViewer></StackPanel>
   </StackPanel>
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
  <StackPanel Grid.Row="2" Margin="0,0,0,14"><StackPanel Orientation="Horizontal"><Button x:Name="Go"/><Button x:Name="ToolAll" Content="Save a full backup" Style="{StaticResource Quiet}"/><Button x:Name="Side" Style="{StaticResource Quiet}"/><Button x:Name="Have" Content="I already have one" Style="{StaticResource Quiet}"/><Button x:Name="Next" Content="Next step" Style="{StaticResource Quiet}"/></StackPanel>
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
# The build tools of the start image cannot work in a folder with a space in its path, and need about 190 characters below it (Windows stops at 260)
function Test-Place {
    if ($repo -notmatch '^[A-Za-z]:[\\A-Za-z0-9._+-]*$') { $w = 'has a space or a special character in its path' } elseif ($repo.Length -gt 60) { $w = 'lies too deep' } else { return '' }
    "Please move this folder first. It $w, and the build tools cannot work there:`n$repo`n`nA good place is $($repo.Substring(0, 3))F6. Close this window, move the folder, and open Install.cmd there."
}
# Is the result of a step really there? Empty text = yes, otherwise what is missing. "It worked once" is not enough: folders get moved, files deleted, another phone connected
$need = 'boot_a', 'boot_b', 'vendor_boot_a', 'recovery_a', 'persist', 'modemst1', 'modemst2', 'fsg', 'fsc', 'super', 'modem_a', 'dsp_a', 'bluetooth_a', 'gpt_sda_first1M', 'gpt_sda_last1M'
function Test-Parts {
    $l = [IO.File]::ReadAllText("$repo\build\inputs.json") | ConvertFrom-Json; foreach ($e in $l) { $m = "$work\$($e.to -replace '/', '\')\.f6_done"; $w = if ($e.sha256) { $e.sha256 } else { $e.commit }; if (-not (Test-Path $m) -or [IO.File]::ReadAllText($m) -ne $w) { return "$($e.name) is missing" } }
    $c = "$work\signing\thumbprint.txt"; if (-not (Test-Path $c) -or -not (Test-Path "Cert:\CurrentUser\My\$([IO.File]::ReadAllText($c).Trim())")) { return 'your certificate for the drivers is missing' }; ''
}
function Test-Backup { if (-not $S.Backup -or -not (Test-Path $S.Backup)) { return "the backup folder $($S.Backup) is not there" }; $m = @($need | Where-Object { -not (Test-Path "$($S.Backup)\$_.img") }); if ($m) { return "the backup is not complete, $($m[0]).img is missing" }; if ($S.Checked -ne $S.Backup) { return 'this backup has not been checked yet' }; '' }
function Test-Tools { foreach ($f in "$($S.Tools)\adb", "$($S.Tools)\fastboot") { if (-not (Test-Path "$f.exe") -and -not (Test-Path "$f.cmd")) { return 'adb and fastboot are missing' } }; if (-not (Test-Path $py)) { return 'Python is missing' }; '' }
function Test-Result([string]$id) {
    switch ($id) {
        'files' { $r = Test-Tools; if ($r) { return $r }; if (-not $S.Iso -or -not (Test-Path $S.Iso -PathType Leaf)) { return 'the Windows image is not there any more' }; if ($dirty) { return 'you changed something here, press "Prepare"' }; '' }
        'backup' { Test-Backup }
        'get' { Test-Parts }
        'kit' { foreach ($f in 'boot.img', 'drivers', 'setup\install.ps1', 'setup\checksums.json') { if (-not $S.Kit -or -not (Test-Path "$($S.Kit)\$f")) { return 'the kit is not there any more' } }; '' }
        'win' { if ($S.WinKit -ne $S.Kit) { return 'you built another kit since' }; '' }
        default { '' }
    }
}
$why = @{}; function Update-Results { $script:why = @{}; foreach ($p in $steps) { $script:why[$p.Id] = if ($S.Done -notcontains $p.Id) { 'open' } else { Test-Result $p.Id } } }
function Test-Done([int]$i) { -not $why[$steps[$i].Id] }
# what has to be done anew when a step runs again, whatever comes out of it
$undo = @{ files = @('files'); backup = @('backup'); get = @('get'); kit = @('kit', 'win', 'keep'); room = @('room', 'win', 'keep'); win = @('win', 'keep'); keep = @('keep') }
function Clear-Done([string]$id) { $S.Done = @($S.Done | Where-Object { $_ -notin $undo[$id] }); Save-Settings }
function Test-Open([int]$i) { for ($k = 0; $k -lt $i; $k++) { if (-not (Test-Done $k)) { return $false } }; $true }      # a step opens when all before it are done
function Show-Steps {
    $ui.Steps.Children.Clear(); if ($tab -ne 'install') { return }
    for ($i = 0; $i -lt $steps.Count; $i++) {
        $d = (Test-Done $i) -and (Test-Open $i); $b = New-Object Windows.Controls.Button; $b.Style = $win.FindResource('Quiet'); $b.Margin = '0,0,0,6'; $b.Padding = '12,9'; $b.Background = Get-Color $(if ($i -eq $cur) { '#2F6FED' } else { '#1B1F26' }); $b.Tag = $i; $b.IsEnabled = -not $job -and (Test-Open $i)
        $t = New-Object Windows.Controls.TextBlock; $t.Width = 200; $t.Text = "$(if ($d) { [char]0x2713 } else { $i + 1 })   $($steps[$i].Head)"; $b.Content = $t; $b.Add_Click({ $script:cur = [int]$this.Tag; Show-Page }); [void]$ui.Steps.Children.Add($b)
    }
}
function Show-Page {
    Show-News; foreach ($b in @{ TabI = 'install'; TabU = 'update'; TabT = 'tools' }.GetEnumerator()) { $ui[$b.Key].Background = Get-Color $(if ($b.Value -eq $tab) { '#2F6FED' } else { '#343B46' }); $ui[$b.Key].IsEnabled = -not $job }
    $ui.Upd.Visibility = $(if ($tab -eq 'update') { 'Visible' } else { 'Collapsed' }); foreach ($b in 'Tool', 'ToolAll') { $ui[$b].Visibility = $(if ($tab -eq 'tools') { 'Visible' } else { 'Collapsed' }) }; if ($tab -eq 'update') { Show-Update; return }; if ($tab -eq 'tools') { Show-Tools; return }
    Update-Results; while (-not (Test-Open $cur)) { $script:cur-- }; $p = $steps[$cur]; $ui.Head.Text = $p.Head; $ui.Text.Text = $p.Text; $ui.Go.Content = $p.Go; $ui.Files.Visibility = $(if ($p.Id -eq 'files') { 'Visible' } else { 'Collapsed' }); $ui.Space.Visibility = $(if ($p.Id -eq 'room') { 'Visible' } else { 'Collapsed' })
    $ui.Side.Visibility = $(if ($p.Id -in 'room', 'backup' -or ($p.Id -eq 'files' -and $needCompiler)) { 'Visible' } else { 'Collapsed' }); $ui.Side.Content = $(if ($p.Id -eq 'files') { 'Install the compiler' } else { 'Start the recovery' }); $ui.Have.Visibility = $(if ($p.Id -eq 'backup') { 'Visible' } else { 'Collapsed' }); $ui.Next.Visibility = $(if ($cur -lt $steps.Count - 1) { 'Visible' } else { 'Collapsed' })
    if ($p.Id -eq 'room') { $ui.Only.Visibility = $(if (Test-Path "$($S.Backup)\new_table\plan.txt") { 'Visible' } else { 'Collapsed' }); $script:total = [int](Get-Total); if ($total -ge 88) { $v = $ui.Size.Value; $ui.Size.Minimum = 64; $ui.Size.Maximum = $total - 25; if ($v -lt 64) { $ui.Size.Value = [math]::Round($total / 2) } }; Show-Space }
    foreach ($b in 'Go', 'Side', 'Have') { $ui[$b].IsEnabled = -not $job }; $ui.Next.IsEnabled = -not $job -and (Test-Done $cur)
    if ($p.Id -eq 'files' -and (Test-Place)) { $ui.Go.IsEnabled = $false; $ui.Next.IsEnabled = $false; Set-Note (Test-Place) '#7A2A2A'; Show-Steps; return }
    if (Test-Done $cur) { Set-Note 'Done.' '#1F4D36' } elseif ($why[$p.Id] -ne 'open') { Set-Note "This step has to be done again: $($why[$p.Id])." '#8A5A00' } else { Set-Note '' }; Show-Steps
}

# One job at a time. Its output goes to a file that the window follows, also when the job runs with administrator rights.
function Start-Job1([string]$id, [string[]]$cmds, [switch]$Admin) {
    $o = "$work\installer_$id.log"; $c = "$work\installer_$id.cmd"
    # a step that runs on from a window before holds its file
    try { [IO.File]::WriteAllText($o, '') } catch { Show-Page; Set-Note 'This step is still running from before, in the background. Give it some time and try again. If that does not help, restart the PC; what was downloaded stays.' '#7A4A12'; return }
    $script:jobId = $id; $script:serial = "$($shared.Serial)"; if ($undo[$id]) { $script:doneBefore = @($S.Done); Clear-Done $id }; $script:out = $o; $script:seen = 0L; $ui.Log.Clear()
    $l = @('@echo off', 'chcp 65001 >nul', 'set PYTHONUTF8=1', 'set PYTHONUNBUFFERED=1', "cd /d `"$repo`""); foreach ($q in $cmds) { $l += "$q >>`"$out`" 2>&1 <nul"; $l += 'if not "%errorlevel%"=="0" goto bad' }; $l += ">>`"$out`" echo EXIT=0", 'exit /b 0', ':bad', ">>`"$out`" echo EXIT=1", 'exit /b 1'
    [IO.File]::WriteAllLines($c, [string[]]$l); $a = @{ FilePath = 'cmd.exe'; ArgumentList = "/c `"`"$c`"`""; WindowStyle = 'Hidden'; PassThru = $true }; if ($Admin) { $a.Verb = 'RunAs' }
    try { $script:job = Start-Process @a } catch { $script:job = $null; Show-Page; Set-Note 'Windows did not get your permission, nothing was started.' '#7A4A12'; return }
    try { [IO.File]::WriteAllText($jobFile, (@{ Id = $id; Pid = $job.Id; Born = (Get-Born $job.Id); Serial = $serial; Before = @($doneBefore) } | ConvertTo-Json)) } catch { }
    $shared.Pause = $true; Show-Page; Set-Note 'Working ...'
}
# The window was closed while a step was running: the step went on. Opened again, the window follows it from its beginning
$jobFile = "$work\installer_job.json"
function Get-Born([int]$p) { $x = Get-CimInstance Win32_Process -Filter "ProcessId = $p AND Name = 'cmd.exe'" -ErrorAction SilentlyContinue; if ($x) { $x.CreationDate.ToString('yyyyMMddHHmmssfff') } else { '' } }
function Resume-Job {
    $j = try { [IO.File]::ReadAllText($jobFile) | ConvertFrom-Json } catch { $null }; if (-not $j -or -not $j.Born -or (Get-Born $j.Pid) -ne $j.Born) { return $false }
    $p = try { [Diagnostics.Process]::GetProcessById($j.Pid) } catch { $null }; if (-not $p) { return $false }
    $script:jobId = $j.Id; $script:serial = "$($j.Serial)"; $script:doneBefore = @($j.Before); $script:out = "$work\installer_$($j.Id).log"; $script:seen = 0L; $script:job = $p; $shared.Pause = $true
    $script:tab = $(if ($j.Id -like 'u_*') { 'update' } elseif ($j.Id -like 't_*') { 'tools' } else { 'install' }); if ($j.Id -in 'u_kit', 'u_fix', 'u_follow') { $ui.Fix.IsChecked = $true }; for ($i = 0; $i -lt $steps.Count; $i++) { if ($steps[$i].Id -eq $j.Id) { $script:cur = $i } }; $true
}
function Read-Output {
    if (-not $out -or -not (Test-Path $out)) { return }; $f = [IO.File]::Open($out, 'Open', 'Read', 'ReadWrite'); try { if ($f.Length -le $seen) { return }; $f.Position = $seen; $b = New-Object byte[] ($f.Length - $seen); $n = $f.Read($b, 0, $b.Length); $script:seen += $n } finally { $f.Close() }
    $t = [Text.Encoding]::UTF8.GetString($b, 0, $n); $ui.Log.AppendText(($t -replace 'EXIT=\d\s*', '')); $ui.Log.ScrollToEnd()
    if ($t -match 'NOW: (.+)') { Set-Note $Matches[1].Trim() '#8A5A00' }; if ($t -match 'phone found') { Set-Note 'The phone is connected. You can let go of the buttons; the rest runs by itself.' }
    if ($t -match 'NEED COMPILER') { $script:needCompiler = $true } elseif ($t -match 'compiler: installed') { $script:needCompiler = $false }
    if ($t -match 'EXIT=(\d)') { $ok = $Matches[1] -eq '0'; $id = $jobId; $script:job = $null; $shared.Pause = $false; if ($id -eq 'backup' -and -not $ok -and $before -and $t -notmatch 'the copying was broken off') { $S.Backup = $before; $S.Done = $doneBefore; $ui.Backup.Text = $before; Save-Settings }; $script:before = ''
        if ($ok -and $undo[$id]) { $S.Done = @(@($S.Done) + $id | Select-Object -Unique); switch ($id) { 'backup' { $S.Checked = $S.Backup } 'win' { $S.WinKit = $S.Kit } 'room' { $S.Serial = $serial } }; Save-Settings }
        if ($id -like 'u_*') { Complete-Update $id $ok $t; return }; if ($id -like 't_*') { Complete-Tools $id $ok; return }; Show-Page; if ($ok) { Set-Note $(if ($id -in 'side', 'keep') { $(if ($t -match 'WINDOWS REMOVED') { 'Windows is removed. Now choose "Format data" in the recovery, then start Android.' } elseif ($id -eq 'keep') { 'The phone installs Windows now. Follow it on the phone; nothing is left to do here.' } else { 'Done.' }) } else { 'Done. Go on with "Next step".' }) '#1F4D36' } else { Set-Note 'That did not work. The last lines below say why. Nothing goes on by itself; you can try again.' '#7A2A2A'; if ($id -eq 'files' -and $needCompiler) { Set-Note "Microsoft's free compiler is missing. Press `"Install the compiler`" (about 3 GB, Windows asks for permission; you accept Microsoft's licence with it), then `"Prepare`" again." '#8A5A00' } } }
}
function Read-Fields { foreach ($k in 'Backup', 'Iso', 'Country') { $S[$k] = $ui[$k].Text.Trim().Trim('"') }; if (-not $S.Kit) { $S.Kit = "$work\kit" }; Save-Settings }
function Confirm-It([string]$t) { [Windows.MessageBox]::Show($win, $t, 'Poco F6', 'YesNo', 'Warning', 'No') -eq 'Yes' }

function Start-Step {
    if ($tab -eq 'update') { Start-Update; return }; if ($tab -eq 'tools') { Start-Save; return }; if (-not (Test-Open $cur)) { Show-Page; return }; $p = $steps[$cur]; $adb = Get-Tool adb; $fb = Get-Tool fastboot; $b = $S.Backup
    if ($p.Id -ne 'files' -and -not ($adb -and $fb)) { Set-Note 'First do the step "Get ready".' '#7A4A12'; return }
    # step "win": the installer waits by itself, also for a phone that shows its storage already
    if ($p.Need -and $shared.Phone -ne $p.Need -and -not ($p.Id -eq 'win' -and $shared.Phone -in 'none', 'storage')) { Set-Note "The phone has to be in $(if ($p.Need -eq 'recovery') { 'the recovery' } else { 'fastboot' }) for this." '#7A4A12'; return }
    if ($p.Id -in 'win', 'keep' -and $S.Serial -and $shared.Serial -and $shared.Serial -ne $S.Serial) { Set-Note 'This is another phone than the one you made room on. Connect that one, or start again at "Back up the phone" for this one.' '#7A2A2A'; return }
    switch ($p.Id) {
        'files' {
            Read-Fields; $script:dirty = $false; $bad = @(); if (-not $S.Iso -or -not (Test-Path $S.Iso -PathType Leaf)) { $bad += 'choose the Windows image' }; if ($S.Country -notmatch '^[A-Z]{2}$') { $bad += 'the country needs two letters, for example DE' }; if (-not $S.Backup) { $bad += 'choose a folder for the backup' }
            if ($bad) { Set-Note (($bad | ForEach-Object { "- $_" }) -join "`n") '#7A2A2A' } else { Start-Job1 files @("$ps installer\prepare.ps1") }
        }
        'backup' { Start-Job1 backup @("$ps partition\backup.ps1 -Out `"$b`" -Adb `"$adb`"") }
        'get' { Start-Job1 get @("`"$py`" -I build\get.py --yes", "$ps build\make_cert.ps1") }
        'kit' { if (Test-Path $S.Kit) { $S.Kit = "$work\kit_$(Get-Date -Format yyyyMMdd_HHmm)"; Save-Settings }; Start-Job1 kit @("`"$py`" -I build\kit.py --backup `"$b`" --country $($S.Country) --out `"$($S.Kit)`"") }
        'room' {
            if ($ui.Only.IsChecked) {
                if (Confirm-It "This deletes Windows and everything in it: programs, files and settings. It cannot be brought back.`n`nRemove Windows?") { Clear-Done room; Start-Job1 side @("$ps partition\partition.ps1 -Backup `"$b`" -Adb `"$adb`" -Fastboot `"$fb`" -Undo -Yes") }; return
            }
            $how = if ($ui.Keep.IsChecked) { "-WindowsGB $([int]$ui.Size.Value)" } else { '-RemoveAndroid' }
            if (Confirm-It "This deletes ALL apps, photos and files on the phone, and a Windows that is on it now. They are not in the backup and cannot be brought back.`n`n$(if ($ui.Keep.IsChecked) { "$($ui.TxtW.Text), $($ui.TxtA.Text) (empty)" } else { 'Windows gets everything, Android is removed.' })`n`nErase now?") { Start-Job1 room @("$ps partition\partition.ps1 -Backup `"$b`" -Adb `"$adb`" -Fastboot `"$fb`" -Python `"$py`" $how -Yes") }
        }
        'win' { if (Confirm-It "This formats the Windows partition of the phone. If there is a Windows on it already, everything in it is deleted.`n`nGo on?") { Start-Job1 win @("$ps `"$($S.Kit)\setup\install.ps1`" -Iso `"$($S.Iso)`" -Fastboot `"$fb`" -Backup `"$b`" -Yes") -Admin } }
        'keep' { Start-Job1 keep @("$ps `"$($S.Kit)\setup\make_permanent.ps1`" -Backup `"$b`" -Adb `"$adb`" -Fastboot `"$fb`"") }
    }
}
function Start-Side {
    if ($tab -eq 'tools') { Start-Recovery; return }
    if ($tab -eq 'update' -or $steps[$cur].Id -eq 'files') { Start-Job1 side @("$ps installer\prepare.ps1 -Compiler") -Admin; return }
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

# ---------------------------------------------------------------- tab "Update"
$tab = 'install'; $shown = ''; $look = ''; $dirty = $false; $phone = $null; $plan = @(); $repFile = "$work\phone.json"; $ukit = "$work\update\kit"
function Get-Version([string]$file) { $m = if (Test-Path $file) { [regex]::Match([IO.File]::ReadAllText($file), '(?m)^## (\d+(?:\.\d+)+)') }; if ($m.Success) { [version]$m.Groups[1].Value } }
function Test-Newer($a, $b) { $x = $null; $y = $null; if (-not [version]::TryParse("$a", [ref]$x)) { return $false }; if (-not [version]::TryParse("$b", [ref]$y)) { return $true }; $x -gt $y }
# What the phone has against what this folder has. A phone that cannot tell yet gets everything; it leaves out by itself what it has already
function Get-Plan {
    $l = [IO.File]::ReadAllText("$repo\build\packages.json") | ConvertFrom-Json; $known = $phone -and $phone.format -eq 1; $script:boot = [bool]$phone -and $l.boot.version -gt [math]::Max(1, [int]"0$($phone.boot)")
    foreach ($p in $l.packages) {
        $c = if ($p.cat) { $p.cat } else { "$($p.name).cat" }; $h = if ($known) { "$($phone.drivers.($c.ToLower()))" } else { '' }
        $st = if (-not $phone) { '' } elseif (-not $known) { 'not known' } elseif (-not $h) { 'missing' } elseif (Test-Newer $p.version $h) { 'update' } elseif (Test-Newer $h $p.version) { 'newer' } else { 'same' }
        [pscustomobject]@{ Name = $p.name; What = $p.what; Have = $(if ($h) { $h } elseif ($phone) { '-' } else { '' }); New = $p.version; State = $st; Todo = $st -in 'not known', 'missing', 'update'; Color = $(if ($st -in 'missing', 'update') { '#FFC661' } elseif ($st -eq 'same') { '#8FD6A8' } else { '#AEB8C6' }) }
    }
}
function Test-News { $net = Get-Version "$work\newest.md"; $net -and $net -gt (Get-Version "$repo\CHANGES.md") }
# Is there a newer version on GitHub? Shown on both tabs. It touches nothing else on the page, because the answer comes in while somebody is reading or typing
function Show-News {
    $here = Get-Version "$repo\CHANGES.md"; $net = Get-Version "$work\newest.md"; $n = $net -and $net -gt $here
    $ui.News.Visibility = $(if ($n -and $tab -ne 'update') { 'Visible' } else { 'Collapsed' }); $ui.NewsT.Text = "Version $net is on GitHub, this folder has $here. Your backup, downloads and finished steps stay."
    $ui.UpdGet.Visibility = $(if ($n) { 'Visible' } else { 'Collapsed' }); $ui.UpdHere.Text = "Version $here$(if ($n) { ". Version $net is on GitHub" } elseif ($look -eq 'busy') { ', looking on GitHub ...' } elseif ($look -eq 'failed') { ', GitHub was not reached' } elseif ($net) { ', the newest one' })"
    foreach ($b in 'NewsGet', 'UpdGet') { $ui[$b].IsEnabled = -not $job }
}
# The phone is there, but without its Windows running: the update goes straight into its storage
function Test-Away { -not $ui.Fix.IsChecked -and $shared.Phone -in 'storage', 'fastboot', 'recovery' }
function Show-Update {
    $away = Test-Away; $script:shown = "$($shared.Phone)"
    $here = Get-Version "$repo\CHANGES.md"; $ui.UpdList.Visibility = $(if ($job) { 'Collapsed' } else { 'Visible' }); $script:plan = @(Get-Plan); $todo = @($plan | Where-Object Todo); $b = Test-Backup
    $fix = [bool]$ui.Fix.IsChecked; $ui.Fix.IsEnabled = -not $job; $ui.Head.Text = $(if ($fix) { 'Repair and update the phone' } else { 'Update the phone' })
    $ui.Text.Text = $(if ($fix) { 'Puts all drivers, settings and start files of this version into the phone''s Windows from outside. Windows, your programs and your files stay. Bring the phone to fastboot (hold Volume Down while it starts) or to the recovery.' } else { 'For a phone that has this Windows already. Brings new drivers, settings and features; Windows, your programs and your files stay. The phone may be running Windows, or be in Mass Storage Mode or fastboot; this window sees which. It restarts once.' })
    $new = -not $phone.project -or (Test-Newer $here $phone.project)
    $ui.UpdPhone.Text = $(if ($away) { "$(if ($shared.Phone -eq 'storage') { 'In Mass Storage Mode' } elseif ($shared.Phone -eq 'fastboot') { 'In fastboot' } else { 'In the recovery' }). The update goes straight into its Windows and leaves out what is there already" } elseif (-not $phone) { 'Not looked at yet. Connect it with Windows running, then press the button' } elseif ($phone.format -ne 1) { 'Has an older version that cannot tell what is installed' } else { "Version $(if ($phone.project) { $phone.project } else { 'older than 2027.1.2' }), $($todo.Count) of $($plan.Count) drivers need an update$(if ($boot) { ', and the start image' })" })
    $ui.UpdBackT.Text = $(if ($b) { "$($b.Substring(0, 1).ToUpper())$($b.Substring(1))" } else { $S.Backup }); $ui.UpdList.ItemsSource = @($plan | Sort-Object { -not $_.Todo }, { $_.State -ne 'newer' })
    foreach ($x in 'Files', 'Space', 'Have', 'Next') { $ui[$x].Visibility = 'Collapsed' }; $ui.Side.Visibility = $(if ($needCompiler) { 'Visible' } else { 'Collapsed' }); $ui.Side.Content = 'Install the compiler'; $ui.Side.IsEnabled = -not $job
    $script:can = [bool]$phone -and -not $b -and ($todo.Count -or $new -or $boot); if ($fix -or $away -or ($phone -and (Test-News))) { $script:can = -not $b }; $ui.Go.Content = $(if ($fix) { 'Repair the phone' } else { 'Update the phone' }); $ui.Go.IsEnabled = -not $job -and $can; foreach ($x in 'UpdNet', 'UpdLook', 'UpdBack') { $ui[$x].IsEnabled = -not $job }; if ($away) { $ui.UpdLook.IsEnabled = $false }
    if ($fix -or $away) { if ($b) { Set-Note 'Choose the backup of this phone first. The drivers are built with its keys.' '#8A5A00' } else { Set-Note '' } } elseif ($phone -and -not $can -and -not $b) { Set-Note 'The phone is up to date.' '#1F4D36' } elseif ($phone -and $b) { Set-Note 'Choose the backup of this phone first. The update is built with its keys.' '#8A5A00' } else { Set-Note '' }; Show-Steps
}
function Start-Update {
    if (-not $can) { return }; if (Test-Place) { Set-Note (Test-Place) '#7A2A2A'; return }; $todo = @($plan | Where-Object Todo | ForEach-Object Name); $q = Test-Parts
    if ($q -and -not (Confirm-It "This PC does not have all parts for building drivers yet ($q). They are downloaded now, up to 2.8 GB, from Microsoft, LLVM, Git, Qualcomm's drivers and Dell. By downloading you accept the terms of the makers.`n`nDownload them?")) { return }
    # the newest version first: only the files that changed, then it goes on by itself
    if ((Test-News) -and -not $noNews) { $script:goOn = $true; Start-Job1 u_get @("$ps installer\version.ps1 -Get$src"); return }; $script:noNews = $false
    $fix = [bool]$ui.Fix.IsChecked; $away = Test-Away
    if ($fix -and $shared.Phone -notin 'fastboot', 'recovery', 'storage', 'none') { Set-Note 'Bring the phone to fastboot (hold Volume Down while it starts) or to the recovery first.' '#7A4A12'; return }
    if ($fix -and -not (Confirm-It "This replaces the drivers, their settings and the start files of the phone's Windows. Windows itself, programs, files and accounts stay. What was still open on the phone is lost.`n`nRepair the phone?")) { return }
    if ($away -and -not (Confirm-It "The phone gets every driver and setting that is newer in this version, and the start image if it is newer. Windows, programs, files and accounts stay.`n`nWas the phone hibernated? Then what was still open there is lost.`n`nUpdate the phone?")) { return }
    New-Item -ItemType Directory -Force "$work\update" | Out-Null
    # a file of the backup that is cut off would only show in the middle of building. The repair fetches it from the phone
    $how = if (($fix -or $away) -and $shared.Phone -ne 'storage') { "-Adb `"$(Get-Tool adb)`" -Fastboot `"$(Get-Tool fastboot)`"" } else { '-Check' }
    $c = @("$ps installer\prepare.ps1", "$ps partition\complete_backup.ps1 -Backup `"$($S.Backup)`" $how"); if ($q) { $c += "`"$py`" -I build\get.py --yes", "$ps build\make_cert.ps1" }
    $clean = "if exist `"$ukit`" rmdir /s /q `"$ukit`""; if ($fix -or $away) { Start-Job1 $(if ($fix) { 'u_kit' } else { 'u_mkit' }) ($c + $clean + "`"$py`" -I build\kit.py --backup `"$($S.Backup)`" --country $($S.Country) --out `"$ukit`""); return }      # a complete one; the rest: Complete-Update
    $c += $clean, "`"$py`" -I build\kit.py --backup `"$($S.Backup)`" --country $($S.Country) --out `"$ukit`" $(if (-not $boot) { '--no-boot ' })--update $($todo -join ' ')", "$ps installer\phone.ps1 -Send `"$ukit`" -Read `"$repFile`"", "rmdir /s /q `"$ukit`""
    Start-Job1 u_update $c
}
function Complete-Update([string]$id, [bool]$ok, [string]$text) {
    if ($id -in 'u_look', 'u_update', 'u_follow', 'u_wait') { $script:phone = if (Test-Path $repFile) { try { [IO.File]::ReadAllText($repFile) | ConvertFrom-Json } catch { $null } } }; $all = $ui.Log.Text
    if ($id -eq 'u_get') {
        $go = $goOn; $script:goOn = $false
        if (-not $ok) { $script:noNews = $go }
        elseif ($all -notmatch 'NEW WINDOW') { Show-Page; Set-Note "Version $(Get-Version "$repo\CHANGES.md") is in this folder now." '#1F4D36'; if ($go -and $can) { Start-Update }; return }
    }
    # only when the window itself has changed it has to open again
    if ($id -eq 'u_get' -and $ok -and $all -match 'NEW VERSION READY') { Start-Process "$repo\Install.cmd" -ArgumentList "-Open $tab -Fresh" -WindowStyle Hidden; $win.Close(); return }
    # building needs your own account (the certificate is there), writing to the phone's storage needs the administrator
    if ($id -eq 'u_kit' -and $ok) { Start-Job1 u_fix @("$ps `"$ukit\setup\install.ps1`" -Repair -Yes -Fastboot `"$(Get-Tool fastboot)`" -Adb `"$(Get-Tool adb)`" -Backup `"$($S.Backup)`"") -Admin; return }
    if ($id -eq 'u_mkit' -and $ok) { Start-Job1 u_put @("$ps `"$ukit\setup\install.ps1`" -Update -Yes -Fastboot `"$(Get-Tool fastboot)`" -Adb `"$(Get-Tool adb)`" -Backup `"$($S.Backup)`"") -Admin; return }
    if ($id -eq 'u_put' -and $ok) { Start-Job1 u_wait @("$ps installer\phone.ps1 -Follow `"$ukit`" -Update -Read `"$repFile`"", "rmdir /s /q `"$ukit`""); return }
    # from here on the phone works alone; the window goes on showing what it does
    if ($id -eq 'u_fix' -and $ok) { Start-Job1 u_follow @("$ps installer\phone.ps1 -Follow `"$ukit`" -Read `"$repFile`"", "rmdir /s /q `"$ukit`""); Set-Note 'The phone goes on by itself and restarts once or twice. Leave it alone and the cable in; this window shows how far it is.'; return }
    if ($id -eq 'u_net') { $script:look = $(if ($ok) { 'ok' } else { 'failed' }) }
    Show-Page; if (-not $ok) { if ($needCompiler -and $id -in 'u_update', 'u_kit', 'u_mkit') { Set-Note "Microsoft's free compiler is missing. Press `"Install the compiler`" (about 3 GB, you accept Microsoft's licence with it), then try again." '#8A5A00' } else { $m = [regex]::Matches($all, '(?m)^(?:STOP|\S+ STOPPED): (.+)$'); Set-Note $(if ($m.Count) { $m[$m.Count - 1].Groups[1].Value.Trim() } else { 'That did not work. The last lines below say why. You can try again.' }) '#7A2A2A' }; if ($noNews) { $ui.Note.Text += ' Press the button again to go on with the version in this folder.' } }
    elseif ($id -eq 'u_follow') { $ui.Fix.IsChecked = $false; Show-Page; Set-Note 'Repaired. The phone has checked itself, everything is right.' '#1F4D36' }
    elseif ($id -in 'u_update', 'u_wait') { Set-Note 'Updated. The phone has checked itself, everything is right.' '#1F4D36' }
    elseif ($id -eq 'u_net') { $n = Get-Version "$work\newest.md"; if ($n -gt (Get-Version "$repo\CHANGES.md")) { Set-Note "Version $n is there. What is new stands below; `"Get the new version`" brings it into this folder." '#8A5A00' } else { Set-Note 'You have the newest version.' '#1F4D36' } }
}

# ---------------------------------------------------------------- tab "Tools"
$parts = @(); $listed = ''; $partFile = "$work\parts.json"
$own = 'persist', 'modemst1', 'modemst2', 'fsg', 'fsc'      # nobody can give these to you again
$about = @{ gpt = 'partition tables of all storage units'; persist = 'calibration of sensors and radio, only for this phone'; modemst1 = 'radio data, only for this phone'; modemst2 = 'radio data, only for this phone'; fsg = 'radio data, only for this phone'; fsc = 'radio data, only for this phone'
    boot = 'start image (kernel of Android, or the one of Windows)'; init_boot = 'first files of Android'; vendor_boot = 'drivers for the start of Android'; recovery = 'recovery'; super = 'Android itself (system, vendor, product)'; vbmeta = 'checksums of the Android images'; vbmeta_system = 'checksums of the Android images'; dtbo = 'description of the hardware'
    modem = 'firmware of modem and Wi-Fi'; bluetooth = 'firmware of Bluetooth'; dsp = 'programs of the audio and sensor processors'; abl = 'bootloader (fastboot)'; xbl = 'first bootloader'; xbl_config = 'settings of the first bootloader'; tz = 'secure world'; hyp = 'hypervisor'; uefi = 'firmware that starts the bootloader'; esp = 'start files of Windows'; metadata = 'keys of Android''s data partition'; misc = 'notes for the next start' }
function Format-Size([double]$n) { if ($n -ge 1GB) { "$([math]::Round($n / 1GB, 1)) GB" } elseif ($n -ge 1MB) { "$([math]::Round($n / 1MB, 1)) MB" } else { "$([math]::Round($n / 1KB)) KB" } }
function Get-Ticked { @($ui.ToolList.Children | Where-Object { $_.IsChecked } | ForEach-Object { $_.Tag }) }
function Show-Ticked {
    $k = @(Get-Ticked); $ui.ToolSum.Text = $(if (-not $parts) { '' } elseif ($k) { "$($k.Count) ticked, $(Format-Size ($k | Measure-Object Size -Sum).Sum)" } else { "$($parts.Count) to choose from" })
    if ($tab -eq 'tools' -and (Get-Tool adb)) { $ui.Go.IsEnabled = -not $job -and $shared.Phone -eq 'recovery' -and $k.Count -gt 0 }
}
function Set-Parts($l) {
    $script:parts = @($l | Sort-Object { $_.Name -notin $own }, { $_.Name -ne 'gpt' }, { $_.Name }); $ui.ToolList.Children.Clear()
    foreach ($p in $parts) {
        $c = New-Object Windows.Controls.CheckBox; $c.Tag = $p; $c.Foreground = $win.Foreground; $c.Margin = '0,3,0,3'; $c.VerticalContentAlignment = 'Center'; [Windows.Automation.AutomationProperties]::SetName($c, $p.Name); $s = New-Object Windows.Controls.StackPanel; $s.Orientation = 'Horizontal'
        foreach ($q in @($p.Name, 170, '#E9EDF2'), @((Format-Size $p.Size), 80, '#AEB8C6'), @("$($about[($p.Name -replace '_[ab]$', '')])", 380, '#AEB8C6')) { $x = New-Object Windows.Controls.TextBlock; $x.Text = $q[0]; $x.Width = $q[1]; $x.Foreground = Get-Color $q[2]; $x.FontSize = 13; [void]$s.Children.Add($x) }
        $c.Content = $s; $c.Add_Checked({ Show-Ticked }); $c.Add_Unchecked({ Show-Ticked }); [void]$ui.ToolList.Children.Add($c)
    }
}
function Show-Tools {
    $script:shown = "$($shared.Phone)"; $w = $shared.Phone; $r = $w -eq 'recovery'; $adb = [bool](Get-Tool adb); foreach ($x in 'Files', 'Space', 'Have', 'Next') { $ui[$x].Visibility = 'Collapsed' }; $ui.Head.Text = 'Back up or save partitions'; $ui.ToolDir.Text = $S.Saved
    $ui.Text.Text = "Saves partitions of the phone to this PC, apart from the installation: all of them as a full backup (about 11 GB, without your apps, photos and files), or only the ones you tick. Every file is compared with the phone afterwards. Keep them private: they can hold data that belongs to this one phone.`n`n" + $(
        if (-not $adb) { 'First fetch adb and fastboot, the small programs that talk to the phone (8 MB from Google). By downloading you accept Google''s terms.' } elseif ($r) { 'The phone is in the recovery.' } elseif ($w -in 'fastboot', 'device') { 'The phone has to be in the recovery. Press "Start the recovery".' }
        elseif ($w -eq 'sideload') { 'This recovery gives the PC no access. Another one is needed, such as OrangeFox or TWRP.' } else { 'The phone has to be in the recovery (OrangeFox or TWRP): switch it off, then hold Volume Up and Power. Does Windows start by itself on it? Then bring it to fastboot first: hold Volume Down while it starts.' })
    $ui.ToolBox.Visibility = $(if ($job -or (-not $parts -and -not $r)) { 'Collapsed' } else { 'Visible' }); $ui.Go.Content = $(if ($adb) { 'Save the ticked ones' } else { 'Fetch adb and fastboot' }); $ui.Go.IsEnabled = -not $job -and -not $adb; $ui.ToolAll.Visibility = $(if ($adb) { 'Visible' } else { 'Collapsed' }); $ui.ToolAll.IsEnabled = -not $job -and $r
    $ui.Side.Visibility = $(if ($adb -and $w -in 'fastboot', 'device') { 'Visible' } else { 'Collapsed' }); $ui.Side.Content = 'Start the recovery'; $ui.Side.IsEnabled = -not $job; $ui.ToolLook.IsEnabled = $r; foreach ($x in 'ToolDirB') { $ui[$x].IsEnabled = -not $job }; Set-Note ''; Show-Ticked; Show-Steps
}
function Read-Parts { $script:listed = "$($shared.Serial)"; Remove-Item -LiteralPath $partFile -Force -ErrorAction SilentlyContinue; Start-Job1 t_list @("$ps partition\save_partitions.ps1 -List `"$partFile`" -Adb `"$(Get-Tool adb)`"") }
function Start-Save([switch]$All) {
    $adb = Get-Tool adb; if (-not $adb) { Start-Job1 t_get @("$ps installer\prepare.ps1 -PhoneTools"); return }; if ($shared.Phone -ne 'recovery') { return }
    $k = @(Get-Ticked | ForEach-Object Name); if (-not $All -and -not $k) { return }; $to = "$($S.Saved.TrimEnd('\'))\$(if ($All) { 'backup' } else { 'partitions' })_$(Get-Date -Format yyyyMMdd_HHmmss)"
    Start-Job1 $(if ($All) { 't_all' } else { 't_parts' }) @("$ps partition\save_partitions.ps1 -Out `"$to`" $(if ($All) { '-All' } else { "-Only $($k -join ',')" }) -Adb `"$adb`"")
}
function Start-Recovery {
    if ($shared.Phone -eq 'device') { Start-Job1 t_rec @("`"$(Get-Tool adb)`" reboot recovery"); return }; if ($shared.Phone -ne 'fastboot') { return }; $fb = Get-Tool fastboot
    # the recovery starts with the kernel in boot_a. With the start image of Windows there, Windows would start instead
    $a = [Windows.MessageBox]::Show($win, "Does Windows start by itself on this phone?`n`nYes: the recovery needs Android's start image. It is written from your backup in place of the one of Windows. Windows then does not start any more until you bring it back: tab `"Update`", tick `"Repair`".`n`nNo: nothing is written, the recovery is just started.", 'Poco F6', 'YesNoCancel', 'Question', 'Cancel')
    if ($a -eq 'No') { Start-Job1 t_rec @("`"$fb`" reboot recovery") }
    if ($a -eq 'Yes') { $m = Test-Backup; if ($m) { Set-Note "This needs the backup of this phone, and $m. Choose it in the tab `"Update`" first." '#7A4A12' } else { Start-Job1 t_rec @("`"$fb`" flash boot_a `"$($S.Backup)\boot_a.img`"", "`"$fb`" reboot recovery") } }
}
function Complete-Tools([string]$id, [bool]$ok) {
    $all = $ui.Log.Text; if ($id -eq 't_list' -and $ok) { try { Set-Parts ([IO.File]::ReadAllText($partFile) | ConvertFrom-Json).parts } catch { $ok = $false } }; Show-Page
    if (-not $ok) { $m = [regex]::Matches($all, '(?m)^STOP: (.+)$'); Set-Note $(if ($m.Count) { $m[$m.Count - 1].Groups[1].Value.Trim() } else { 'That did not work. The last lines below say why. You can try again.' }) '#7A2A2A'; return }
    $f = [regex]::Match($all, '(?m)^SAVED: .* in (.+?)\r?$').Groups[1].Value
    if ($id -eq 't_get') { Set-Note 'Ready. Now bring the phone to the recovery.' '#1F4D36' } elseif ($id -eq 't_rec') { Set-Note 'The recovery starts. The list of partitions appears by itself when it is there.' } elseif ($id -eq 't_parts') { Set-Note "Saved, and the same as on the phone:`n$f" '#1F4D36' }
    elseif ($id -eq 't_all') { Set-Note "The backup is complete, and the same as on the phone:`n$f`n$(if ($all -match '(?m)^NOTE: ') { 'The phone is divided for Windows already. For installing, the backup from before that is still the one to use.' } else { 'Copy it to a second place. In the tab "Install" you can use it with "I already have one".' })" '#1F4D36' }
}
function Set-Tab([string]$t) { $script:tab = $t; $ui.Log.Clear(); Show-Page }

# Where is the phone? Asked in the background every two seconds, but never while a step is running
$shared = [hashtable]::Synchronized(@{ Tools = $S.Tools; Phone = ''; Serial = ''; Pause = $false; Stop = $false })
$rs = [runspacefactory]::CreateRunspace(); $rs.Open(); $rs.SessionStateProxy.SetVariable('h', $shared); $bg = [powershell]::Create(); $bg.Runspace = $rs
[void]$bg.AddScript({ $turn = 0; while (-not $h.Stop) { if (-not $h.Pause -and $h.Tools) { $r = 'none'; $n = ''; foreach ($q in @('fastboot', 'devices'), @('adb', 'devices')) { foreach ($e in '.exe', '.cmd') { $f = "$($h.Tools)\$($q[0])$e"; if (Test-Path $f) { $o = (cmd.exe /c "`"$f`" $($q[1]) 2>&1") -join "`n"; if ($q[0] -eq 'fastboot' -and $o -match '(?m)^(\S+)\s+fastboot') { $n = $Matches[1]; $r = 'fastboot' } elseif ($o -match '(?m)^(\S+)\s+(recovery|sideload|unauthorized|device)\s*$') { $n = $Matches[1]; $r = $Matches[2] }; break } }; if ($r -ne 'none') { break } }; if ($r -eq 'none' -and ($h.Phone -notin 'windows', 'storage' -or $turn++ % 3 -eq 0)) { $u = @(Get-CimInstance Win32_PnPEntity -Filter "(DeviceID LIKE 'USB\\VID[_]1209&PID[_]000%' OR DeviceID LIKE 'USBSTOR\\DISK&VEN[_]QUALCOMM&PROD[_]MMC[_]STORAGE%') AND Present = TRUE" -ErrorAction SilentlyContinue); if ($u.Count) { $r = $(if ($u[0].DeviceID -like 'USBSTOR*') { 'storage' } else { 'windows' }) } } elseif ($r -eq 'none') { $r = $h.Phone }; $h.Serial = $n; $h.Phone = $r }; Start-Sleep 2 } }); [void]$bg.BeginInvoke()
# Is there a newer version? Asked once per start, beside everything else. The answer goes into a file of its own and is taken over when no step is running
$ask = @{ List = "$work\newest_now.md" }; if ($From) { $ask.From = $From }; $src = $(if ($From) { " -From `"$From`"" })
if (-not $Pictures) { $look = 'busy'; $nrs = [runspacefactory]::CreateRunspace(); $nrs.Open(); $nrs.SessionStateProxy.SetVariable('h', $shared); $nbg = [powershell]::Create(); $nbg.Runspace = $nrs; [void]$nbg.AddScript({ param($v, $a) try { & $v -Check @a | Out-Null; $h.News = $(if ($LASTEXITCODE -eq 0) { 'ok' } else { 'failed' }) } catch { $h.News = 'failed' } }).AddArgument("$repo\installer\version.ps1").AddArgument($ask); [void]$nbg.BeginInvoke() }
function Read-News { $a = $shared.News; $shared.News = ''; if ($a -eq 'ok') { try { Move-Item -LiteralPath $ask.List "$work\newest.md" -Force } catch { $a = 'failed' } }; $script:look = $a; Show-News }
$names = @{ none = 'not found'; windows = 'running Windows'; storage = 'in Mass Storage Mode'; fastboot = 'in fastboot'; recovery = 'in the recovery'; device = 'running Android'; unauthorized = 'please allow this PC on the phone'; sideload = 'in a recovery without access for the PC'; '' = 'looking ...' }

foreach ($k in 'Backup', 'Iso', 'Country') { $ui[$k].Text = $S[$k] }
foreach ($k in 'Backup') { $ui["${k}B"].Tag = $k; $ui["${k}B"].Add_Click({ $d = New-Object Windows.Forms.FolderBrowserDialog; if ($d.ShowDialog() -eq 'OK') { $ui[$this.Tag].Text = $d.SelectedPath } }) }
foreach ($k in 'Backup', 'Iso', 'Country') { $ui[$k].Add_TextChanged({ if ($job -or $tab -ne 'install' -or $steps[$cur].Id -ne 'files') { return }; $d = $false; foreach ($n in 'Backup', 'Iso', 'Country') { if ($ui[$n].Text.Trim().Trim('"') -ne $S[$n]) { $d = $true } }; if ($d -ne $dirty) { $script:dirty = $d; Show-Page } }) }      # changed, but not prepared with it: nothing further opens
$ui.IsoB.Add_Click({ $d = New-Object Microsoft.Win32.OpenFileDialog; $d.Filter = 'Windows image|*.iso'; if ($d.ShowDialog()) { $ui.Iso.Text = $d.FileName } })
$ui.TabI.Add_Click({ Set-Tab 'install' }); $ui.TabU.Add_Click({ Set-Tab 'update' }); $ui.TabT.Add_Click({ Set-Tab 'tools' }); $ui.UpdNet.Add_Click({ Start-Job1 u_net @("$ps installer\version.ps1 -Check$src") }); foreach ($b in 'UpdGet', 'NewsGet') { $ui[$b].Add_Click({ Start-Job1 u_get @("$ps installer\version.ps1 -Get$src") }) }
$ui.UpdLook.Add_Click({ Start-Job1 u_look @("$ps installer\phone.ps1 -Read `"$repFile`"") }); $ui.UpdBack.Add_Click({ Use-Backup }); $ui.Fix.Add_Checked({ Show-Page }); $ui.Fix.Add_Unchecked({ Show-Page })
$ui.ToolDirB.Add_Click({ $d = New-Object Windows.Forms.FolderBrowserDialog; $d.Description = 'Where to save the partitions'; if (Test-Path -LiteralPath $S.Saved) { $d.SelectedPath = $S.Saved }; if ($d.ShowDialog() -eq 'OK') { $S.Saved = $d.SelectedPath; Save-Settings; $ui.ToolDir.Text = $S.Saved } })
$ui.ToolOwn.Add_Click({ foreach ($c in $ui.ToolList.Children) { if ($c.Tag.Name -in $own) { $c.IsChecked = $true } } }); $ui.ToolNone.Add_Click({ foreach ($c in $ui.ToolList.Children) { $c.IsChecked = $false } }); $ui.ToolLook.Add_Click({ Read-Parts }); $ui.ToolAll.Add_Click({ Start-Save -All })
$ui.Go.Add_Click({ Start-Step }); $ui.Side.Add_Click({ Start-Side }); $ui.Have.Add_Click({ Use-Backup }); $ui.Only.Add_Checked({ Show-Space }); $ui.Next.Add_Click({ Update-Results; if (Test-Done $cur) { $script:cur++ }; Show-Page }); $ui.Size.Add_ValueChanged({ Show-Space }); $ui.Keep.Add_Checked({ Show-Space }); $ui.Drop.Add_Checked({ Show-Space })
$timer = New-Object Windows.Threading.DispatcherTimer; $timer.Interval = [TimeSpan]::FromMilliseconds(300); $timer.Add_Tick({ $ui.Phone.Text = $(if ($job) { 'busy with this step' } else { $names["$($shared.Phone)"] }); if ($job) { $gone = try { $job.HasExited } catch { $false }; Read-Output; if ($job -and $gone) { $script:quiet++; if ($quiet -gt 5) { [IO.File]::AppendAllText($out, "The step ended without a result.`r`nEXIT=1`r`n") } } else { $script:quiet = 0 } } elseif ($shared.News) { Read-News } elseif ($tab -eq 'tools' -and $shared.Phone -eq 'recovery' -and $shared.Serial -and $shared.Serial -ne $listed) { Set-Parts @(); Read-Parts } elseif ($tab -ne 'install' -and "$($shared.Phone)" -ne $shown) { $t = $ui.Note.Text; $c = $ui.NoteB.Background; if ($tab -eq 'update') { Show-Update } else { Show-Tools }; if ($t -and $t -ne 'The phone is up to date.') { $ui.Note.Text = $t; $ui.NoteB.Background = $c; $ui.NoteB.Visibility = 'Visible' } } })
$win.Add_Closing({ if ($job -and -not (Confirm-It "A step is still running. Closing the window does not stop it; open the installer again to see how far it is.`n`nClose anyway?")) { $_.Cancel = $true } })
# settings of a window from before 2027.1.2 do not know which backup was checked and which kit is on the phone
if ($S.Done -contains 'backup' -and -not $S.Checked) { $S.Checked = $S.Backup }; if ($S.Done -contains 'win' -and -not $S.WinKit) { $S.WinKit = $S.Kit }
Update-Results; while ($cur -lt $steps.Count - 1 -and (Test-Done $cur)) { $cur++ }; $tab = $Open; if ($Report) { $phone = [IO.File]::ReadAllText($Report) | ConvertFrom-Json }; Show-Page; if ($Fresh) { Set-Note "This installer is version $(Get-Version "$repo\CHANGES.md") now." '#1F4D36' }
if ($Pictures) {
    $win.WindowStartupLocation = 'Manual'; $win.Left = -3000; $win.ShowInTaskbar = $false; $win.Show(); $q = { param($n) $win.UpdateLayout(); $r = New-Object Windows.Media.Imaging.RenderTargetBitmap([int]$win.ActualWidth, [int]$win.ActualHeight, 96, 96, [Windows.Media.PixelFormats]::Pbgra32); $r.Render($win); $e = New-Object Windows.Media.Imaging.PngBitmapEncoder; $e.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($r)); $f = [IO.File]::Create("$Pictures\$n.png"); $e.Save($f); $f.Close() }
    if ($Open -eq 'tools' -and (Test-Path $partFile)) { $shared.Phone = 'recovery'; Set-Parts ([IO.File]::ReadAllText($partFile) | ConvertFrom-Json).parts; Show-Page }
    if ($Open -ne 'install') { & $q $Open; $win.Close() } else { for ($i = 0; $i -lt $steps.Count; $i++) { $script:cur = $i; Show-Page; & $q "page$($i + 1)"; if ($steps[$i].Id -eq 'room') { $ui.Drop.IsChecked = $true; Show-Space; & $q 'page5b' } }; $win.Close() }
} else {
    # whatever goes wrong behind a button: say it, and keep the window open
    $win.Dispatcher.Add_UnhandledException({ $_.Handled = $true; $m = $_.Exception.GetBaseException().Message; try { [IO.File]::AppendAllText("$work\installer_error.log", "$(Get-Date -Format s) $($_.Exception)`r`n") } catch { }; Set-Note "Something went wrong: $m`nDetails are in work\installer_error.log." '#7A2A2A' })
    if (Resume-Job) { Show-Page; Set-Note 'This step kept running while the window was closed. It goes on here ...' }; $timer.Start(); [void]$win.ShowDialog()
}
$shared.Stop = $true; $timer.Stop()
