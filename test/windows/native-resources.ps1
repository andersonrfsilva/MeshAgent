param(
    [ValidateSet('Certificates', 'Float', 'Dump', 'Loops', 'All')][string]$Case = 'Certificates',
    [ValidatePattern('^ma-[0-9]+$')][string]$Slug = 'ma-033'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$source = $root.Replace('\', '/')
if ($Case -eq 'Dump' -or $Case -eq 'All') {
    $directory = "C:\build\$Slug-dumps"
    $child = "C:\build\$Slug-dump.exe"
    $compile = "C:\build\$Slug-dump-build.cmd"
    @"
@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul
cd /d "$root"
cl /nologo /MT /O1 /Gy /DWIN32 /DWIN64 /DMICROSTACK_NO_STDAFX /D_CRT_SECURE_NO_WARNINGS /I. /Iopenssl\include test\windows\dump-policy.c microstack\ILibParsers.c microstack\ILibCrypto.c /Fe:$child /link /OPT:REF openssl\libstatic\libcrypto64MT.lib openssl\libstatic\libssl64MT.lib ws2_32.lib advapi32.lib dbghelp.lib iphlpapi.lib user32.lib crypt32.lib
exit /b %ERRORLEVEL%
"@ | Set-Content -Encoding ASCII $compile
    & cmd.exe /c $compile
    if ($LASTEXITCODE -ne 0) { throw 'Dump child build failed' }
    if (Test-Path $directory) { throw 'Dump test directory already exists' }
    New-Item -ItemType Directory $directory | Out-Null
    try {
        $dump = "$directory\new.dmp"
        & $child $dump
        if ($LASTEXITCODE -ne 254) { throw 'Unexpected dump child exit' }
        $bytes = [IO.File]::ReadAllBytes($dump)
        if ([BitConverter]::ToUInt64($bytes, 24) -ne 0x44) { throw 'Wrong dump mask' }
        $acl = Get-Acl $dump
        if (-not $acl.AreAccessRulesProtected) { throw 'Dump DACL not protected' }
        $sids = @($acl.Access | ForEach-Object { $_.IdentityReference.Translate([Security.Principal.SecurityIdentifier]).Value })
        if ($sids.Count -ne 2 -or 'S-1-5-18' -notin $sids -or 'S-1-5-32-544' -notin $sids) { throw 'Unexpected dump ACL' }
        $firstWrite = (Get-Item $dump).LastWriteTimeUtc
        $firstDumpTime = [BitConverter]::ToUInt32($bytes, 20)
        Start-Sleep -Seconds 2
        & $child $dump
        if ($LASTEXITCODE -ne 254) { throw 'Unexpected second dump child exit' }
        if (-not (Test-Path $dump -PathType Leaf)) { throw 'Second dump missing' }
        $bytes = [IO.File]::ReadAllBytes($dump)
        if ((Get-Item $dump).LastWriteTimeUtc -le $firstWrite -or [BitConverter]::ToUInt32($bytes, 20) -le $firstDumpTime) { throw 'Second dump not newer' }
        if ([BitConverter]::ToUInt64($bytes, 24) -ne 0x44) { throw 'Wrong second dump mask' }
        if ((Get-Acl $dump).Sddl -ne $acl.Sddl) { throw 'Second dump ACL changed' }
        $existing = "$directory\existing.dmp"
        [IO.File]::WriteAllText($existing, 'unchanged')
        $beforeAcl = (Get-Acl $existing).Sddl
        $link = "$directory\reparse.dmp"
        New-Item -ItemType SymbolicLink -Path $link -Target $existing | Out-Null
        & $child $link
        if ([IO.File]::ReadAllText($existing) -ne 'unchanged' -or (Get-Acl $existing).Sddl -ne $beforeAcl) { throw 'Reparse target changed' }
        Write-Output 'Dump PASS flags=0x44 ACL=SY/BA protected consecutive dumps replaced reparse unchanged'
    } finally {
        if (Test-Path "$directory\reparse.dmp") { Remove-Item "$directory\reparse.dmp" -Force }
        Remove-Item $directory -Recurse -Force
    }
    if (Test-Path $directory) { throw 'Dump cleanup failed' }
    if ($Case -eq 'Dump') { exit 0 }
}
$method = if ($Case -eq 'Float') { 'floatResolution' } else { 'certificatesAndHandles' }
$marker = if ($Case -eq 'Float') { 'FLOAT_RESOLUTION=96 PASS' } else { 'certificatesAndHandles PASS' }
if ($Case -eq 'Loops' -or $Case -eq 'All') { $marker = 'tasks=100 wmi=100 PASS' }
$script = "C:\build\$Slug-certificates.js"
$wrapper = "C:\build\$Slug-certificates.cmd"
$log = "C:\build\$Slug-certificates.log"
@"
try {
    var test = { exports: {} };
    new Function('require', 'module', 'exports', require('fs').readFileSync('$source/test/windows/native-resources.test.js').toString())(require, test, test.exports);
    test.exports.sourceDirectory = '$source/modules';
    if ('$Case' !== 'Loops') { test.exports.$method(); }
    if ('$Case' === 'All') { test.exports.tasks(); test.exports.wmi(); test.exports.floatResolution(); test.exports.uiAndWifi(); test.exports.uiLive(); }
    if ('$Case' === 'Loops' || '$Case' === 'All') {
        test.exports.live(100, 100, function (error) {
            if (error) { console.log(String(error)); console.log(error.stack); process._exit(1); }
            process._exit(0);
        });
    } else { process._exit(0); }
} catch (error) { console.log(String(error)); console.log(error.stack); process._exit(1); }
"@ | Set-Content -Encoding ASCII $script
@"
@echo off
cd /d "$root"
"$root\Release\MeshService64.exe" -exec "eval(require('fs').readFileSync('$($script.Replace('\','/'))').toString())" > "$log" 2>&1
set RESULT=%ERRORLEVEL%
type "$log"
exit /b %RESULT%
"@ | Set-Content -Encoding ASCII $wrapper
try {
    $run = Start-Process cmd.exe -ArgumentList "/c $wrapper" -PassThru -NoNewWindow
    $processHandle = $run.Handle
    if (-not $run.WaitForExit(120000)) {
        Get-Process | Where-Object { $_.Path -like "$root\*" } | Stop-Process -Force
        throw 'Native resource test timed out'
    }
    $run.Refresh()
    if ($run.ExitCode -ne 0) { throw "Native resource test failed: $($run.ExitCode)" }
    if (-not (Select-String -Quiet -SimpleMatch $marker $log)) { throw 'PASS marker missing' }
    if ($Case -eq 'Loops' -or $Case -eq 'All') {
        $prefix = [regex]::Match([IO.File]::ReadAllText($log), 'TASK_PREFIX=(ma-033-\d+-)').Groups[1].Value
        if (-not $prefix) { throw 'Task prefix missing' }
        if (@(Get-ScheduledTask | Where-Object { $_.TaskName -like "$prefix*" }).Count) { throw 'Test tasks remain' }
    }
} finally {
    if (Test-Path $log) {
        $prefix = [regex]::Match([IO.File]::ReadAllText($log), 'TASK_PREFIX=(ma-033-\d+-)').Groups[1].Value
        if ($prefix) {
            Get-ScheduledTask | Where-Object { $_.TaskName -match ('^' + [regex]::Escape($prefix) + '\d+$') } |
                Unregister-ScheduledTask -Confirm:$false
        }
    }
}
