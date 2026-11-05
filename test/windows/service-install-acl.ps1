param([Parameter(Mandatory = $true)][string]$Agent)
$ErrorActionPreference = 'Stop'
$Agent = (Resolve-Path $Agent).Path
$root = 'C:\ProgramData\MeshTest'
$names = @('MeshAcl018', 'MeshAcl018Unsafe', 'MeshAcl018Forced', 'MeshAcl018Failure')
$lock = $null
$rootCreated = $false
function Assert($condition, [string]$message) { if (-not $condition) { throw $message } }
function Set-TestAcl([string]$path, [string]$sddl) {
    $acl = Get-Acl -LiteralPath $path
    $acl.SetSecurityDescriptorSddlForm($sddl, [System.Security.AccessControl.AccessControlSections]::Access)
    Set-Acl -LiteralPath $path -AclObject $acl
}
function Assert-Protected([string]$path) {
    $acl = Get-Acl -LiteralPath $path
    Assert $acl.AreAccessRulesProtected "Unprotected DACL: $path"
    $seen = @{}
    foreach ($rule in $acl.GetAccessRules($true, $true, [System.Security.Principal.SecurityIdentifier])) {
        $sid = $rule.IdentityReference.Value
        Assert ($rule.AccessControlType -eq 'Allow') "Unexpected deny ACE: $path"
        Assert (-not $rule.IsInherited) "Inherited ACE: $path"
        Assert ($sid -in @('S-1-5-18', 'S-1-5-32-544', 'S-1-5-32-545')) "Unexpected trustee $sid on $path"
        $mask = [int]$rule.FileSystemRights
        if ($sid -eq 'S-1-5-32-545') {
            Assert ($mask -eq 0x1200a9) "Users do not have exactly read/execute: $path ($mask)"
        } else {
            Assert ($mask -eq 0x1f01ff) "Privileged trustee lacks full control: $path"
        }
        $seen[$sid] = $true
    }
    Assert ($seen.Count -eq 3) "Missing installation trustees: $path"
}
function Invoke-Install([string]$binary, [string[]]$arguments) {
    $output = (& $binary -install @arguments 2>&1 | Out-String)
    Write-Host $output.Trim()
    return $output
}
function No-Service([string]$name) { Assert ($null -eq (Get-Service -Name $name -ErrorAction SilentlyContinue)) "Unexpected service: $name" }
function Remove-TestService([string]$name) {
    if (Get-Service -Name $name -ErrorAction SilentlyContinue) {
        & $Agent -uninstall "--meshServiceName=$name" | Out-Host
        if (Get-Service -Name $name -ErrorAction SilentlyContinue) {
            & sc.exe stop $name | Out-Null
            & sc.exe delete $name | Out-Null
        }
        for ($n = 0; $n -lt 50 -and (Get-Service -Name $name -ErrorAction SilentlyContinue); ++$n) { Start-Sleep -Milliseconds 100 }
    }
    No-Service $name
}
try {
    Assert (-not (Test-Path -LiteralPath $root)) 'MeshTest already exists; refusing to overwrite it'
    foreach ($name in $names) { No-Service $name }
    New-Item -ItemType Directory -Path $root | Out-Null
    $rootCreated = $true
    Set-TestAcl $root 'D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)'
    $source = Join-Path $root 'source'
    New-Item -ItemType Directory -Path $source | Out-Null
    $binary = Join-Path $source 'MeshAcl.exe'
    Copy-Item -LiteralPath $Agent -Destination $binary
    $fixture = "MeshID=0x43FEF862BF941B2BBE5964CC7CA02573BBFB94D5A717C5AA3FC103558347D0BE26840ACBD30FFF981F7F5A2083D0DABC`nMeshServer=wss://127.0.0.1:1/agent.ashx`nServerID=$('0' * 96)`n"
    [IO.File]::WriteAllText((Join-Path $source 'MeshAcl.msh'), $fixture, [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $source 'MeshAcl.proxy'), '', [Text.Encoding]::ASCII)
    $destination = Join-Path $root ('protected space ' + [char]0x00e9)
    New-Item -ItemType Directory -Path $destination | Out-Null
    foreach ($extension in @('exe', 'msh', 'db', 'proxy')) {
        $file = Join-Path $destination "MeshAgent.$extension"
        [IO.File]::WriteAllBytes($file, [byte[]]@())
        Set-TestAcl $file 'D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;WD)'
    }
    $output = Invoke-Install $binary @('--meshServiceName=MeshAcl018', "--installPath=$destination", '--copy-msh=1')
    Assert ($output -notmatch '\[ERROR\]') 'Protected install failed'
    Assert-Protected $destination
    foreach ($extension in @('exe', 'msh', 'db', 'proxy')) { Assert-Protected (Join-Path $destination "MeshAgent.$extension") }
    $service = Get-CimInstance Win32_Service -Filter "Name='MeshAcl018'"
    Assert ($null -ne $service) 'Protected service missing'
    Assert ($service.StartName -eq 'LocalSystem') 'Unexpected service identity'
    for ($n = 0; $n -lt 50 -and (Get-Service MeshAcl018).Status -ne 'Running'; ++$n) { Start-Sleep -Milliseconds 100 }
    Assert ((Get-Service MeshAcl018).Status -eq 'Running') 'SYSTEM service did not start with local fixture'
    $qc = (& sc.exe qc MeshAcl018 | Out-String)
    Write-Host $qc.Trim()
    Assert ($qc -match 'WIN32_OWN_PROCESS' -and $qc -notmatch 'INTERACTIVE_PROCESS') 'Interactive service type remains'
    $duplicate = Invoke-Install $binary @('--meshServiceName=MeshAcl018', "--installPath=$destination", '--copy-msh=1')
    Assert ($duplicate -notmatch '\[ERROR\]') 'Duplicate install failed to replace the previous service'
    Assert ((Get-Service MeshAcl018).Status -eq 'Running') 'Replacement service did not start'
    Assert-Protected $destination
    foreach ($file in (Get-ChildItem -LiteralPath $destination -File)) {
        if ($file.Extension -in @('.exe', '.msh', '.db', '.proxy')) { Assert-Protected $file.FullName }
    }
    Remove-TestService 'MeshAcl018'
    Write-Host 'ACL_PROTECTED_INSTALL_PASS'

    $unsafe = Join-Path $root 'unsafe'
    New-Item -ItemType Directory -Path $unsafe | Out-Null
    Set-TestAcl $unsafe 'D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)(A;OICI;0x1301bf;;;AU)'
    $inPlace = Join-Path $unsafe 'inherited'
    New-Item -ItemType Directory -Path $inPlace | Out-Null
    $inPlaceBinary = Join-Path $inPlace 'MeshAcl.exe'
    Copy-Item -LiteralPath $binary -Destination $inPlaceBinary
    [IO.File]::WriteAllText((Join-Path $inPlace 'MeshAcl.msh'), $fixture, [Text.Encoding]::ASCII)
    $originalAcl = (Get-Acl -LiteralPath $inPlace).Sddl
    $output = Invoke-Install $inPlaceBinary @('--meshServiceName=MeshAcl018Unsafe', '--_localService')
    Assert ($output -match '\[ERROR\]') 'Unsafe inherited in-place install was accepted'
    No-Service 'MeshAcl018Unsafe'
    $output = Invoke-Install $inPlaceBinary @('--meshServiceName=MeshAcl018Forced', '--_localService', '--force')
    Assert ($output -match 'SECURITY WARNING' -and $output -notmatch '\[ERROR\]') 'Forced install did not succeed with a warning'
    Assert ($output -match [regex]::Escape($unsafe)) 'Force warning did not identify the unsafe ancestor'
    Assert ((Get-Acl -LiteralPath $inPlace).Sddl -eq $originalAcl) 'Forced install changed shared directory ACL'
    $forced = Get-CimInstance Win32_Service -Filter "Name='MeshAcl018Forced'"
    Assert ($null -ne $forced -and $forced.PathName -notmatch '--force') 'Force was persisted or service missing'
    $qc = (& sc.exe qc MeshAcl018Forced | Out-String)
    Write-Host $qc.Trim()
    Assert ($qc -match 'WIN32_OWN_PROCESS' -and $qc -notmatch 'INTERACTIVE_PROCESS') 'Forced service is interactive'
    for ($n = 0; $n -lt 50 -and (Get-Service MeshAcl018Forced).Status -ne 'Running'; ++$n) { Start-Sleep -Milliseconds 100 }
    $query = (& sc.exe query MeshAcl018Forced | Out-String)
    Write-Host $query.Trim()
    Assert ($query -match 'RUNNING') 'Forced in-place service did not start'
    Remove-TestService 'MeshAcl018Forced'
    Write-Host 'ACL_INPLACE_PASS'

    $forcedDestination = Join-Path $unsafe 'copied'
    $output = Invoke-Install $binary @('--meshServiceName=MeshAcl018Forced', "--installPath=$forcedDestination", '--copy-msh=1', '--force=1')
    Assert ($output -match 'SECURITY WARNING' -and $output -match [regex]::Escape($unsafe) -and $output -notmatch '\[ERROR\]') 'Normalized force did not bypass the unsafe ancestor'
    Assert-Protected $forcedDestination
    Assert-Protected (Join-Path $forcedDestination 'MeshAgent.exe')
    Assert-Protected (Join-Path $forcedDestination 'MeshAgent.msh')
    $forced = Get-CimInstance Win32_Service -Filter "Name='MeshAcl018Forced'"
    Assert ($null -ne $forced -and $forced.PathName -notmatch '--force') 'Normalized force was persisted or service missing'
    Remove-TestService 'MeshAcl018Forced'
    Write-Host 'ACL_FORCED_COPY_PASS'

    $failure = Join-Path $root 'failure'
    New-Item -ItemType Directory -Path $failure | Out-Null
    $lockedFile = Join-Path $failure 'MeshAgent.exe'
    [IO.File]::WriteAllBytes($lockedFile, [byte[]]@())
    $lock = [IO.File]::Open($lockedFile, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    $output = Invoke-Install $binary @('--meshServiceName=MeshAcl018Failure', "--installPath=$failure", '--force')
    Assert ($output -match 'Cannot protect installation path') 'Did not exercise native ACL-setting failure'
    No-Service 'MeshAcl018Failure'
    $lock.Dispose(); $lock = $null
    Write-Host 'ACL_FAILURE_PASS'
} finally {
    if ($null -ne $lock) { $lock.Dispose() }
    if ($rootCreated) {
        foreach ($name in $names) { Remove-TestService $name }
        if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
    }
}
Write-Host 'ACL_INSTALL_PASS'
