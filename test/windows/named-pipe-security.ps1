param([Parameter(Mandatory=$true)][string]$Agent)
$ErrorActionPreference = 'Stop'
$Agent = (Resolve-Path $Agent).Path
$temp = Join-Path $env:TEMP ('mesh-pipe-019-' + [Guid]::NewGuid().ToString('N'))
$name = 'MeshAcl019' + [Guid]::NewGuid().ToString('N')
$child = $null
$client = $null
New-Item -ItemType Directory $temp | Out-Null
try {
    $file = Join-Path $temp 'server.js'
    $script = "var keep=[]; var net=require('net'); var server=net.createServer(function(c){keep.push(c);}); server.listen({path:String.fromCharCode(92,92)+'.'+String.fromCharCode(92)+'pipe'+String.fromCharCode(92)+'$name',writableAll:true,maxConnections:2}); setTimeout(function(){process.exit(0);},25000);"
    [IO.File]::WriteAllText($file, $script)
    $expression = "eval(require('fs').readFileSync('" + $file.Replace('\','/') + "').toString())"
    $child = Start-Process -FilePath $Agent -ArgumentList @('-exec', ('"' + $expression + '"')) -PassThru
    $client = New-Object System.IO.Pipes.NamedPipeClientStream('.', $name, [System.IO.Pipes.PipeDirection]::InOut)
    $client.Connect(3000)
    $acl = $client.GetAccessControl()
    $rights = @{}
    foreach ($rule in $acl.GetAccessRules($true, $true, [System.Security.Principal.SecurityIdentifier])) {
        Write-Output ('{0} rights=0x{1:X} {2}' -f $rule.IdentityReference, [int]$rule.PipeAccessRights, $rule.AccessControlType)
        if ($rule.AccessControlType -eq [System.Security.AccessControl.AccessControlType]::Allow) {
            $rights[$rule.IdentityReference.Value] = [int]$rule.PipeAccessRights
        }
    }
    if ($rights['S-1-1-0'] -ne 0x100003) { throw 'Everyone must have exactly READ_DATA|WRITE_DATA|SYNCHRONIZE' }
    if (!$rights.ContainsKey('S-1-5-18')) { throw 'SYSTEM ACE missing' }
    if (!$rights.ContainsKey('S-1-5-32-544')) { throw 'Administrators ACE missing' }
    Write-Output 'PIPE_SECURITY_PASS'
} finally {
    # Stop the server before disposing its connection; disconnect handling is outside this ACL test.
    if ($null -ne $child) {
        if (!$child.HasExited) { Stop-Process -Id $child.Id -Force; $child.WaitForExit() }
        $child.Dispose()
    }
    if ($null -ne $client) { $client.Dispose() }
    Remove-Item -LiteralPath $temp -Recurse -Force
}
