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
Include 'kvm-touch-production.inc' (Extract $inputSource 'void MakeTouchObject(' "`n#endif"))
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
if ($Case -eq 'All') {
    $agent = Join-Path $root 'Release/MeshService64.exe'
    $script = (Join-Path $root 'test/windows/kvm-lifecycle.test.js').Replace('\','/')
    $expression = "eval(require('fs').readFileSync('$script').toString()); module.exports.run(20);"
    $stdout = Join-Path $out 'ma-027-cycles.out'
    $stderr = Join-Path $out 'ma-027-cycles.err'
    $process = Start-Process -FilePath $agent -ArgumentList @('-exec', ('"' + $expression + '"')) -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    try {
        if (-not $process.WaitForExit(120000)) { throw 'KVM cycle timeout' }
        Get-Content $stdout
        Get-Content $stderr
        if ($process.ExitCode -ne 0) { throw "KVM cycles exited $($process.ExitCode)" }
        if (-not (Select-String -Path $stdout -Pattern 'KVM cycles=20 PASS' -Quiet)) { throw 'Missing cycle success evidence' }
    } finally {
        # The VM is shared: terminate only this worktree's remaining processes.
        Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    }
}
