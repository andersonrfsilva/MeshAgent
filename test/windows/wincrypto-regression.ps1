param([Parameter(Mandatory = $true)][string]$Agent)
$ErrorActionPreference = 'Stop'
$Agent = (Resolve-Path $Agent).Path
$namespace = 'WC021' + [Guid]::NewGuid().ToString('N').Substring(0, 12)
$directory = Join-Path $env:TEMP $namespace
$null = New-Item -ItemType Directory -Path $directory
$executable = Join-Path $directory 'wc021.exe'
$script = Join-Path $directory 'regression.js'
$activeSubject = "CN=${namespace}_NodeCertificate"

function Assert-True($Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}
function Invoke-Agent([string]$Arguments) {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $executable
    $start.Arguments = $Arguments
    $start.WorkingDirectory = $directory
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $process = [System.Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(120000)) {
            $process.Kill()
            throw 'Certificate test timed out'
        }
        $output = $stdout.Result + $stderr.Result
        Assert-True ($process.ExitCode -eq 0) ('Agent failed with exit code ' + $process.ExitCode + ': ' + $output)
        Assert-True ($output.Contains('WINCRYPTO_CASE_PASS')) 'Certificate assertions did not finish'
    } finally { $process.Dispose() }
}

try {
    Copy-Item $Agent $executable
    [IO.File]::WriteAllText((Join-Path $directory 'wc021.msh'), "meshServiceName=$namespace`r`n")
    $restart = @'
require('MeshAgent').on('Ready', function () {
    console.log('WINCRYPTO_CASE_PASS');
    process._exit(0);
});
'@
    [IO.File]::WriteAllText($script, $restart)
    Invoke-Agent ('"' + $script + '" --script-connect=2')
    $root = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object Subject -eq $activeSubject)
    Assert-True ($root.Count -eq 1) 'Disposable active root not found'
    $thumbprint = $root[0].Thumbprint
    $javascript = @'
var agent = require('MeshAgent');
var tls = require('tls');
function assert(value, message) { if (!value) { throw new Error(message); } }
function rejects(subject) {
    var rejected = false;
    try { agent.GenerateAgentCertificate(subject); } catch (e) { rejected = true; }
    assert(rejected, 'Expected diagnostic subject rejection');
}
agent.on('Ready', function () {
    try {
        rejects('CN=__NAMESPACE___NodeCertificate');
        rejects('cn="__NAMESPACE___NodeCertificate"');
        rejects('');
        rejects('CN=' + new Array(63).join('x'));
        rejects('CN=__NAMESPACE__\u0000suffix');
        var first = agent.GenerateAgentCertificate('CN=__NAMESPACE___A');
        var second = agent.GenerateAgentCertificate('CN=__NAMESPACE___B');
        assert(Object.keys(first).sort().join(',') === 'root,tls', 'Changed export object shape');
        assert(Object.keys(first.root).join(',') === 'der', 'Changed root object shape');
        assert(Object.keys(first.tls).sort().join(',') === 'passphrase,pfx', 'Changed TLS object shape');
        assert(/^[0-9a-f]{64}$/i.test(first.tls.passphrase), 'Invalid diagnostic password');
        assert(first.tls.passphrase !== second.tls.passphrase, 'Repeated diagnostic password');
        assert(tls.loadCertificate(first.tls).toDER().length > 0, 'First PFX import failed');
        assert(tls.loadCertificate(second.tls).toDER().length > 0, 'Second PFX import failed');
        var rejected = false;
        try { tls.loadCertificate({pfx: first.tls.pfx, passphrase: second.tls.passphrase}); }
        catch (e) { rejected = true; }
        assert(rejected, 'Unrelated password accepted');
        var prefix = 'CN=__NAMESPACE__';
        while (prefix.length < 63) { prefix += 'x'; }
        var longFirst = agent.GenerateAgentCertificate(prefix + 'a');
        var longSecond = agent.GenerateAgentCertificate(prefix + 'b');
        assert(longFirst.root.der.toString('hex') !== longSecond.root.der.toString('hex'), 'Boundary subjects collided');
        assert(tls.loadCertificate(longFirst.tls).toDER().length > 0, 'Boundary PFX import failed');
        assert(tls.loadCertificate(longSecond.tls).toDER().length > 0, 'Boundary PFX import failed');
        console.log('WINCRYPTO_CASE_PASS');
        process._exit(0);
    } catch (e) {
        console.log('WINCRYPTO_CASE_FAIL: ' + e.message);
        process._exit(1);
    }
});
'@
    [IO.File]::WriteAllText($script, $javascript.Replace('__NAMESPACE__', $namespace))
    Invoke-Agent ('"' + $script + '" --script-connect=2')
    $root = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object Subject -eq $activeSubject)
    Assert-True ($root.Count -eq 1 -and $root[0].Thumbprint -eq $thumbprint) 'Diagnostic rejection changed active root identity'
    Write-Output 'DIAGNOSTIC_EXPORT_PASS'

    [IO.File]::WriteAllText($script, $restart)
    for ($i = 0; $i -lt 2; ++$i) {
        Invoke-Agent ('"' + $script + '" --script-connect=2')
        $root = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object Subject -eq $activeSubject)
        Assert-True ($root.Count -eq 1 -and $root[0].Thumbprint -eq $thumbprint) 'Restart changed root identity'
    }
    $persisted = @'
try {
    var db = require('SimpleDataStore').Create(process.execPath.replace('.exe', '.db'), {readOnly: true});
    var pfx = db.GetBuffer('SelfNodeTlsCert');
    if (!pfx || !require('tls').loadCertificate({pfx: pfx, passphrase: 'hidden'}).toDER().length) {
        throw new Error('Persisted TLS certificate missing');
    }
    console.log('WINCRYPTO_CASE_PASS');
    process._exit(0);
} catch (e) { console.log('WINCRYPTO_CASE_FAIL'); process._exit(1); }
'@
    [IO.File]::WriteAllText($script, $persisted)
    Invoke-Agent ('"' + $script + '"')
    Write-Output 'RESTART_COMPATIBILITY_PASS'
    Write-Output 'WINCRYPTO_PASS'
} finally {
    # Only this run's unique namespace can supply cleanup thumbprints.
    $owned = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject.StartsWith("CN=$namespace") } | Select-Object -ExpandProperty Thumbprint)
    foreach ($thumbprint in $owned) { Remove-Item ("Cert:\CurrentUser\My\" + $thumbprint) -DeleteKey }
    Remove-Item $directory -Recurse -Force
}
