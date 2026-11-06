param([Parameter(Mandatory=$true)][string]$BuildRoot)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path $BuildRoot).Path
$console = Join-Path $root 'Release\MeshConsole64.exe'
$service = Join-Path $root 'Release\MeshService64.exe'
$name = 'b64-020-' + [guid]::NewGuid().ToString('N')
$fixture = Join-Path $root ('Release\' + $name + '.exe')
$script = Join-Path $env:TEMP ($name + '.js')
try {
    foreach ($binary in @($service, $console)) {
        $config = & dumpbin /loadconfig $binary 2>&1
        if ($LASTEXITCODE -ne 0 -or ($config -join "`n") -notmatch '(?im)^\s*0*800\s+Dependent Load Flags?\s*$') {
            throw "Missing SYSTEM32 dependent-load flag: $binary"
        }
        'DEPENDENT_LOAD_SYSTEM32_PASS ' + [IO.Path]::GetFileName($binary)
    }
    $short = "console.log('EMBEDDED_FIXTURE_PASS');process.exit(0);"
    [IO.File]::WriteAllText($script, $short, [Text.Encoding]::ASCII)
    & $console (Join-Path $root 'modules\exe.js') ('-o' + $name + '.exe') $script
    if ($LASTEXITCODE -ne 0 -or !(Test-Path $fixture)) { throw 'Embedding failed' }
    $output = & $fixture 2>&1
    if ($LASTEXITCODE -ne 0 -or $output -notcontains 'EMBEDDED_FIXTURE_PASS') { throw 'Embedded fixture did not execute' }
    $payload = '/*' + ('x' * 12000) + "*/console.log('B64_OVERRIDE_PASS');process.exit(0);"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes($payload))
    foreach ($binary in @($console, $fixture)) {
        $output = & $binary -b64exec $encoded 2>&1
        if ($LASTEXITCODE -ne 0 -or $output -notcontains 'B64_OVERRIDE_PASS') { throw "Base64 override failed: $output" }
        $output
    }
    $output = & $fixture -b64exec $encoded --no-embedded=1 2>&1
    if ($LASTEXITCODE -ne 0 -or $output -notcontains 'B64_OVERRIDE_PASS') { throw 'Disabled-embedded override failed' }
    $output
    # Missing input exercises the empty execution-input path without PowerShell dropping an empty argument.
    $oldPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $output = & $fixture -b64exec 2>&1
    $exitCode = $LASTEXITCODE
    $ErrorActionPreference = $oldPreference
    if ($exitCode -eq 0 -or $output -contains 'EMBEDDED_FIXTURE_PASS') { throw 'Empty input executed embedded fallback' }
    'B64_EMPTY_REJECT_PASS'
    'LOADER_B64_PASS'
} finally {
    Remove-Item -Force -ErrorAction SilentlyContinue $fixture, $script
}
