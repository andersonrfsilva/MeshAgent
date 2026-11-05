param([Parameter(Mandatory=$true)][string]$Agent)
$ErrorActionPreference = 'Stop'
$Agent = (Resolve-Path $Agent).Path
$temp = Join-Path $env:TEMP ('mesh-pipe-019-' + [Guid]::NewGuid().ToString('N'))
$name = 'MeshAcl019' + [Guid]::NewGuid().ToString('N')
$user = 'ma019' + [Guid]::NewGuid().ToString('N').Substring(0, 10)
$password = 'Ma019!' + [Guid]::NewGuid().ToString('N')
$children = New-Object System.Collections.ArrayList
$accountCreated = $false
New-Item -ItemType Directory $temp | Out-Null
function Assert($condition, $message) { if (!$condition) { throw $message } }
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using Microsoft.Win32.SafeHandles;
public static class Pipe019 {
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode)] static extern uint GetNamedSecurityInfo(string name, int type, uint info, out IntPtr owner, out IntPtr group, out IntPtr dacl, out IntPtr sacl, out IntPtr sd);
    [DllImport("advapi32.dll")] static extern uint GetSecurityDescriptorLength(IntPtr sd);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool LogonUser(string user, string domain, string password, int type, int provider, out SafeAccessTokenHandle token);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr sa, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern SafeFileHandle CreateNamedPipe(string path, uint mode, uint pipeMode, uint count, uint outSize, uint inSize, uint timeout, IntPtr sa);
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, uint n, out uint done, IntPtr ov);
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, uint n, out uint done, IntPtr ov);
    public static RawSecurityDescriptor Security(string path) {
        IntPtr o,g,d,s,sd;
        uint error=GetNamedSecurityInfo(path,6,4,out o,out g,out d,out s,out sd);
        if(error!=0) throw new Win32Exception((int)error);
        try { byte[] b=new byte[GetSecurityDescriptorLength(sd)]; Marshal.Copy(sd,b,0,b.Length); return new RawSecurityDescriptor(b,0); }
        finally { LocalFree(sd); }
    }
    public static SafeFileHandle Open(string path) {
        SafeFileHandle h=CreateFile(path,0x100003,0,IntPtr.Zero,3,0x110000,IntPtr.Zero);
        if(h.IsInvalid) { h.Dispose(); throw new Win32Exception(Marshal.GetLastWin32Error()); }
        return h;
    }
    public static void Exchange(SafeFileHandle h) {
        byte[] b=new byte[]{19,27,35}; uint done;
        if(!WriteFile(h,b,3,out done,IntPtr.Zero)||done!=3) throw new Exception("Pipe write failed");
        byte[] reply=new byte[3];
        if(!ReadFile(h,reply,3,out done,IntPtr.Zero)||done!=3||reply[0]!=19||reply[1]!=27||reply[2]!=35) throw new Exception("Pipe echo failed");
    }
    public static void Ordinary(string path,string user,string password) {
        SafeAccessTokenHandle token;
        if(!LogonUser(user,".",password,2,0,out token)) throw new Win32Exception(Marshal.GetLastWin32Error());
        using(token) using(WindowsImpersonationContext context=WindowsIdentity.Impersonate(token.DangerousGetHandle())) {
            if(new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator)) throw new Exception("Test account is administrator");
            using(SafeFileHandle duplicate=CreateNamedPipe(path,3,8,2,4096,4096,0,IntPtr.Zero)) {
                int error=Marshal.GetLastWin32Error();
                if(!duplicate.IsInvalid||error!=5) throw new Exception("Ordinary account could create instance or unexpected error: "+error);
            }
            using(SafeFileHandle h=Open(path)) { Exchange(h); }
        }
    }
}
'@
function Start-AgentScript([string]$label, [string]$script) {
    $file = Join-Path $temp ($label + '.js')
    [IO.File]::WriteAllText($file, $script)
    $out = Join-Path $temp ($label + '.out')
    $err = Join-Path $temp ($label + '.err')
    $expression = "eval(require('fs').readFileSync('" + $file.Replace('\','/') + "').toString())"
    $p = Start-Process -FilePath $Agent -ArgumentList @('-exec', ('"' + $expression + '"')) -PassThru -RedirectStandardOutput $out -RedirectStandardError $err
    [void]$children.Add($p)
    return @{ Process=$p; Output=$out; Error=$err }
}
function Wait-Marker($child, [string]$marker) {
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        $text = [IO.File]::ReadAllText($child.Output)
        if ($text.Contains($marker)) { return }
        if ($child.Process.HasExited) { break }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    throw ('Missing ' + $marker + ': ' + $text + [IO.File]::ReadAllText($child.Error))
}
function Server-Script([string]$pipe, [bool]$all) {
    $writable = if ($all) { 'true' } else { 'false' }
    return "var s=require('net').createServer(function(c){c.on('data',function(d){c.write(d);});}); s.on('error',function(e){throw e;}); s.listen({path:String.fromCharCode(92,92)+'.'+String.fromCharCode(92)+'pipe'+String.fromCharCode(92)+'$pipe',writableAll:$writable,maxConnections:2}); console.log('PIPE_READY'); setInterval(function(){},1000);"
}
try {
    $server = Start-AgentScript 'server' (Server-Script $name $true)
    Wait-Marker $server 'PIPE_READY'
    $path = '\\.\pipe\' + $name
    # The Win32 path works even when the filesystem provider rejects named pipes.
    $sd = [Pipe019]::Security($path)
    $masks = @{}
    foreach ($ace in $sd.DiscretionaryAcl) {
        Assert ($ace.AceType -eq [Security.AccessControl.AceType]::AccessAllowed) 'Unexpected ACE type'
        $masks[$ace.SecurityIdentifier.Value] = $ace.AccessMask
    }
    Assert ($masks.Count -eq 3) 'Expected exactly three SIDs'
    Assert ($masks['S-1-1-0'] -eq 0x100003) 'World mask is not data-only'
    Assert (($masks['S-1-1-0'] -band 4) -eq 0) 'World can create pipe instances'
    Assert ($masks['S-1-5-18'] -eq 0x1f01ff) 'SYSTEM lacks full control'
    Assert ($masks['S-1-5-32-544'] -eq 0x1f01ff) 'Administrators lack full control'
    Write-Output 'ACL_MASKS_PASS World=0x00100003 SYSTEM=0x001f01ff Administrators=0x001f01ff'

    & net.exe user $user $password /add | Out-Null
    Assert ($LASTEXITCODE -eq 0) 'Could not create ordinary test account'
    $accountCreated = $true
    [Pipe019]::Ordinary($path,$user,$password)
    Write-Output 'ORDINARY_USER_PASS'
    Start-Sleep -Milliseconds 300
    $first = [Pipe019]::Open($path)
    try {
        [Pipe019]::Exchange($first)
        Start-Sleep -Milliseconds 300
        $second = [Pipe019]::Open($path)
        try { [Pipe019]::Exchange($second); [Pipe019]::Exchange($first) } finally { $second.Dispose() }
    } finally { $first.Dispose() }
    Start-Sleep -Milliseconds 300
    $again = [Pipe019]::Open($path)
    try { [Pipe019]::Exchange($again) } finally { $again.Dispose() }
    Write-Output 'TWO_CLIENTS_RECONNECT_PASS'

    $duplicate = Start-AgentScript 'duplicate' ("var failed=0; for(var i=0;i<100;++i){var s=require('net').createServer();try{s.listen({path:String.fromCharCode(92,92)+'.'+String.fromCharCode(92)+'pipe'+String.fromCharCode(92)+'$name',writableAll:true,maxConnections:2});throw new Error('Duplicate listen succeeded');}catch(e){if(String(e).indexOf('Error Creating Named Pipe:')<0){throw e;}++failed;}} if(failed!==100){throw new Error('Missing failures');} console.log('DUPLICATE_100_PASS');process.exit(0);")
    Wait-Marker $duplicate 'DUPLICATE_100_PASS'
    Assert ($duplicate.Process.WaitForExit(10000)) 'Duplicate test did not exit'
    Assert ($duplicate.Process.ExitCode -eq 0) 'Duplicate test failed'
    Write-Output 'DUPLICATE_100_PASS'

    $default = Start-AgentScript 'default' (Server-Script ($name+'Default') $false)
    Wait-Marker $default 'PIPE_READY'
    $h = [Pipe019]::Open('\\.\pipe\'+$name+'Default')
    try { [Pipe019]::Exchange($h) } finally { $h.Dispose() }
    Write-Output 'DEFAULT_DACL_PASS'

    $probe = New-Object IO.Pipes.NamedPipeServerStream(($name+'Sqos'),[IO.Pipes.PipeDirection]::InOut,1,[IO.Pipes.PipeTransmissionMode]::Byte,[IO.Pipes.PipeOptions]::Asynchronous)
    try {
        $pending = $probe.BeginWaitForConnection($null,$null)
        $client = Start-AgentScript 'client' ("var c=require('net').createConnection({path:String.fromCharCode(92,92)+'.'+String.fromCharCode(92)+'pipe'+String.fromCharCode(92)+'${name}Sqos'},function(){c.write('x');}); c.on('error',function(e){throw e;});setInterval(function(){},1000);")
        Assert ($pending.AsyncWaitHandle.WaitOne(10000)) 'SQOS client did not connect'
        $probe.EndWaitForConnection($pending)
        Assert ($probe.ReadByte() -eq 120) 'SQOS client did not write'
        $script:level = $null
        $probe.RunAsClient([IO.Pipes.PipeStreamImpersonationWorker]{ $script:level = [Security.Principal.WindowsIdentity]::GetCurrent().ImpersonationLevel })
        Assert ($script:level -eq [Security.Principal.TokenImpersonationLevel]::Identification) ('Unexpected SQOS: '+$script:level)
        Write-Output 'SQOS_PASS Identification'
    } finally { $probe.Dispose() }
    Write-Output 'PIPE_SECURITY_PASS'
} finally {
    foreach ($p in $children) { if (!$p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }; $p.Dispose() }
    if ($accountCreated) { & net.exe user $user /delete | Out-Null }
    Remove-Item -LiteralPath $temp -Recurse -Force
}
