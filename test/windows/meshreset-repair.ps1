param([Parameter(Mandatory=$true)][string]$BuildRoot, [ValidateSet('Datastore','All')][string]$Case = 'All')
$ErrorActionPreference = 'Stop'
Set-Location $BuildRoot
$helper = Join-Path $BuildRoot 'ma-034-datastore.exe'
$sources = @('test/windows/meshreset-datastore.c', 'microstack/ILibSimpleDataStore.c', 'microstack/ILibParsers.c', 'microstack/ILibCrypto.c', 'microstack/ILibWebRTC.c', 'microscript/ILibDuktape_CompressedStream.c', 'microstack/nossl/md5.c', 'microstack/nossl/sha1.c', 'microstack/nossl/sha224-256.c', 'microstack/nossl/sha384-512.c', 'meshcore/zlib/adler32.c', 'meshcore/zlib/deflate.c', 'meshcore/zlib/inffast.c', 'meshcore/zlib/inflate.c', 'meshcore/zlib/inftrees.c', 'meshcore/zlib/trees.c', 'meshcore/zlib/zutil.c')
$objects = Join-Path $BuildRoot 'ma-034-objects'
New-Item -ItemType Directory -Force $objects | Out-Null
& cl /nologo /W3 /MT /I. /FIwinsock2.h /DWIN32 /DWIN64 /DWINSOCK2 /DMICROSTACK_NOTLS /DMICROSTACK_NO_STDAFX /DMICROSTACK_PROXY /DNOCOMMANDER /DILIB_COMPRESSEDSTREAM_NATIVE_ONLY "/Fo$objects\" "/Fe:$helper" @sources /link ws2_32.lib DbgHelp.lib Setupapi.lib Psapi.lib Iphlpapi.lib bcrypt.lib advapi32.lib user32.lib
if ($LASTEXITCODE -ne 0) { throw 'Datastore helper build failed' }
$symbols = & dumpbin /symbols (Join-Path $objects 'ILibDuktape_CompressedStream.obj')
if (($symbols -match 'UNDEF.*duk_') -or !($symbols -match 'SECT.*ILibInflate') -or !($symbols -match 'SECT.*ILibDeflate')) { throw 'Native codec symbol boundary failed' }
$symbols = & dumpbin /symbols (Join-Path $objects 'ILibWebRTC.obj')
if (!($symbols -match 'SECT.*crc32c$') -or !($symbols -match 'SECT.*crc32$') -or ($symbols -match 'UNDEF.*(SSL_|ILibWebRTC)')) { throw 'Native CRC symbol boundary failed' }
'NATIVE_SYMBOLS_PASS'
$temporary = Join-Path $env:TEMP ('ma-034-datastore-' + [guid]::NewGuid())
New-Item -ItemType Directory $temporary | Out-Null
try {
    foreach ($compressed in @(0, 1)) {
        & $helper selftest (Join-Path $temporary "$compressed.db") $compressed
        if ($LASTEXITCODE -ne 0) { throw 'Datastore regression failed' }
    }
    'DATASTORE_COMPRESSION_PASS'
} finally {
    Remove-Item -Recurse -Force $temporary
}

if ($Case -eq 'Datastore') { exit 0 }
$reset = Join-Path $BuildRoot 'Release\MeshReset64.exe'
$serviceBinary = Join-Path $BuildRoot 'ma-034-service.exe'
& cl /nologo /W3 "/Fe:$serviceBinary" "/Fo:$objects\meshreset-service.obj" test/windows/meshreset-service.c advapi32.lib
if ($LASTEXITCODE -ne 0) { throw 'SCM fixture build failed' }

function Invoke-Sc([string[]]$Arguments) {
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = 'sc.exe'
    $start.UseShellExecute = $false
    $start.Arguments = ($Arguments | ForEach-Object { '"' + $_.Replace('"', '\"') + '"' }) -join ' '
    $process = [Diagnostics.Process]::Start($start)
    try {
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) { throw ('SCM command failed: ' + ($Arguments -join ' ')) }
    } finally { $process.Dispose() }
}
function Wait-State([string]$Name, [string]$State) {
    $service = Get-Service -Name $Name
    try { $service.WaitForStatus($State, [TimeSpan]::FromSeconds(40)) }
    finally { $service.Dispose() }
}
function Invoke-Reset([string[]]$Arguments, [bool]$Success) {
    & $reset @Arguments
    if (($LASTEXITCODE -eq 0) -ne $Success) { throw ('Unexpected MeshReset exit: ' + $LASTEXITCODE + ' ' + ($Arguments -join ' ')) }
}
function Invoke-Database([string]$Mode, [string]$Path, [int]$Value) {
    & $helper $Mode $Path $Value
    if ($LASTEXITCODE -ne 0) { throw ('Datastore ' + $Mode + ' failed') }
}

$id = [guid]::NewGuid().ToString('N')
$name = 'ma-034-' + $id
$other = 'ma-034-other-' + $id
$missing = 'ma-034-missing-' + $id
$root = Join-Path $env:TEMP ('ma-034-scm-' + $id)
$install = Join-Path $root 'selected installation'
$decoyDir = Join-Path $root 'unrelated installation'
$markerDir = Join-Path $root 'marker'
$registry = 'HKCU:\Software\ma-034-' + $id
$exe = Join-Path $install 'ma-034-service.exe'
$db = Join-Path $install 'ma-034-service.db'
$otherExe = Join-Path $decoyDir 'ma-034-service.exe'
$decoy = $null
New-Item -ItemType Directory $install, $decoyDir, $markerDir | Out-Null
try {
    Copy-Item $serviceBinary $exe
    Copy-Item $serviceBinary $otherExe
    Set-Content (Join-Path $install 'unrelated.txt') 'keep-selected-neighbor'
    Set-Content (Join-Path $decoyDir 'unrelated.txt') 'keep-unrelated'
    New-Item $registry | Out-Null
    Set-ItemProperty $registry -Name Sentinel -Value 'keep-registry'
    Invoke-Sc @('create', $name, 'binPath=', ('"' + $exe + '"'), 'start=', 'demand')
    Invoke-Sc @('create', $other, 'binPath=', ('"' + $otherExe + '"'), 'start=', 'demand')
    Invoke-Sc @('start', $other)
    Wait-State $other 'Running'
    $decoy = Start-Process $otherExe -ArgumentList '--decoy' -PassThru

    foreach ($arguments in @(@('RESET'), @('REMOVE'), @('BOGUS', $name), @('RESET', $name, 'extra'))) {
        Invoke-Reset $arguments $false
    }
    Invoke-Reset @('RESET', $missing) $false
    Invoke-Reset @('REMOVE', $missing) $false

    # Exercise both stored CoreModule representations and the already-stopped case.
    foreach ($compressed in @(0, 1)) {
        Invoke-Database 'create' $db $compressed
        Invoke-Reset @('RESET', $name) $true
        Wait-State $name 'Running'
        Invoke-Database 'check' $db 0
    }

    # Delayed graceful stop and the verified-PID fallback after the full deadline.
    foreach ($delay in @(1500, 35000)) {
        Invoke-Sc @('stop', $name)
        Wait-State $name 'Stopped'
        Invoke-Sc @('config', $name, 'binPath=', ('"' + $exe + '" --delay ' + $delay))
        Invoke-Sc @('start', $name)
        Wait-State $name 'Running'
        Invoke-Database 'create' $db 1
        $watch = [Diagnostics.Stopwatch]::StartNew()
        Invoke-Reset @('RESET', $name) $true
        $watch.Stop()
        if ($delay -gt 30000 -and $watch.Elapsed.TotalSeconds -lt 30) { throw 'Forced stop happened before deadline' }
        Wait-State $name 'Running'
        Invoke-Database 'check' $db 0
    }

    # Change the configured path without changing the live process identity.
    Invoke-Database 'create' $db 1
    Invoke-Sc @('config', $name, 'binPath=', ('"' + $otherExe + '"'))
    Invoke-Reset @('RESET', $name) $false
    Wait-State $name 'Running'
    Invoke-Database 'check' $db 1
    Invoke-Sc @('config', $name, 'binPath=', $exe)
    Invoke-Reset @('RESET', $name) $false
    Invoke-Database 'check' $db 1
    Invoke-Sc @('config', $name, 'binPath=', ('"' + $exe + '"'))

    Add-Type -TypeDefinition 'public class Ma034Marker { public static void Main() { System.IO.File.WriteAllText("taskkill-ran.txt", "bad"); } }' -OutputAssembly (Join-Path $markerDir 'taskkill.exe') -OutputType ConsoleApplication
    foreach ($dll in @('version.dll', 'dbghelp.dll', 'bcrypt.dll')) { Set-Content (Join-Path $markerDir $dll) 'not a DLL' }
    Push-Location $markerDir
    try {
        Invoke-Reset @('-?') $true
        Invoke-Reset @() $true
        Invoke-Reset @('RESET', $name) $true
        if (Test-Path 'taskkill-ran.txt') { throw 'Untrusted taskkill was executed' }
        Invoke-Reset @('RESET', $missing) $false
        if (Test-Path 'taskkill-ran.txt') { throw 'Untrusted taskkill was executed for missing service' }
        'NO_TASKKILL_MARKER'
    } finally { Pop-Location }
    Invoke-Database 'check' $db 0
    Wait-State $name 'Running'
    $decoy.Refresh()
    if ($decoy.HasExited) { throw 'Same-basename decoy was terminated' }
    'DECOY_SURVIVED'
    Invoke-Reset @('REMOVE', $name) $true
    if (Get-Service -Name $name -ErrorAction SilentlyContinue) { throw 'Selected service still exists' }
    if ((Test-Path $exe) -or (Test-Path $db)) { throw 'Selected installation artifacts remain' }
    if ((Get-Content (Join-Path $install 'unrelated.txt')) -ne 'keep-selected-neighbor') { throw 'Unrelated neighbor changed' }
    if ((Get-Content (Join-Path $decoyDir 'unrelated.txt')) -ne 'keep-unrelated') { throw 'Unrelated file changed' }
    if ((Get-ItemProperty $registry).Sentinel -ne 'keep-registry') { throw 'Unrelated registry value changed' }
    Wait-State $other 'Running'
    $decoy.Refresh()
    if ($decoy.HasExited) { throw 'Removal terminated same-basename decoy' }
    'SCM_RESET_PASS'
} finally {
    foreach ($owned in @($name, $other)) {
        $service = Get-Service -Name $owned -ErrorAction SilentlyContinue
        if ($service) {
            $service.Dispose()
            & sc.exe stop $owned | Out-Null
            Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
            & sc.exe delete $owned | Out-Null
        }
    }
    if ($decoy) {
        $decoy.Refresh()
        if (!$decoy.HasExited) { $decoy.Kill(); $decoy.WaitForExit() }
        $decoy.Dispose()
    }
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Service -Name $name, $other -ErrorAction SilentlyContinue) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 100 }
    Remove-Item $registry -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $root -Recurse -Force
}
if (Get-Service -Name $name, $other -ErrorAction SilentlyContinue) { throw 'Disposable service remains after cleanup' }
'SCM_CLEANUP_PASS'
'MESHRESET_REPAIR_PASS'
