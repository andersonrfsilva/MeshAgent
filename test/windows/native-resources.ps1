param(
    [ValidateSet('Certificates', 'Float', 'All')][string]$Case = 'Certificates',
    [ValidatePattern('^ma-[0-9]+$')][string]$Slug = 'ma-033'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$source = $root.Replace('\', '/')
$method = if ($Case -eq 'Float') { 'floatResolution' } else { 'certificatesAndHandles' }
$marker = if ($Case -eq 'Float') { 'FLOAT_RESOLUTION=96 PASS' } else { 'certificatesAndHandles PASS' }
$script = "C:\build\$Slug-certificates.js"
$wrapper = "C:\build\$Slug-certificates.cmd"
$log = "C:\build\$Slug-certificates.log"
@"
try {
    var test = { exports: {} };
    new Function('require', 'module', 'exports', require('fs').readFileSync('$source/test/windows/native-resources.test.js').toString())(require, test, test.exports);
    test.exports.sourceDirectory = '$source/modules';
    test.exports.$method();
    if ('$Case' === 'All') { test.exports.floatResolution(); test.exports.uiAndWifi(); test.exports.uiLive(); }
    process._exit(0);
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
& cmd.exe /c $wrapper
if ($LASTEXITCODE -ne 0) { throw "Certificates failed: $LASTEXITCODE" }
if (-not (Select-String -Quiet -SimpleMatch $marker $log)) { throw 'PASS marker missing' }
