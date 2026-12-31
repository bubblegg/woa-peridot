# builds the layer in front of the Direct3D driver (drivers\f6vid\dx):  build\layer.ps1
#   f6dx11.dll    ARM64X: for ARM64 and x64 programs, f6dx11x86.dll for 32-bit programs
param([Parameter(Mandatory)][string]$Sdk, [Parameter(Mandatory)][string]$Llvm, [Parameter(Mandatory)][string]$Msvc, [Parameter(Mandatory)][string]$Out)   # called by build\kit.py
$ErrorActionPreference='Stop'
$s=$Sdk; $inc="$s\microsoft.windows.sdk.cpp\c\Include\10.0.28000.0"; $wdk="$s\microsoft.windows.wdk.arm64\c\Include\10.0.28000.0"; $vc=$Msvc; $bin="$Llvm\bin"
$src=(Split-Path $PSScriptRoot)+'\drivers\f6vid'; $o=$Out; New-Item -ItemType Directory -Force $o | Out-Null; [IO.File]::WriteAllText("$o\f6dx11.def","EXPORTS`r`n  OpenAdapter10_2`r`n")
$files="$src\dx\dxlayer.cpp","$src\user\vstream.cpp","$src\user\vdec.cpp"; $libs='kernel32.lib','advapi32.lib','user32.lib','cfgmgr32.lib'
# Windows shows programs the version of this file as the driver's version: the same as Qualcomm's file
[IO.File]::WriteAllText("$o\version.rc","1 VERSIONINFO`r`nFILEVERSION 31,0,148,0`r`nPRODUCTVERSION 31,0,148,0`r`nFILEOS 0x40004`r`nFILETYPE 3`r`nFILESUBTYPE 4`r`nBEGIN`r`nBLOCK `"StringFileInfo`"`r`nBEGIN`r`nBLOCK `"040904b0`"`r`nBEGIN`r`nVALUE `"FileDescription`", `"Video decoding in front of the Direct3D 11 driver`"`r`nVALUE `"FileVersion`", `"31.0.148.0`"`r`nVALUE `"ProductVersion`", `"31.0.148.0`"`r`nEND`r`nEND`r`nBLOCK `"VarFileInfo`"`r`nBEGIN`r`nVALUE `"Translation`", 0x409, 1200`r`nEND`r`nEND`r`n")
& "$bin\llvm-rc.exe" /nologo "/fo$o\version.res" "$o\version.rc"; if($LASTEXITCODE){ throw 'version' }
function Build-Objects($target,$name){ $d="$o\$name"; New-Item -ItemType Directory -Force $d | Out-Null
  $a=@("--target=$target",'/nologo','/c','/O2','/MT','/EHsc','/GS','/std:c++20','/DUNICODE','/D_UNICODE','/D_CRT_SECURE_NO_WARNINGS','-Wno-everything','/imsvc',"$vc\include",'/imsvc',"$inc\ucrt",'/imsvc',"$inc\um",'/imsvc',"$inc\shared",'/imsvc',"$wdk\um",'/imsvc',"$wdk\shared",'/imsvc',"$wdk\km")+$files+@("/Fo$d\")
  & "$bin\clang-cl.exe" $a; if($LASTEXITCODE){ throw "$name did not compile" }; Get-ChildItem "$d\*.obj" | ForEach-Object FullName }
$l="$s\microsoft.windows.sdk.cpp.arm64\c"
$x=@(Build-Objects 'aarch64-pc-windows-msvc' 'arm64')+@(Build-Objects 'arm64ec-pc-windows-msvc' 'arm64ec')+@("$o\version.res")
  $a=@('/nologo','/dll','/machine:arm64x',"/def:$o\f6dx11.def","/defarm64native:$o\f6dx11.def","/out:$o\f6dx11.dll",'/opt:ref','/opt:icf','/dynamicbase','/nxcompat')+$x+$libs+("$vc\lib\arm64ec","$vc\lib\arm64","$l\um\arm64","$l\ucrt\arm64" | ForEach-Object { "/libpath:$_" }); & "$bin\lld-link.exe" $a; if($LASTEXITCODE){ throw 'ARM64X did not link' }
$r=& "$PSScriptRoot\layer_x86.ps1" -Sdk $Sdk -Llvm $Llvm -Msvc $Msvc -Out $Out
Get-ChildItem "$o\*.dll" | ForEach-Object { "$($_.Name) $($_.Length)" }
