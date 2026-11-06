param(
    [string]$Root = 'C:\build\ma-031',
    [ValidateSet('All', 'Unit')][string]$Case = 'All',
    [string]$OldBuild = 'C:\build\ma-031-old.exe',
    [string]$NewBuild = 'C:\build\ma-031-new.exe'
)
$ErrorActionPreference = 'Stop'
$name = 'ma-031-MeshTest'
$fixtureRoot = 'C:\Program Files\ma-031'
$directory = Join-Path $fixtureRoot 'service & % ! ç'
$target = Join-Path $directory 'MeshService64.exe'
$fixture = (Join-Path $Root 'test\windows\service-self-update.js').Replace('\', '/')
$build = Join-Path $Root 'Release\MeshService64.exe'
$owned = $false
$watcher = $null
function Assert($condition, $message) { if (!$condition) { throw $message } }
function Invoke-Fixture([string]$action, [string]$candidate = '', [string]$executable = $build) {
    @{ action = $action; directory = $directory; candidate = $candidate; target = $target } |
        ConvertTo-Json -Compress | Set-Content -Encoding UTF8 'C:\build\ma-031-case.json'
    # The caller's ma-031-live.cmd or ma-031-unit.cmd already owns output redirection.
    & $executable -exec "eval(require('fs').readFileSync('$fixture').toString())"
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
function Assert-WorkerRemoved {
    $log = Get-Content -LiteralPath ($target + '.update.log') -Raw
    Assert ($log -match '(?m) worker removed\r?$') 'Missing immediate worker removal diagnostic'
    Assert ($log -notmatch 'deferred until reboot') 'Worker removal deferred until reboot'
    Assert (@(Get-ChildItem -LiteralPath $directory -Filter '*.update-worker.exe').Count -eq 0) 'Update worker remains'
    Get-Content -LiteralPath ($target + '.update.log') -Tail 12
    Get-ChildItem -LiteralPath $directory | Select-Object Name,Length | Format-Table -AutoSize
}
function Clear-Evidence {
    foreach ($suffix in @('.update-stage', '.update-backup', '.update-worker.exe', '.update.log')) {
        Remove-Item -LiteralPath ($target + $suffix) -Force -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath ($target + '.update-lock') -Recurse -Force -ErrorAction SilentlyContinue
}
try {
    Invoke-Fixture 'Unit'
    if ($Case -eq 'Unit') { exit 0 }
    Assert (!(Get-Service -Name $name -ErrorAction SilentlyContinue)) 'Refusing existing test service'
    Assert (!(Test-Path -LiteralPath $fixtureRoot)) 'Refusing existing fixture directory'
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
    [IO.File]::WriteAllText($candidate, 'not a PE')
    Invoke-Fixture 'Reject' $candidate
    Assert (!(Test-Path -LiteralPath ($target + '.update-lock'))) 'Invalid candidate created a lock'
    Assert ((Hash $target) -eq $oldHash) 'Invalid candidate changed old hash'
    Write-Output 'PASS: invalid PE rejected before lock or service stop'
    Clear-Evidence

    Copy-Item -LiteralPath $NewBuild -Destination $candidate -Force
    $killer = Start-Job -ArgumentList ($target + '.update-lock\worker.pid') -ScriptBlock {
        param($pidFile)
        $deadline = (Get-Date).AddSeconds(15)
        while ((Get-Date) -lt $deadline) {
            if (Test-Path -LiteralPath $pidFile) {
                $worker = [int](Get-Content -LiteralPath $pidFile -Raw)
                if ($worker -gt 0) { Stop-Process -Id $worker -Force; return 'killed' }
            }
            Start-Sleep -Milliseconds 20
        }
        throw 'Worker PID not published'
    }
    # Start-Job initialization must finish before launching the worker.
    Start-Sleep -Seconds 2
    try {
        Invoke-Fixture 'Killed' $candidate
        Assert ((Receive-Job -Job $killer -Wait) -eq 'killed') 'Worker was not killed'
    } finally { Remove-Job -Job $killer -Force }
    Assert (!(Test-Path -LiteralPath ($target + '.update-lock'))) 'Killed worker left lock'
    Assert (!(Test-Path -LiteralPath $candidate)) 'Killed worker left candidate'
    Assert (((Service-State).State -eq 'Running') -and ((Hash $target) -eq $oldHash)) 'Killed worker changed service'
    Write-Output 'PASS: worker killed after launch; lock reclaimed within timeout; old hash preserved'
    Clear-Evidence

    Stop-Service -Name $name
    New-Item -ItemType Directory -Path ($target + '.update-lock') | Out-Null
    Set-Content -LiteralPath ($target + '.update-lock\worker.pid') -Value '4294967294'
    Copy-Item -LiteralPath $NewBuild -Destination $candidate -Force
    Copy-Item -LiteralPath $OldBuild -Destination ($target + '.update-worker.exe')
    Start-Service -Name $name
    Wait-For { !(Test-Path -LiteralPath ($target + '.update-lock')) } 'startup stale lock reclaim'
    Assert (!(Test-Path -LiteralPath $candidate)) 'Startup left stale candidate'
    Assert (!(Test-Path -LiteralPath ($target + '.update-worker.exe'))) 'Startup left stale worker'
    Assert ((Get-Content -LiteralPath ($target + '.update.log') -Raw) -match 'reclaimed stale update transaction') 'Missing reclaim diagnostic'
    Assert ((Hash $target) -eq $oldHash) 'Startup reclaim changed old hash'
    Write-Output 'PASS: startup reclaimed stale lock, candidate and worker; old hash preserved'
    Clear-Evidence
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
        Invoke-Fixture 'Reject' $candidate
        Wait-For { (Test-Path -LiteralPath ($target + '.update.log')) -and ((Get-Content -LiteralPath ($target + '.update.log') -Raw) -match 'FAILED:') } 'locked target rollback'
        Wait-For { (Service-State).State -eq 'Running' } 'old service restarted'
        Assert ((Hash $target) -eq $oldHash) 'Locked target changed hash'
        Assert (Test-Path -LiteralPath $candidate) 'Failed transaction deleted candidate'
        Invoke-Fixture 'Reject' $candidate
    } finally { $lock.Dispose() }
    Write-Output 'PASS: locked destination preserved; old service restarted; concurrent transaction rejected'
    Clear-Evidence

    Invoke-Fixture 'Update' $candidate
    try {
        & sc.exe config $name start= disabled
        Assert ($LASTEXITCODE -eq 0) 'Disable only test service'
        Wait-For { (Get-Content -LiteralPath ($target + '.update.log') -Raw) -match 'rollback failed:' } 'SCM start failure rollback'
        Assert ((Hash $target) -eq $oldHash) 'SCM failure did not restore old binary'
        Assert (Test-Path -LiteralPath $candidate) 'SCM failure deleted candidate'
        Write-Output 'PASS: SCM start denied; old binary restored; explicit rollback failure retained'
    } finally {
        & sc.exe config $name start= demand
        Assert ($LASTEXITCODE -eq 0) 'Restore test service start type'
        Start-Service -Name $name
        Wait-For { (Service-State).State -eq 'Running' } 'old service recovery'
    }
    Clear-Evidence

    foreach ($suffix in @('.update', '.update.exe')) {
        $candidate = Join-Path $directory ('MeshService64' + $suffix)
        $source = if ($suffix -eq '.update') { $NewBuild } else { $OldBuild }
        $expectedHash = Hash $source
        Copy-Item -LiteralPath $source -Destination $candidate -Force
        $oldPid = (Service-State).ProcessId
        Register-WmiEvent -Query 'SELECT * FROM Win32_ProcessStartTrace' -SourceIdentifier 'ma-031-process-start' | Out-Null
        $watcher = $true
        $existingShells = @(Get-CimInstance Win32_Process -Filter "Name='cmd.exe'")
        $baselineShellIds = @($existingShells | ForEach-Object { $_.ProcessId })
        $baseline = $existingShells.Count
        $workerIds = @()
        Invoke-Fixture 'Update' $candidate
        $deadline = (Get-Date).AddSeconds(45)
        $counts = @($baseline)
        $observedLoaded = $false
        do {
            $counts += @(Get-Process cmd -ErrorAction SilentlyContinue).Count
            $state = Service-State
            $workers = @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -eq ($target + '.update-worker.exe') })
            $workerIds += @($workers | ForEach-Object { $_.ProcessId })
            $shells = @(Get-CimInstance Win32_Process -Filter "Name='cmd.exe'") | Select-Object ProcessId,ParentProcessId,CommandLine
            foreach ($shell in $shells) {
                Assert (!(($shell.ParentProcessId -eq $oldPid) -or ($workerIds -contains $shell.ParentProcessId))) 'Service or helper spawned cmd.exe'
                Assert (!(($baselineShellIds -notcontains $shell.ProcessId) -and ($shell.CommandLine -like '*ma-031*'))) 'New ma-031 shell during update'
            }
            if ($workers.Count -gt 0) {
                Assert (Test-Path -LiteralPath $candidate) 'Candidate removed while worker image loaded'
                $observedLoaded = $true
            }
            if (($state.State -eq 'Running') -and ($state.ProcessId -ne $oldPid) -and !(Test-Path -LiteralPath $candidate)) { break }
            Start-Sleep -Milliseconds 100
        } while ((Get-Date) -lt $deadline)
        Assert ($state.State -eq 'Running') 'Service not RUNNING'
        Assert ($state.ProcessId -ne $oldPid) 'Old PID retained'
        Assert (!(Get-Process -Id $oldPid -ErrorAction SilentlyContinue)) 'Old PID still exists'
        Assert ((Hash $target) -eq $expectedHash) 'Replacement hash mismatch'
        Assert (!(Test-Path -LiteralPath $candidate)) 'Success candidate not removed'
        Assert $observedLoaded 'Did not observe the loaded worker image'
        Wait-For { @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -eq ($target + '.update-worker.exe') }).Count -eq 0 } 'worker exit'
        Assert-WorkerRemoved
        Write-Output "CMD_COUNTS=$($counts -join ',') (shared VM; attribution asserted)"
        $events = @(Get-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue)
        $tree = @([uint32]$oldPid, [uint32]$state.ProcessId)
        foreach ($event in $events) {
            $p = $event.SourceEventArgs.NewEvent
            if ($p.ProcessName -like 'MeshService64*' -or $tree -contains [uint32]$p.ParentProcessID) { $tree += [uint32]$p.ProcessID }
            Assert (!(($p.ProcessName -ieq 'cmd.exe') -and ($tree -contains [uint32]$p.ParentProcessID))) 'Updater spawned cmd.exe'
        }
        Write-Output "PASS: $suffix RUNNING PID=$($state.ProcessId) SHA256=$expectedHash candidate removed; no cmd child; cmd count=$baseline"
        Unregister-Event -SourceIdentifier 'ma-031-process-start'
        Get-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue | Remove-Event
        $watcher = $null
        Clear-Evidence
    }
    $upstream = 'C:\build\master\Release\MeshService64.exe'
    $candidate = Join-Path $directory 'MeshService64.update.exe'
    $expectedHash = Hash $upstream
    Copy-Item -LiteralPath $upstream -Destination $candidate -Force
    $oldPid = (Service-State).ProcessId
    Invoke-Fixture 'Update' $candidate
    Wait-For { ((Service-State).State -eq 'Running') -and ((Service-State).ProcessId -ne $oldPid) -and !(Test-Path -LiteralPath ($target + '.update-lock')) } 'upstream update'
    Assert ((Hash $target) -eq $expectedHash) 'Upstream candidate hash mismatch'
    Assert (!(Test-Path -LiteralPath $candidate)) 'Upstream candidate not consumed'
    Wait-For { @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -eq ($target + '.update-worker.exe') }).Count -eq 0 } 'upstream worker exit'
    Assert-WorkerRemoved
    Write-Output "PASS: official upstream candidate RUNNING SHA256=$expectedHash; no lock; candidate consumed"
} finally {
    if ($watcher) {
        Unregister-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue
        Get-Event -SourceIdentifier 'ma-031-process-start' -ErrorAction SilentlyContinue | Remove-Event
    }
    if ($owned -and (Get-Service -Name $name -ErrorAction SilentlyContinue)) {
        Invoke-Fixture 'Uninstall'
        & sc.exe query $name
        Assert ($LASTEXITCODE -eq 1060) 'Test service was not removed'
    }
    if ($owned -and (Test-Path -LiteralPath $directory)) { Remove-Item -LiteralPath $directory -Recurse -Force }
    if ($owned -and (Test-Path -LiteralPath $fixtureRoot)) { Remove-Item -LiteralPath $fixtureRoot -Force }
}
Write-Output 'PASS: isolated service update integration and uninstall'
