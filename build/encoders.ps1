# The encoders for Windows' media programs (drivers\f6vid\mft): f6enc.dll (ARM64X: ARM64 and x64 programs) and f6encx86.dll (32-bit programs):  build\encoders.ps1
param([Parameter(Mandatory)][string]$Sdk, [Parameter(Mandatory)][string]$Llvm, [Parameter(Mandatory)][string]$Msvc, [Parameter(Mandatory)][string]$Out)   # called by build\kit.py
$ErrorActionPreference='Stop'
$s=$Sdk; $bin="$Llvm\bin"; $inc="$s\microsoft.windows.sdk.cpp\c\Include\10.0.28000.0"; $l="$s\microsoft.windows.sdk.cpp.arm64\c"; $src=(Split-Path $PSScriptRoot)+'\drivers\f6vid'; $o=$Out; New-Item -ItemType Directory -Force $o | Out-Null
$vc=$Msvc
$files="$src\mft\f6enc.cpp","$src\user\vstream.cpp","$src\user\venc.cpp"
[IO.File]::WriteAllText("$o\f6enc.def","EXPORTS`r`n  DllGetClassObject PRIVATE`r`n  DllCanUnloadNow PRIVATE`r`n")
[IO.File]::WriteAllText("$o\version.rc","1 VERSIONINFO`r`nFILEVERSION 1,0,0,0`r`nPRODUCTVERSION 1,0,0,0`r`nFILEOS 0x40004`r`nFILETYPE 2`r`nBEGIN`r`nBLOCK `"StringFileInfo`"`r`nBEGIN`r`nBLOCK `"040904b0`"`r`nBEGIN`r`nVALUE `"FileDescription`", `"Poco F6 video encoders`"`r`nVALUE `"FileVersion`", `"1.0.0.0`"`r`nEND`r`nEND`r`nBLOCK `"VarFileInfo`"`r`nBEGIN`r`nVALUE `"Translation`", 0x409, 1200`r`nEND`r`nEND`r`n")
& "$bin\llvm-rc.exe" /nologo "/fo$o\version.res" "$o\version.rc"; if($LASTEXITCODE){ throw 'version' }
function Build-Obj([string]$target,[string]$d){
  New-Item -ItemType Directory -Force $d | Out-Null
  $a=@("--target=$target",'/nologo','/c','/O2','/MT','/EHsc','/GS','/std:c++17','/DUNICODE','/D_UNICODE','/D_CRT_SECURE_NO_WARNINGS','-Wno-everything','/imsvc',"$vc\include",'/imsvc',"$inc\ucrt",'/imsvc',"$inc\um",'/imsvc',"$inc\shared")+$files+"/Fo$d\"
  & "$bin\clang-cl.exe" $a; if($LASTEXITCODE){ throw "$target did not compile" }
}
&{
  Build-Obj 'aarch64-pc-windows-msvc' "$o\arm64"; Build-Obj 'arm64ec-pc-windows-msvc' "$o\arm64ec"
  $a=@('/nologo','/dll','/machine:arm64x',"/def:$o\f6enc.def","/defarm64native:$o\f6enc.def","/out:$o\f6enc.dll",'/opt:ref','/opt:icf','/dynamicbase','/nxcompat')+@(Get-ChildItem "$o\arm64\*.obj","$o\arm64ec\*.obj" | ForEach-Object FullName)+@("$o\version.res",'kernel32.lib','advapi32.lib','user32.lib','ole32.lib','cfgmgr32.lib','mfplat.lib','mfuuid.lib')+("$vc\lib\arm64ec","$vc\lib\arm64","$l\um\arm64","$l\ucrt\arm64" | ForEach-Object { "/libpath:$_" })
  & "$bin\lld-link.exe" $a; if($LASTEXITCODE){ throw 'ARM64X did not link' }
}
&{ # import libraries from the functions really asked for, C library from Windows' ucrtbase.dll, as in build_dxlayer_x86.ps1
  $d="$o\x86"; Build-Obj 'i686-pc-windows-msvc' $d; New-Item -ItemType Directory -Force "$d\s" | Out-Null
  [IO.File]::WriteAllText("$d\s\stub.c","int __acrt_initialize(void){return 1;}int __acrt_uninitialize(int t){return 1;}int __acrt_uninitialize_critical(int t){return 1;}int __acrt_thread_attach(void){return 1;}int __acrt_thread_detach(void){return 1;}const struct{unsigned a[4];} GUID_NULL={{0}};")
  & "$bin\clang-cl.exe" --target=i686-pc-windows-msvc /nologo /c /O2 /MT "$d\s\stub.c" "/Fo$d\s\stub.obj"; if($LASTEXITCODE){ throw 'stub' }
  $objs=@(Get-ChildItem "$d\*.obj" | ForEach-Object FullName)+"$d\s\stub.obj"
  $ex=& "$bin\llvm-readobj.exe" --coff-exports 'C:\Windows\SysWOW64\ucrtbase.dll' | Select-String '^\s+Name: (\S+)' | ForEach-Object { $_.Matches[0].Groups[1].Value }
  [IO.File]::WriteAllText("$d\ucrtbase.def","LIBRARY ucrtbase.dll`nEXPORTS`n"+(($ex | Where-Object { $_ -notmatch '^\?' }) -join "`n")+"`n"); & "$bin\llvm-dlltool.exe" -m i386 -d "$d\ucrtbase.def" -l "$d\ucrt.lib"
  $dlls='kernel32','advapi32','user32','cfgmgr32','ole32','mfplat','oleaut32'; $has=@{}; foreach($n in $dlls){ $has[$n]=@{}; & "$bin\llvm-readobj.exe" --coff-exports "C:\Windows\SysWOW64\$n.dll" | Select-String '^\s+Name: (\S+)' | ForEach-Object { $has[$n][$_.Matches[0].Groups[1].Value]=1 } }
  $sym=@{}; foreach($f in $objs+"$vc\lib\x86\libcmt.lib","$vc\lib\x86\libvcruntime.lib","$vc\lib\x86\libcpmt.lib"){ & "$bin\llvm-nm.exe" --undefined-only --just-symbol-name $f 2>$null | ForEach-Object { if($_ -match '^_(?:_imp__)?(\w+)@(\d+)$'){ $sym[$Matches[1]]="$($Matches[1])@$($Matches[2])" } } }
  $libs=@(); $taken=@{}; foreach($n in $dlls){ $f=@($sym.Keys | Where-Object { $has[$n][$_] -and -not $taken[$_] } | Sort-Object); if(-not $f.Count){ continue }; $f | ForEach-Object { $taken[$_]=1 }; [IO.File]::WriteAllText("$d\$n.def","LIBRARY $n.dll`nEXPORTS`n"+(($f | ForEach-Object { $sym[$_] }) -join "`n")+"`n"); & "$bin\llvm-dlltool.exe" -m i386 -k -d "$d\$n.def" -l "$d\$n.lib"; $libs+="$d\$n.lib" }
  [IO.File]::WriteAllText("$d\f6enc.def","EXPORTS`r`n  DllGetClassObject=_DllGetClassObject@12 PRIVATE`r`n  DllCanUnloadNow=_DllCanUnloadNow@0 PRIVATE`r`n")
  & "$bin\lld-link.exe" /nologo /dll /machine:x86 "/def:$d\f6enc.def" "/out:$o\f6encx86.dll" /opt:ref /opt:icf /dynamicbase /nxcompat /safeseh /nodefaultlib libcmt.lib libvcruntime.lib libcpmt.lib "$d\ucrt.lib" "/libpath:$vc\lib\x86" $objs $libs "$o\version.res"; if($LASTEXITCODE){ throw 'x86 did not link' }
}
Get-ChildItem "$o\*.dll" | ForEach-Object { "$($_.Name) $($_.Length)" }
