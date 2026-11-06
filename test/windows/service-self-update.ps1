param(
    [string]$Root = 'C:\build\ma-031',
    [ValidateSet('All', 'Unit')][string]$Case = 'All',
    [string]$OldBuild = 'C:\build\ma-031-old.exe',
    [string]$NewBuild = 'C:\build\ma-031-new.exe'
)
$ErrorActionPreference = 'Stop'
$name = 'ma-031-MeshTest'
$directory = Join-Path $Root 'service & % ! ç'
$target = Join-Path $directory 'MeshService64.exe'
$fixture = (Join-Path $Root 'test\windows\service-self-update.js').Replace('\', '/')
$build = Join-Path $Root 'Release\MeshService64.exe'
$owned = $false
$watcher = $null
function Assert($condition, $message) { if (!$condition) { throw $message } }
function Invoke-Fixture([string]$action, [string]$candidate = '', [string]$executable = $build) {
    @{ action = $action; directory = $directory; candidate = $candidate; target = $target } |
        ConvertTo-Json -Compress | Set-Content -Encoding UTF8 'C:\build\ma-031-case.json'
    $command = '@echo off' + "`r`n" + '"' + $executable + '" -exec "eval(require(''fs'').readFileSync(''' + $fixture + ''').toString())" > C:\build\ma-031-fixture.log 2>&1' + "`r`n" + 'set RESULT=%ERRORLEVEL%' + "`r`n" + 'type C:\build\ma-031-fixture.log' + "`r`n" + 'exit /b %RESULT%'
    Set-Content -Encoding ASCII 'C:\build\ma-031-fixture.cmd' $command
    & 'C:\build\ma-031-fixture.cmd'
    Assert ($LASTEXITCODE -eq 0) "Fixture $action failed: $LASTEXITCODE"
}
function Wait-For([scriptblock]$test, [string]$description, [int]$seconds = 45) {
    $deadline = (Get-Date).AddSeconds($seconds)
    do {
        if (& $test) { return }
        Start-Sleep -Milliseconds 100
    } while ((Get-Date) -lt $deadline)
    throw "Timeout: $description"
}
function Service-State { Get-CimInstance Win32_Service -Filter "Name='$name'" }
function Hash([string]$path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash }
function Clear-Evidence {
    foreach ($suffix in @('.update-stage', '.update-backup', '.update.log')) {
        Remove-Item -LiteralPath ($target + $suffix) -Force -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath ($target + '.update-lock') -ErrorAction SilentlyContinue
}
try {
    Invoke-Fixture 'Unit'
    if ($Case -eq 'Unit') { exit 0 }
    Assert (!(Get-Service -Name $name -ErrorAction SilentlyContinue)) 'Refusing existing test service'
    Assert (!(Test-Path -LiteralPath $directory)) 'Refusing existing fixture directory'
    $oldHash = Hash $OldBuild
    $newHash = Hash $NewBuild
    Assert ($oldHash -ne $newHash) 'Two distinct actual builds are required'
    Write-Output "OLD_SHA256=$oldHash"
    Write-Output "NEW_SHA256=$newHash"
    $owned = $true
    Invoke-Fixture 'Install' '' $OldBuild
    Wait-For { (Service-State).State -eq 'Running' } 'initial RUNNING'
    Assert ((Hash $target) -eq $oldHash) 'Installed old hash'

    $candidate = Join-Path $directory 'MeshService64.update.exe'
    Copy-Item -LiteralPath $NewBuild -Destination $candidate
    $initialPid = (Service-State).ProcessId
    $acl = Get-Acl -LiteralPath $candidate
    $denied = Get-Acl -LiteralPath $candidate
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent().User
    $rule = New-Object Security.AccessControl.FileSystemAccessRule($identity, 'ReadData', 'Deny')
    $denied.AddAccessRule($rule)
    try {
        Set-Acl -LiteralPath $candidate -AclObject $denied
        Invoke-Fixture 'Unreadable' $candidate
    } finally { Set-Acl -LiteralPath $candidate -AclObject $acl }
    Assert (((Service-State).ProcessId -eq $initialPid) -and ((Hash $target) -eq $oldHash)) 'Unreadable candidate changed service'
    Assert (Test-Path -LiteralPath $candidate) 'Unreadable candidate removed'
    Write-Output 'PASS: unreadable candidate retained; old hash and PID unchanged'

    $lock = [IO.File]::Open($target, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        Invoke-Fixture 'Update' $candidate
        Wait-For { (Test-Path -LiteralPath ($target + '.update.log')) -and ((Get-Content -LiteralPath ($target + '.update.log') -Raw) -match 'FAILED:') } 'locked target rollback'
        Wait-For { (Service-State).State -eq 'Running' } 'old service restarted'
        Assert ((Hash $target) -eq $oldHash) 'Locked target changed hash'
        Assert (Test-Path -LiteralPath $candidate) 'Failed transaction deleted candidate'
        Invoke-Fixture 'Reject' $candidate
    } finally { $lock.Dispose() }
    Write-Output 'PASS: locked destination preserved; old service restarted; concurrent transaction rejected'
    Clear-Evidence

    foreach ($suffix in @('.update', '.update.exe')) {
        $candidate = Join-Path $directory ('MeshService64' + $suffix)
        $source = if ($suffix -eq '.update') { $NewBuild } else { $OldBuild }
        $expectedHash = Hash $source
        Copy-Item -LiteralPath $source -Destination $candidate -Force
        $oldPid = (Service-State).ProcessId
        $watcher = Register-WmiEvent -Query 'SELECT * FROM Win32_ProcessStartTrace' -SourceIdentifier 'ma-031-process-start'
        # Fixture wrappers start before the baseline; only native worker descendants run inside this window.
        Invoke-Fixture 'Update' $candidate
        $baseline = @(Get-Process cmd -ErrorAction SilentlyContinue).Count
        $deadline = (Get-Date).AddSeconds(45)
        $counts = @($baseline)
        do {
            $counts += @(Get-Process cmd -ErrorAction SilentlyContinue).Count
            $state = Service-State
            if (($state.State -eq 'Running') -and ($state.ProcessId -ne $oldPid) -and !(Test-Path -LiteralPath $candidate)) { break }
            Start-Sleep -Milliseconds 100
        } while ((Get-Date) -lt $deadline)
        Assert ($state.State -eq 'Running') 'Service not RUNNING'
        Assert ($state.ProcessId -ne $oldPid) 'Old PID retained'
        Assert (!(Get-Process -Id $oldPid -ErrorAction SilentlyContinue)) 'Old PID still exists'
        Assert ((Hash $target) -eq $expectedHash) 'Replacement hash mismatch'
        Assert (!(Test-Path -LiteralPath $candidate)) 'Success candidate not removed'
        Assert (@($counts | Where-Object { $_ -ne $baseline }).Count -eq 0) 'Global cmd count contaminated'
        $events = @(Get-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue)
        $tree = @([uint32]$oldPid, [uint32]$state.ProcessId)
        foreach ($event in $events) {
            $p = $event.SourceEventArgs.NewEvent
            if ($p.ProcessName -like 'MeshService64*' -or $tree -contains [uint32]$p.ParentProcessID) { $tree += [uint32]$p.ProcessID }
            Assert (!(($p.ProcessName -ieq 'cmd.exe') -and ($tree -contains [uint32]$p.ParentProcessID))) 'Updater spawned cmd.exe'
        }
        Write-Output "PASS: $suffix RUNNING PID=$($state.ProcessId) SHA256=$expectedHash candidate removed; no cmd child; cmd count=$baseline"
        Unregister-Event -SourceIdentifier 'ma-031-process-start'
        Remove-Job -Id $watcher.Id -Force
        Get-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue | Remove-Event
        $watcher = $null
        Clear-Evidence
    }
} finally {
    if ($watcher) {
        Unregister-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue
        Remove-Job -Id $watcher.Id -Force -ErrorAction SilentlyContinue
        Get-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue | Remove-Event
    }
    if ($owned -and (Get-Service -Name $name -ErrorAction SilentlyContinue)) {
        Invoke-Fixture 'Uninstall'
        & sc.exe query $name
        Assert ($LASTEXITCODE -eq 1060) 'Test service was not removed'
    }
    if ($owned -and (Test-Path -LiteralPath $directory)) { Remove-Item -LiteralPath $directory -Recurse -Force }
}
Write-Output 'PASS: isolated service update integration and uninstall'
