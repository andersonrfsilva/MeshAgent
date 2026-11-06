param([Parameter(Mandatory=$true)][string]$BuildRoot, [ValidateSet('Datastore','All')][string]$Case = 'Datastore')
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
