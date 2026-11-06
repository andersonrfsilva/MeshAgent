param([Parameter(Mandatory=$true)][string]$Agent, [string]$Fixture = "$PSScriptRoot\..\net-pipe-end.js", [string]$Case = 'all')
$ErrorActionPreference = 'Stop'
$cases = if ($Case -eq 'all') { @('end', 'double', 'close', 'throw', 'sequential') } else { @($Case) }
foreach ($mode in $cases) {
    foreach ($maximum in @(1, 2)) {
        $prefix = Join-Path (Split-Path $Agent) 'ma-032-end'
        $log = "$prefix.log"
        $cmd = "$prefix.cmd"
        Remove-Item $log -ErrorAction SilentlyContinue
        $fixturePath = (Resolve-Path $Fixture).Path.Replace('\', '/')
        @('@echo off', "set MA032_CASE=$mode", "set MA032_MAX=$maximum", "`"$Agent`" -exec `"eval(require('fs').readFileSync('$fixturePath').toString())`" > `"$log`" 2>&1", 'exit /b %errorlevel%') | Set-Content $cmd -Encoding ASCII
        $child = Start-Process cmd.exe -ArgumentList '/d', '/c', "`"$cmd`"" -PassThru -WindowStyle Hidden
        try {
            $deadline = [DateTime]::UtcNow.AddSeconds(20)
            do {
                Start-Sleep -Milliseconds 50
                $text = if (Test-Path $log) { Get-Content $log -Raw } else { '' }
                if ($child.HasExited) { throw "Agent exited before listening: $text" }
                if ([DateTime]::UtcNow -gt $deadline) { throw 'Listening timeout' }
            } until ($text -match 'LISTENING')
            if ($text -notmatch 'PATH=([^\r\n]+)') { throw 'Missing pipe path' }
            $pipeName = $Matches[1].Substring(9)
            Write-Output "CASE=$mode MAX=$maximum"
            Write-Output 'LISTENING'
            $connections = if ($mode -eq 'sequential') { 100 } else { 1 }
            for ($i = 0; $i -lt $connections; ++$i) {
                $client = [System.IO.Pipes.NamedPipeClientStream]::new('.', $pipeName, [System.IO.Pipes.PipeDirection]::InOut, [System.IO.Pipes.PipeOptions]::Asynchronous)
                try {
                    $client.Connect(5000)
                    $pending = $client.ReadAsync((New-Object byte[] 1), 0, 1)
                    if (-not $pending.Wait(5000)) { throw 'Client close timeout' }
                    if ($pending.Result -ne 0) { throw 'Expected EOF' }
                    Write-Output 'CLIENT_CLOSED'
                } finally { $client.Dispose() }
            }
            if (-not $child.WaitForExit(10000)) { throw 'Agent exit timeout' }
            $text = Get-Content $log -Raw
            Write-Output $text
            Write-Output "EXIT=$($child.ExitCode)"
            if ($child.ExitCode -ne 0 -or $text -match 'FATAL EXCEPTION|FAIL=|access violation|stack underflow') { throw 'Agent failed' }
            if (($text | Select-String -Pattern 'END_RETURNED' -AllMatches).Matches.Count -ne $connections) { throw 'Missing end return' }
        } catch {
            if (Test-Path $log) { Write-Output (Get-Content $log -Raw) }
            throw
        } finally {
            Get-Process | Where-Object { $_.Path -and $_.Path -like '*ma-032*' -and $_.Path -eq $Agent } | Stop-Process -Force
            Remove-Item $cmd, $log -ErrorAction SilentlyContinue
        }
    }
}
