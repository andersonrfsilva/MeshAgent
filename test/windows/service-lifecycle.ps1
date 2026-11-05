param(
    [ValidateSet('All','State','Restart','UninstallFailure','Cli','DialogStrings','DialogImage','Paths','Power')]
    [string]$Case = 'All',
    [string]$Agent = 'Release\MeshService64.exe'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$runtime = Join-Path $root '.ma-028-runtime'
New-Item -ItemType Directory -Force -Path $runtime | Out-Null
function Assert($condition, [string]$message) { if (-not $condition) { throw $message } }
function Source([string]$relative) { return [IO.File]::ReadAllText((Join-Path $root $relative)) }
function Function-Source([string]$text, [string]$name) {
    $match = [regex]::Match($text, '(?ms)^[^\r\n;{}]*\b' + [regex]::Escape($name) + '\([^;{}]*?\)\s*\r?\n\{.*?^\}')
    Assert $match.Success "Missing production function $name"
    return $match.Value
}
function Write-Source([string]$name, [string]$text) {
    [IO.File]::WriteAllText((Join-Path $runtime $name), $text, [Text.Encoding]::UTF8)
}
function Build-Native {
    $service = Source 'meshservice\ServiceMain.c'
    $console = Source 'meshconsole\main.c'
    $core = Source 'meshcore\agentcore.c'
    $parsers = Source 'microstack\ILibParsers.c'
    $globals = [regex]::Match($service, '(?s)HMODULE _gdip = NULL;.*?void \*GdiPlusToken = NULL;')
    Assert $globals.Success 'Missing GDI globals'
    $image = [regex]::Match($service, '(?m)^char image_b64\[\]\s*=.*?;\s*$')
    Assert $image.Success 'Missing production image fixture'
    $utilities = $globals.Value + "`n" + $image.Value + "`n"
    foreach ($mode in @('SmoothingModeAntiAlias','InterpolationModeBicubic')) {
        $utilities += [regex]::Match($service, '(?m)^#define ' + $mode + ' \d+').Value + "`n"
    }
    foreach ($name in @('Service_ParseAddress','Service_IsUpdate','Dialog_DisplayIdentifier','Dialog_ButtonLabel','GdiPlusFlat_Release','GdiPlusFlat_Init','GetScaledImage')) {
        $utilities += (Function-Source $service $name) + "`n"
    }
    $utilities += (Function-Source $console 'Console_ParseAddress') + "`n"
    Write-Source 'service-native-utilities.inc' $utilities
    Write-Source 'service-native-path.inc' (Function-Source $core 'MeshAgent_MakeAbsolutePathEx')
    Write-Source 'service-native-power.inc' (Function-Source (Source 'meshcore\meshinfo.c') 'MeshInfo_PowerState')
    $decode = [regex]::Match($parsers, '(?m)^.*\bcd64\[.*?;\s*$').Value + "`n"
    foreach ($name in @('ILibdecodeblock','ILibBase64DecodeLength','ILibBase64Decode')) { $decode += (Function-Source $parsers $name) + "`n" }
    Write-Source 'service-native-base64.inc' $decode
    $lifecycle = ''
    foreach ($name in @('Service_Report','Service_RequestStop','Service_StopPoll','Service_Ready','Service_CreateAgent','Service_DestroyAgent','ServiceControlHandler','ServiceMain','CtrlHandler')) {
        $lifecycle += (Function-Source $service $name) + "`n"
    }
    $lifecycle += (Function-Source $core 'MeshAgent_ServiceInitialized') + "`n"
    Write-Source 'service-native-lifecycle.inc' $lifecycle
    $command = "@echo off`r`ncall `"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat`" -arch=x64 -no_logo >nul`r`ncd /d `"$runtime`"`r`ncl /nologo /TC /W3 /DWIN32 /I`"$runtime`" `"$PSScriptRoot\service-native.c`" /Fe:ma-028-native.exe /link user32.lib gdi32.lib comctl32.lib advapi32.lib ole32.lib`r`nexit /b %ERRORLEVEL%`r`n"
    [IO.File]::WriteAllText((Join-Path $runtime 'ma-028-native-build.cmd'), $command, [Text.Encoding]::ASCII)
    & (Join-Path $runtime 'ma-028-native-build.cmd')
    Assert ($LASTEXITCODE -eq 0) 'Native regression compilation failed'
}
function Invoke-Native([string]$name) {
    & (Join-Path $runtime 'ma-028-native.exe') $name
    Assert ($LASTEXITCODE -eq 0) "$name regression failed"
}
Build-Native
if ($Case -eq 'All') {
    foreach ($name in @('State','Cli','DialogStrings','DialogImage','Paths','Power')) { Invoke-Native $name }
} elseif ($Case -in @('State','Cli','DialogStrings','DialogImage','Paths','Power')) {
    Invoke-Native $Case
}

function Start-Agent([string]$binary, [string]$arguments, [string]$label) {
    $wrapper = Join-Path $runtime ("ma-028-$label.cmd")
    $exitFile = Join-Path $runtime ("ma-028-$label.exit")
    Remove-Item -LiteralPath $exitFile -ErrorAction SilentlyContinue
    $command = "@echo off`r`n`"$binary`" $arguments > `"$runtime\ma-028-$label.out`" 2> `"$runtime\ma-028-$label.err`"`r`necho %ERRORLEVEL% > `"$exitFile`"`r`n"
    [IO.File]::WriteAllText($wrapper, $command, [Text.Encoding]::ASCII)
    return Start-Process -FilePath $env:ComSpec -ArgumentList @('/D', '/C', $wrapper) -PassThru -NoNewWindow
}
function Start-JavaScript([string]$script, [string]$label, [string]$binary = $Agent) {
    $encoded = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($script))
    return Start-Agent $binary ("-b64exec " + $encoded) $label
}
function Finish-Process($process, [string]$label, [int]$timeout = 30000) {
    if (-not $process.WaitForExit($timeout)) {
        # Only stop the process created by this test, never another executor's agent.
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
        throw "$label timed out"
    }
    $process.Refresh()
    $output = Get-Content -LiteralPath (Join-Path $runtime ("ma-028-$label.out")) -Raw
    $errors = Get-Content -LiteralPath (Join-Path $runtime ("ma-028-$label.err")) -Raw
    Write-Host $output
    if ($errors) { Write-Host $errors }
    $exitCode = [IO.File]::ReadAllText((Join-Path $runtime ("ma-028-$label.exit"))).Trim()
    Assert ($exitCode -eq '0') "$label exited $exitCode"
    return $output
}
function Invoke-JavaScript([string]$script, [string]$label, [string]$binary = $Agent) {
    $process = Start-JavaScript $script $label $binary
    return Finish-Process $process $label
}
function JavaScript-String([string]$value) { return ConvertTo-Json -InputObject $value -Compress }
function Invoke-JavaScriptCase([string]$name) {
    $script = 'try{process.chdir(' + (JavaScript-String $root) + ');(function(){var exports={},module={exports:exports};eval(require("fs").readFileSync(' +
        (JavaScript-String (Join-Path $PSScriptRoot 'service-lifecycle.test.js')) + ').toString());exports.run(' +
        (JavaScript-String $name) + ');})();}catch(e){console.log(String(e.stack||e));process._exit(1);}'
    $output = Invoke-JavaScript $script $name
    Assert ($output -match ([regex]::Escape($name) + ' PASS')) "$name did not report PASS"
}
function Service-Snapshot([string]$name) {
    return Get-CimInstance Win32_Service -Filter ("Name='" + $name + "'")
}
function Wait-ServiceState([string]$name, [string]$state, [int]$previousPid = 0) {
    $until = [DateTime]::UtcNow.AddSeconds(30)
    do {
        $service = Service-Snapshot $name
        if ($service -and $service.State -eq $state -and ($previousPid -eq 0 -or $service.ProcessId -ne $previousPid)) { return $service }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $until)
    throw "$name did not reach $state with expected PID within 30 seconds"
}
function Assert-RestartEvents([datetime]$since, [string]$displayName) {
    Start-Sleep -Milliseconds 500
    $events = @(Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Service Control Manager'; Id=7036; StartTime=$since} |
        Where-Object { $_.Properties[0].Value -eq $displayName })
    $stops = @($events | Where-Object { $_.Properties[1].Value -eq 'stopped' }).Count
    $starts = @($events | Where-Object { $_.Properties[1].Value -eq 'running' }).Count
    Assert ($stops -eq 1 -and $starts -eq 1) "Expected one SCM stop/start; observed $stops/$starts"
    Write-Host "SCM stop/start=$stops/$starts"
}
function Invoke-LiveLifecycle {
    $name = 'ma-028-MeshTest'
    $installationRoot = 'C:\ProgramData\MeshTest'
    $destination = Join-Path $installationRoot 'ma-028'
    $createdRoot = $false
    $installed = Join-Path $destination 'MeshAgent.exe'
    $sourceBinary = Join-Path $runtime 'ma-028-source.exe'
    try {
        Assert (-not (Test-Path -LiteralPath $installationRoot)) 'MeshTest already exists; refusing to overwrite it'
        Assert ($null -eq (Service-Snapshot $name)) "$name already exists"
        New-Item -ItemType Directory -Path $installationRoot | Out-Null
        $createdRoot = $true
        $acl = Get-Acl -LiteralPath $installationRoot
        $acl.SetSecurityDescriptorSddlForm('D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)')
        Set-Acl -LiteralPath $installationRoot -AclObject $acl
        Copy-Item -LiteralPath $Agent -Destination $sourceBinary
        $fixture = "MeshID=0x43FEF862BF941B2BBE5964CC7CA02573BBFB94D5A717C5AA3FC103558347D0BE26840ACBD30FFF981F7F5A2083D0DABC`nMeshServer=wss://127.0.0.1:1/agent.ashx`nServerID=$('0' * 96)`n"
        [IO.File]::WriteAllText(($sourceBinary -replace '\.exe$', '.msh'), $fixture, [Text.Encoding]::ASCII)
        $installer = Start-Agent $sourceBinary ("-install --installPath=$destination --meshServiceName=$name --copy-msh=1") 'install'
        $service = Wait-ServiceState $name 'Running'
        $log = Join-Path $destination 'MeshAgent.log'
        Assert ((Test-Path -LiteralPath $log) -and ([IO.File]::ReadAllText($log) -match 'SERVICE_INIT_COMPLETE')) 'SCM RUNNING without initialization marker'
        $output = Finish-Process $installer 'install'
        Assert ($output -notmatch '\[ERROR\]') 'Disposable installation failed'
        Write-Host "Initial RUNNING PID=$($service.ProcessId); SERVICE_INIT_COMPLETE present"
        & sc.exe query $name | Out-Host

        $oldPid = $service.ProcessId
        $since = Get-Date
        $script = 'var s=require("service-manager").manager.getService(' + (JavaScript-String $name) +
            ');s.restart().then(function(){s.close();process._exit(0);},function(e){console.log(e);s.close();process._exit(1);});'
        $restart = Start-JavaScript $script 'external-restart'
        $service = Wait-ServiceState $name 'Running' $oldPid
        Finish-Process $restart 'external-restart' | Out-Null
        Assert-RestartEvents $since $service.DisplayName
        Write-Host "External restart PID=$oldPid->$($service.ProcessId)"
        & sc.exe query $name | Out-Host

        & sc.exe stop $name | Out-Host
        Wait-ServiceState $name 'Stopped' | Out-Null
        & sc.exe query $name | Out-Host
        $trigger = Join-Path $runtime 'ma-028-self-trigger'
        $result = Join-Path $runtime 'ma-028-self-result'
        [IO.File]::WriteAllText($trigger, 'restart')
        $core = 'var fs=require("fs"),trigger=' + (JavaScript-String $trigger) +
            ';if(fs.existsSync(trigger)){fs.unlinkSync(trigger);setTimeout(function(){var s=require("service-manager").manager.getService(' +
            (JavaScript-String $name) + ');fs.writeFileSync(' + (JavaScript-String $result) +
            ',"isMe="+s.isMe()+" PID="+process.pid);if(!s.isMe()){throw new Error("Self identity failed");}s.restart();},2000);}'
        $script = 'var db=require("SimpleDataStore").Create(' + (JavaScript-String ($installed -replace '\.exe$', '.db')) +
            ');db.Put("CoreModule",Buffer.concat([Buffer.alloc(4),Buffer.from(' + (JavaScript-String $core) +
            ')]));db.Put("noUpdateCoreModule","1");process._exit(0);'
        Invoke-JavaScript $script 'core-fixture' | Out-Null
        & sc.exe start $name | Out-Host
        $service = Wait-ServiceState $name 'Running'
        $oldPid = $service.ProcessId
        $since = Get-Date
        $service = Wait-ServiceState $name 'Running' $oldPid
        Assert ((Test-Path -LiteralPath $result) -and ([IO.File]::ReadAllText($result) -eq "isMe=true PID=$oldPid")) 'Self-restart branch did not run in service context'
        Assert-RestartEvents $since $service.DisplayName
        Write-Host "Self restart isMe=true PID=$oldPid->$($service.ProcessId)"
        & sc.exe query $name | Out-Host

        $uninstall = Start-Agent $installed ("-uninstall --meshServiceName=$name") 'uninstall'
        Finish-Process $uninstall 'uninstall' | Out-Null
        $until = [DateTime]::UtcNow.AddSeconds(35)
        while ((Service-Snapshot $name) -or (Test-Path -LiteralPath $installed)) {
            Assert ([DateTime]::UtcNow -lt $until) 'Service removal or delayed binary deletion failed'
            Start-Sleep -Milliseconds 100
        }
        & sc.exe query $name | Out-Host
        Assert ($LASTEXITCODE -eq 1060) 'Service was not removed from SCM'
        Assert (-not (Test-Path -LiteralPath ("HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\" + $name))) 'Uninstall registration remains'
        $helpers = @(Get-CimInstance Win32_Process | Where-Object {
            $_.ExecutablePath -and $_.ExecutablePath.Contains('\ma-028\') -and $_.Name -like '*.exe'
        })
        Assert ($helpers.Count -eq 0) 'Detached helper remains'
        Write-Host 'Restart PASS'
        Write-Host 'UninstallFailure PASS'
    } finally {
        if ($createdRoot) {
            if (Service-Snapshot $name) {
                & sc.exe stop $name | Out-Host
                Wait-ServiceState $name 'Stopped' | Out-Null
                & sc.exe delete $name | Out-Host
            }
            $until = [DateTime]::UtcNow.AddSeconds(10)
            while (Service-Snapshot $name) {
                Assert ([DateTime]::UtcNow -lt $until) "Residual service: $name"
                Start-Sleep -Milliseconds 100
            }
            Remove-Item -LiteralPath $installationRoot -Recurse -Force
            Write-Host 'ma-028 cleanup complete'
        }
    }
}
if ($Case -in @('All','Restart','UninstallFailure')) {
    $Agent = (Resolve-Path (Join-Path $root $Agent)).Path
    foreach ($name in @('nativeResults','stopPolling','installerFailure','restart','uninstallFailure')) { Invoke-JavaScriptCase $name }
    Invoke-LiveLifecycle
}
