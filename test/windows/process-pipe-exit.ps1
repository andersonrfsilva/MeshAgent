param([string]$Agent = "$PSScriptRoot\..\..\Release\MeshService64.exe")
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$Agent = (Resolve-Path $Agent).Path
$work = Join-Path $env:TEMP "ma-pipe-exit-$PID"
New-Item -ItemType Directory $work | Out-Null
try {
    @"
@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul
cd /d "$root"
cl /nologo /MT /O1 /Gy /DWIN32 /DWIN64 /DWINSOCK2 /DMICROSTACK_NO_STDAFX /D_CRT_SECURE_NO_WARNINGS /I. /Iopenssl\include /Fo$work\ test\windows\overlapped-reuse.c microstack\ILibParsers.c microstack\ILibCrypto.c /Fe:$work\overlapped-reuse.exe /link /OPT:REF openssl\libstatic\libcrypto64MT.lib openssl\libstatic\libssl64MT.lib ws2_32.lib advapi32.lib dbghelp.lib iphlpapi.lib user32.lib crypt32.lib
exit /b %ERRORLEVEL%
"@ | Set-Content -Encoding ASCII "$work\build.cmd"
    $build = & cmd.exe /d /c "$work\build.cmd"
    if ($LASTEXITCODE -ne 0) { Write-Output $build; throw 'overlapped-reuse build failed' }
    & "$work\overlapped-reuse.exe"
    if ($LASTEXITCODE -ne 0) { throw 'overlapped-reuse failed' }

    # Without the fix, every case with a delay hangs until the 120 second chain watchdog ends the agent.
    foreach ($case in @(@(20, 0), @(20, 50), @(20, 300), @(200, 40))) {
        $env:PIPE_EXIT_CHILDREN = $case[0]
        $env:PIPE_EXIT_DELAY = $case[1]
        $log = "$work\agent.log"
        $child = Start-Process $Agent -ArgumentList "`"$PSScriptRoot\process-pipe-exit.js`"" -PassThru -NoNewWindow -RedirectStandardOutput $log -RedirectStandardError "$work\agent.err"
        if (-not $child.WaitForExit(60000)) { $child.Kill(); throw "Hang: children=$($case[0]) delay=$($case[1])" }
        $text = Get-Content $log -Raw
        if ($text -notmatch 'PIPE_EXIT PASS') { throw "Agent failed: children=$($case[0]) delay=$($case[1]) $text" }
        Write-Output "PIPE_EXIT PASS children=$($case[0]) delay=$($case[1])"
    }
} finally { Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue }
