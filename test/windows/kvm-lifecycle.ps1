param([ValidateSet('Retry','Init','Ownership','Frames','Input','Sas','All')][string]$Case = 'All')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$out = Join-Path $root 'Release/ma-027-native'
New-Item -ItemType Directory -Force $out | Out-Null
$kvm = [IO.File]::ReadAllText((Join-Path $root 'meshcore/KVM/Windows/kvm.c')).Replace("`r`n", "`n")
$inputSource = [IO.File]::ReadAllText((Join-Path $root 'meshcore/KVM/Windows/input.c')).Replace("`r`n", "`n")
function Extract([string]$source, [string]$start, [string]$end) {
    $first = $source.IndexOf($start, [StringComparison]::Ordinal)
    if ($first -lt 0) { throw "Missing production start: $start" }
    $last = $source.IndexOf($end, $first + $start.Length, [StringComparison]::Ordinal)
    if ($last -lt 0) { throw "Missing production end: $end" }
    return $source.Substring($first, $last - $first)
}
function Include([string]$name, [string]$text) {
    [IO.File]::WriteAllText((Join-Path $out $name), $text, [Text.Encoding]::ASCII)
}
# Tests compile exact production bodies, with API substitutions in kvm-native.c.
Include 'kvm-sas-production.inc' (Extract $kvm '#include <sddl.h>' '// Emulate the CTRL-ALT-DEL')
Include 'kvm-relay-production.inc' ("#ifdef _WINSERVICE`n" + (Extract $kvm '// Reviewed memory bound' "////`n//// Desktop Duplication"))
Include 'kvm-render-globals.inc' ((Extract $kvm '#pragma pack(push, 1)' '#ifdef KVMDEBUGENABLED') + (Extract $kvm 'int TILE_WIDTH = 0;' "#ifdef _WINSERVICE`nvoid kvm_slave_OnRawForwardLog"))
Include 'kvm-input-production.inc' (Extract $kvm 'unsigned char g_blockinput = 0;' '// Set the KVM pause state')
Include 'kvm-resolution-production.inc' (Extract $kvm 'void kvm_server_SetResolution(ILibKVM_WriteHandler writeHandler, void *reserved)' '#define BUFSIZE')
Include 'kvm-render-production.inc' (Extract $kvm 'static DWORD kvm_server_mainloop_owned' 'DWORD WINAPI kvm_server_mainloop(LPVOID parm)')
Include 'kvm-mouse-production.inc' (Extract $inputSource 'void MouseAction(' 'void KeyAction(')
Include 'kvm-touch-production.inc' (Extract $inputSource 'void MakeTouchObject(' "`n#endif")
# MSVC gate: same x64 static CRT, root/OpenSSL includes, and service defines.
# cl /nologo /TC /MT /O1 /Gy /W3 /I<root> /I<root>/openssl/include /I<out>
# /DWIN32 /DWIN64 /D_LINKVM /D_WINSERVICE /D_CONSOLE /DMICROSTACK_NO_STDAFX
# /DWINSOCK2 /DWINVER=0x0602 /D_WIN32_WINNT=0x0602 /DKVM_NATIVE_<section> /c test/windows/kvm-native.c
# link /OPT:REF /OUT:<out>/kvm-native.exe <section>.obj kernel32.lib user32.lib advapi32.lib ws2_32.lib
# Fault-injection units replace other service APIs; no OpenSSL or GDI+ implementation is linked into those units.
$vs = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat'
$commands = @('@echo off', ('call "' + $vs + '" -arch=x64 -no_logo >nul'), ('cd /d "' + $root + '"'))
foreach ($section in @('SAS','RELAY','RENDER','MAIN')) {
    $commands += ('cl /nologo /TC /MT /O1 /Gy /W3 /I"' + $root + '" /I"' + $root + '\openssl\include" /I"' + $out + '" /DWIN32 /DWIN64 /D_LINKVM /D_WINSERVICE /D_CONSOLE /DMICROSTACK_NO_STDAFX /DWINSOCK2 /DWINVER=0x0602 /D_WIN32_WINNT=0x0602 /DKVM_NATIVE_' + $section + ' /c "test\windows\kvm-native.c" /Fo"' + $out + '\' + $section + '.obj"')
    $commands += 'if errorlevel 1 exit /b 1'
}
$commands += ('link /nologo /OPT:REF /OUT:"' + $out + '\kvm-native.exe" "' + $out + '\SAS.obj" "' + $out + '\RELAY.obj" "' + $out + '\RENDER.obj" "' + $out + '\MAIN.obj" kernel32.lib user32.lib advapi32.lib ws2_32.lib')
$commands += 'exit /b %ERRORLEVEL%'
$build = Join-Path $out 'ma-027-native-build.cmd'
[IO.File]::WriteAllLines($build, $commands, [Text.Encoding]::ASCII)
& $env:ComSpec /c $build
if ($LASTEXITCODE -ne 0) { throw 'Native runner compilation failed' }
& (Join-Path $out 'kvm-native.exe') $Case
if ($LASTEXITCODE -ne 0) { throw "Native case $Case failed" }
function Run-LiveTask([string]$name, [string]$command, [bool]$system) {
    $log = Join-Path $out ($name + '.out')
    $exitFile = Join-Path $out ($name + '.exit')
    $wrapper = Join-Path $out ($name + '.cmd')
    Remove-Item $exitFile -ErrorAction SilentlyContinue
    [IO.File]::WriteAllLines($wrapper, @('@echo off', ('cd /d "' + $root + '"'), ($command + ' > "' + $log + '" 2>&1'), ('echo %ERRORLEVEL% > "' + $exitFile + '"')), [Text.Encoding]::ASCII)
    $action = New-ScheduledTaskAction -Execute $env:ComSpec -Argument ('/c "' + $wrapper + '"') -WorkingDirectory $root
    if ($system) { $principal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest }
    else { $principal = New-ScheduledTaskPrincipal -UserId ([Security.Principal.WindowsIdentity]::GetCurrent().Name) -LogonType Interactive -RunLevel Highest }
    $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Seconds 120)
    Register-ScheduledTask -TaskName $name -Action $action -Principal $principal -Settings $settings -Force | Out-Null
    try {
        Start-ScheduledTask -TaskName $name
        $deadline = [DateTime]::UtcNow.AddSeconds(120)
        while (-not (Test-Path $exitFile)) {
            if ([DateTime]::UtcNow -gt $deadline) { throw "$name timed out" }
            Start-Sleep -Milliseconds 100
        }
        Get-Content $log
        if ([int]([IO.File]::ReadAllText($exitFile).Trim()) -ne 0) { throw "$name failed; see $log" }
    } finally {
        Stop-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue
        Unregister-ScheduledTask -TaskName $name -Confirm:$false
        # The VM is shared: terminate only this worktree's remaining processes.
        Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    }
}
if ($Case -eq 'All') {
    $agent = Join-Path $root 'Release/MeshService64.exe'
    $script = (Join-Path $root 'test/windows/kvm-lifecycle.test.js').Replace('\','/')
    $expression = "var module = { exports: {} }; eval(require('fs').readFileSync('$script').toString()); module.exports.run(20);"
    Run-LiveTask 'ma-027-kvm-smoke' ('"' + $agent + '" -exec "' + $expression + '"') $false
    if (-not (Select-String -Path (Join-Path $out 'ma-027-kvm-smoke.out') -Pattern 'KVM cycles=20 PASS' -Quiet)) { throw 'Missing cycle success evidence' }
    $objects = Get-ChildItem (Join-Path $root 'Release/MeshService-2022/x64/OBJ') -Filter '*.obj' | Where-Object { $_.Name -notin @('kvm.obj','input.obj','ServiceMain.obj') }
    if ($objects.Count -eq 0) { throw 'Build Release x64 service before the live master gate' }
    $archive = Join-Path $out 'ma-027-service.lib'
    $response = Join-Path $out 'ma-027-service.rsp'
    [IO.File]::WriteAllLines($response, @('/nologo', ('/OUT:"' + $archive + '"')) + @($objects | ForEach-Object { '"' + $_.FullName + '"' }), [Text.Encoding]::ASCII)
    $masterBuild = @('@echo off', ('call "' + $vs + '" -arch=x64 -no_logo >nul'), ('cd /d "' + $root + '"'),
        ('lib @"' + $response + '"'), 'if errorlevel 1 exit /b 1',
        ('cl /nologo /TC /MT /O1 /Gy /I"' + $root + '" /I"' + $root + '\openssl\include" /I"' + $out + '" /DWIN32 /DWIN64 /D_LINKVM /D_WINSERVICE /D_CONSOLE /DMICROSTACK_NO_STDAFX /DWINSOCK2 /DKVM_NATIVE_MASTER /c test\windows\kvm-native.c /Fo"' + $out + '\MASTER.obj"'),
        'if errorlevel 1 exit /b 1',
        ('link /nologo /OPT:REF /OUT:"' + $out + '\kvm-native-master.exe" "' + $out + '\MASTER.obj" "' + $archive + '" kernel32.lib user32.lib advapi32.lib ole32.lib oleaut32.lib Comctl32.lib SetupAPI.lib DbgHelp.lib Iphlpapi.lib ws2_32.lib Psapi.lib Crypt32.lib Wintrust.lib Version.lib Wtsapi32.lib Gdiplus.lib Winhttp.lib Ncrypt.lib "' + $root + '\openssl\libstatic\libcrypto64MT.lib" "' + $root + '\openssl\libstatic\libssl64MT.lib"'),
        'exit /b %ERRORLEVEL%')
    $masterCmd = Join-Path $out 'ma-027-master-build.cmd'
    [IO.File]::WriteAllLines($masterCmd, $masterBuild, [Text.Encoding]::ASCII)
    & $env:ComSpec /c $masterCmd
    if ($LASTEXITCODE -ne 0) { throw 'Real master compilation failed' }
    Run-LiveTask 'ma-027-master' ('"' + $out + '\kvm-native-master.exe" "' + $agent + '"') $true
}
