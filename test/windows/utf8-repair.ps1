$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$work = Join-Path $env:TEMP "ma-utf8-$PID"
New-Item -ItemType Directory $work | Out-Null
try {
    @"
@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul
cd /d "$root"
cl /nologo /MT /O1 /Gy /DWIN32 /DWIN64 /DWINSOCK2 /DMICROSTACK_NO_STDAFX /D_CRT_SECURE_NO_WARNINGS /I. /Iopenssl\include /Fo$work\ test\windows\utf8-repair.c microstack\ILibParsers.c microstack\ILibCrypto.c microscript\duktape.c microscript\ILibDuktape_Helpers.c /Fe:$work\utf8-repair.exe /link /OPT:REF openssl\libstatic\libcrypto64MT.lib openssl\libstatic\libssl64MT.lib ws2_32.lib advapi32.lib dbghelp.lib iphlpapi.lib user32.lib crypt32.lib
exit /b %ERRORLEVEL%
"@ | Set-Content -Encoding ASCII "$work\build.cmd"
    $build = & cmd.exe /d /c "$work\build.cmd"
    if ($LASTEXITCODE -ne 0) { Write-Output $build; throw 'utf8-repair build failed' }
    & "$work\utf8-repair.exe"
    if ($LASTEXITCODE -ne 0) { throw 'utf8-repair failed' }
} finally { Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue }
