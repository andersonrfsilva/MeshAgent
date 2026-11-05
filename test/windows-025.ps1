param(
    [Parameter(Mandatory=$true)][string]$Root,
    [Parameter(Mandatory=$true)][ValidateSet('Setup','Check','Cleanup')][string]$Mode
)
$ErrorActionPreference = 'Stop'
$taskName = 'ma-025-system-probe'
$state = Join-Path $Root 'test\ma-025-state.xml'
$result = Join-Path $Root 'test\ma-025-result.txt'
$key = 'Software\Microsoft\Windows\CurrentVersion\Internet Settings'
$names = @('ProxyEnable', 'ProxyServer', 'ProxyOverride')
function Restrict-File([string]$Path) {
    $acl = New-Object System.Security.AccessControl.FileSecurity
    $acl.SetAccessRuleProtection($true, $false)
    foreach ($sid in @([System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value, 'S-1-5-18', 'S-1-5-32-544')) {
        $identity = New-Object System.Security.Principal.SecurityIdentifier($sid)
        $rule = New-Object System.Security.AccessControl.FileSystemAccessRule($identity, 'FullControl', 'Allow')
        $acl.AddAccessRule($rule)
    }
    Set-Acl -LiteralPath $Path -AclObject $acl
}
if ($Mode -eq 'Setup') {
    if (Get-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue) { throw 'Fixture task already exists' }
    if (Test-Path -LiteralPath $state) { throw 'Fixture snapshot already exists' }
    if (Test-Path -LiteralPath $result) { throw 'Fixture result already exists' }
    $machine = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($key)
    try {
        if ($machine -and ([string]$machine.GetValue('ProxyServer')).Contains('127.0.0.1:9')) { throw 'Machine sentinel collision' }
    } finally { if ($machine) { $machine.Dispose() } }
    $http = (& netsh winhttp show proxy | Out-String)
    if ($LASTEXITCODE -ne 0 -or $http.Contains('127.0.0.1:9')) { throw 'WinHTTP sentinel collision or query failure' }
    $registry = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($key, $true)
    if (!$registry) { throw 'Internet Settings key missing; no changes made' }
    try {
        $saved = @()
        foreach ($name in $names) {
            $present = $registry.GetValueNames() -contains $name
            $saved += [pscustomobject]@{Name=$name; Present=$present; Kind=$(if ($present) {$registry.GetValueKind($name).ToString()} else {$null}); Value=$(if ($present) {$registry.GetValue($name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)} else {$null})}
        }
        New-Item -ItemType File -Path $state | Out-Null
        Restrict-File $state
        $saved | Export-Clixml -LiteralPath $state
        New-Item -ItemType File -Path $result | Out-Null
        Restrict-File $result
        $registry.SetValue('ProxyEnable', 1, [Microsoft.Win32.RegistryValueKind]::DWord)
        $registry.SetValue('ProxyServer', '127.0.0.1:9', [Microsoft.Win32.RegistryValueKind]::String)
        $registry.SetValue('ProxyOverride', 'ma-025-user-only.invalid', [Microsoft.Win32.RegistryValueKind]::String)
    } finally { $registry.Dispose() }
    Write-Output 'PASS Setup'
} elseif ($Mode -eq 'Check') {
    $deadline = (Get-Date).AddSeconds(30)
    do {
        $task = Get-ScheduledTask -TaskName $taskName
        $info = Get-ScheduledTaskInfo -TaskName $taskName
        $text = if (Test-Path -LiteralPath $result) { [IO.File]::ReadAllText($result).Trim() } else { '' }
        if ($text -and $task.State -ne 'Running' -and $info.LastRunTime.Year -gt 2000) {
            if ($task.Principal.UserId -notin @('SYSTEM', 'S-1-5-18') -or $info.LastTaskResult -ne 0 -or $text -ne 'PASS SYSTEM_SOURCE') { throw 'SYSTEM fixture failed' }
            Write-Output 'PASS SYSTEM_SOURCE'
            exit 0
        }
        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $deadline)
    throw 'SYSTEM fixture timeout'
} else {
    if (Test-Path -LiteralPath $state) {
        $registry = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($key, $true)
        if (!$registry) { throw 'Cannot restore Internet Settings key' }
        try {
            foreach ($entry in @(Import-Clixml -LiteralPath $state)) {
                if ($entry.Present) {
                    $kind = [Enum]::Parse([Microsoft.Win32.RegistryValueKind], $entry.Kind)
                    $registry.SetValue($entry.Name, $entry.Value, $kind)
                } else { $registry.DeleteValue($entry.Name, $false) }
                $present = $registry.GetValueNames() -contains $entry.Name
                if ($present -ne $entry.Present) { throw 'Registry presence restoration failed' }
                if ($present) {
                    $restored = $registry.GetValue($entry.Name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
                    if ($registry.GetValueKind($entry.Name).ToString() -ne $entry.Kind -or (Compare-Object @($restored) @($entry.Value))) { throw 'Registry value restoration failed' }
                }
            }
        } finally { $registry.Dispose() }
        Remove-Item -LiteralPath $state
    }
    if (Test-Path -LiteralPath $result) { Remove-Item -LiteralPath $result }
    Write-Output 'PASS Cleanup'
}
