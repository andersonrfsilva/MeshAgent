# MeshCentral Agent

## Table of Contents

[About](#about)  
[Social Media](#social-media)  
[Releases](#releases)\
[MSH format](#msh-format)  
[Self Test](#self-test)  
[Feedback](#feedback)  
[License](#license)
## About

The MeshCentral Agent is the software that runs on remote devices and connects to the MeshCentral server to allow for remote device management. This agent is compiled for Windows, many different Linux distributions, macOS and FreeBSD. In addition compiled for many different processors x86-32, x86-64, ARM, MIPS. For most users, install the MeshCentral server first and install the agent from your server.

For more information, [visit MeshCentral.com](https://www.meshcentral.com).

## Social Media
[YouTube](https://www.youtube.com/channel/UCJWz607A8EVlkilzcrb-GKg/videos)  
[Reddit](https://www.reddit.com/r/MeshCentral/)  
[X](https://x.com/MeshCentral)  
[BlogSpot](https://meshcentral2.blogspot.com/)  
[LinkedIn](https://www.linkedin.com/groups/13067101/)  

## Releases

See [Agent releases](docs/releases.md) for version tags, beta releases, release
assets and migration of the binaries previously bundled with MeshCentral.

### Windows service self-update

The updater stages a copy of the current agent as `<target>.update-worker.exe`.
The candidate never hosts updater code: SCM executes it only after replacement.
Candidates must have an `MZ` header and exceed 1 MiB before a transaction lock is created.
The launcher waits up to ten seconds for the worker handshake. A failed launch
removes the lock and candidate; service startup also reclaims abandoned launch
transactions. Active transactions and backup/stage evidence remain for operator
recovery after real update failures.

The worker removes its own staged image with POSIX file disposition on Windows
10 1709 / Server 2019 and newer. If unsupported, it schedules deletion at reboot
and logs that fallback. A later startup of this agent also removes an abandoned
worker image. This does not require the replacement agent to embed updater code.

## MSH format
The MeshAgent gets it's security and connection instructions from a .msh text file formatted with each line being a "key=value". The .msh file is generally created by the MeshCentral server and, for example, would look like this:

```
MeshName=MyComputers
MeshType=2
MeshID=0xEDBE1BE...
ServerID=D99362D5...
MeshServer=wss://example.com:443/agent.ashx
```

Here is a list of the possible keys that are currently supported by the agent. Note that the key name must have the exact capitalization:

| Option | Description |
|---|---|
| `AgentCapabilities` | Bitmask specifying supported agent capabilities. |
| `agentName` | If set, sent to the server instead of the hostname. |
| `ClientCertPem` | Path to a PEM file holding a private key followed by a certificate. If set, this certificate is presented as the TLS client certificate on the control channel and on relay tunnels, for example when the server sits behind a reverse proxy that requires mTLS. Does not affect the agent identity certificate or the NodeID. |
| `compactDirtyMinimum` | Minimum dirty bytes threshold for the `db.compact()` operation. |
| `consoleTextMaxRate` | Rate limit for `sendConsoleText`. Default is 10 messages per second. |
| `controlChannelDebug` | If set, logs/displays control channel messages (except JSON messages). |
| `controlChannelIdleTimeout` | Idle timeout in seconds; sends Ping/Pong to server to keep connection alive. |
| `coreDumpEnabled` | If set, writes a dump file when the agent crashes. |
| `disableUpdate` | If set, prevents the agent from self-updating. |
| `noUpdateCoreModule` | If set, prevents the agent from accepting a new meshcore from the server. |
| `enableILibRemoteLogging` | Port number to enable web logging. Disabled if not set. Only read by debug builds made with `DEBUG=1 WEBLOG=1` or the Visual Studio Debug configuration. |
| `fakeUpdate` | If set, agent self-updates to the same version. Sets `disableUpdate` on completion. |
| `forceUpdate` | If set, causes the agent to perform a self-update on next start. |
| `ignoreProxyFile` | If set, causes the agent to ignore any proxy settings. |
| `logUpdate` | If set, causes the agent to log self-update status. |
| `logRotate` | If set to N (greater than 0), rotates the log file when it reaches `maxLogSize`, keeping N older copies (`meshagent.log.1` … `meshagent.log.N`). |
| `logTruncate` | If set, clears the log file and continues when it reaches `maxLogSize` instead of stopping. Ignored if `logRotate` is set. |
| `jsDebugPort` | Specifies a JS debugger port. Only works in debug builds made with `DEBUG=1` or the Visual Studio Debug configuration. |
| `maxLogSize` | Maximum size in bytes of the log file (`meshagent.log`). Default 524288 (512 KiB). When reached, logging stops by default unless `logRotate` or `logTruncate` is set. |
| `nocertstore` | Windows only. Forces the agent to use OpenSSL instead of WinCrypto for cert generation/storage. |
| `readonly` | If set, forces the agent to open the database in read-only mode. |
| `readmsh` | If set while db is in read-only mode, caches the local `.msh` file in the read-only db. |
| `remoteMouseRender` | If set, always renders the remote mouse cursor for KVM. |
| `showModuleNames` | If set, displays module names when loaded for the first time. |
| `skipmaccheck` | If set, the agent will not change NodeID on local MAC address changes. |
| `slaveKvmLog` | Linux only. Enables logging inside the child KVM process. |
| `WebProxy` | Manually specifies proxy configuration. |

Many of these values are used by developers and are not typically used in normal use.

### Self-update on Linux, BSD and macOS
The new executable is moved over the installed one with a single `rename()`, so the installed agent is never deleted or truncated first. If the update file is on another filesystem, it is copied to a temporary file next to the installed executable and that file is renamed into place. The mode of the installed executable is kept. If any step before the replacement fails, the installed executable is left untouched, the stage and `errno` are written to stderr, and the agent is not restarted. Services are restarted by running `service`, `launchctl` or `initctl` directly (no shell), with the service name as one argument. SYSTEMD and PROCD installs exit and rely on the supervisor, and only do so after a successful replacement. The Windows console/tray updater is unchanged.

To test on a disposable instance only, with a test server of your own: remove `disableUpdate` from the `.msh`, set `fakeUpdate=1`, `forceUpdate=1` and `logUpdate=1`, start the agent, then check `grep -F 'SelfUpdate ->' meshagent.log`. `fakeUpdate` and `forceUpdate` set `disableUpdate` when done, so a second start does not update again. Repeat with a read-only destination directory (the old executable and its hash and mode must remain) and with the update file on another filesystem.

## Special notes for BSD systems
You'll need to mount procfs, which isn't mounted by default on FreeBSD. Add the following line to /etc/fstab
```
proc	/proc	procfs	rw	0	0
```
If you don't reboot, then you can manually mount with the command:
```
mount -t procfs proc /proc
```
In addition, it is recommended to install bash, which you can do with the following command:
```
pkg install bash
```

## Special Note about KVM Support on Linux: 
If you get an error stating that an Xauthority cannot be found, and asking if your DM is configured to use X, 
or if you get a black screen when connecting to the login screen, you may need to: 
* Open /etc/gdm/custom.conf or /etc/gdm3/custom.conf
* Uncomment: WaylandEnable=false.
* Add the following line to the [daemon] section:
```
DefaultSession=gnome-xorg.desktop
```

If you are using LightDM, and the child KVM process unexpectedly closes while connecting to the login screen,
you'll need to:
* Open /etc/lightdm/lightdm.conf
* Uncomment the following line from the [LightDM] section:
```
user-authority-in-system-dir=false
```


##	Special Note For ChromeOS:
You need to disable rootfs verification, in order to install the meshagent service.
After running the following commands, and rebooting, you should be able to install the meshagent service.
```
sudo su -
cd /usr/share/vboot/bin/
./make_dev_ssd.sh --remove_rootfs_verification
```
The above line will return a warning, but it will tell you the boot partition number, which you 
will need when specifying the above command again, this time with the --partions options. Specify the number instead of (ID)
```
./make_dev_ssd.sh --remove_rootfs_verification --partitions ID
reboot
```
When you are ready to install the agent, you'll need to copy the binary to a path that is not marked noexec, like /usr/local,
so that you can execute the installer from there.

## Build Hardening
Compile and link hardening flags live in `HARDEN_CFLAGS` / `HARDEN_LDFLAGS` in the makefile, not in the per-architecture `CEXTRA` overrides, so every ARCHID inherits them. Each flag is probed with the selected compiler against `meshcore/dummy.c` and dropped only if that compiler rejects it:

| Flag | Where | Purpose |
|---|---|---|
| `-fstack-protector` | compile | stack protector |
| `-D_FORTIFY_SOURCE=2` | compile | fortified libc calls (effective with `-O2`, i.e. release builds) |
| `-Wformat -Wformat-security` | compile | format string warnings |
| `-Wl,-z,relro,-z,now` | final ELF link | full RELRO, immediate binding |
| `-Wl,-z,noexecstack` | final ELF link | non-executable stack |

The ELF link flags are applied to Linux and BSD builds and also when `SKIPFLAGS` is set. They are not passed on macOS.

Check a built binary with:
```
sh test/build-hardening.sh meshagent_x86-64
```

PIE is deferred. A `-fPIE -pie` link of ARCHID 6 fails because the vendored `libturbojpeg.a` (and the prebuilt OpenSSL archives) are not position independent (`R_X86_64_32S` relocation against `jpeg_natural_order`), so the existing `-no-pie` probe stays. PIE needs those archives rebuilt with `-fPIC`.

Legacy toolchains (`PATH_MIPS` GCC 3.4.6, `PATH_ARM5`, `PATH_POGO`, `PATH_LINARO`, `PATH_POKY`/`PATH_POKY64`, `PATH_RPI` and the OpenWrt toolchains) are unverified: they were not available to probe, so their flag support is not recorded here. Only ARCHID 6 (x86-64 glibc, native) was built and checked.

The libjpeg-turbo header baseline is 1.5.2 (`lib-jpeg-turbo/includes/jconfig.h`); the provenance of each prebuilt archive is not verified.

## Self Test
The MeshAgent has the ability to run a self test script, to aid in testing features of the Mesh Agent in consistent/reproducable fashion. 

There are two modes of operation of the self test:
* Stand-alone Mode. This runs the tests in place directly from the command line
* IPC Mode. This opens an IPC to a currently running/installed agent, and runs the tests from there.

The easiest way to run the self tests, is by using Stand-alone mode, as it can be quickly setup and run anywhere. To get started, you will
need make sure that the agent that you will be testing, has successfully connected to the server at least once. This is becuase the self test 
will simulate a server connection with the agent, so the agent will need to be running the meshcore that was pushed by the server, which is 
stored in the db. If the agent has not yet connected with a server, or the meshcore is missing from the .db, the self test will error out 
with a message stating that the meshcore could not be loaded.

Once the agent has successfully connected at least once, simply exit/stop the agent. Make sure that you have placed a copy of the agent-selftest.js
file from the modules folder of the agent repository to the folder where the agent that you wish to test is located. 

To start the test on Windows, from a command prompt, simply run the agent from the command line, with the --selfTest=1 switch:
```
MeshAgent --selfTest=1
```
The self test does not explicitly need an elevated command prompt to run, but some tests, such as the AMT tests require elevated permissions.

To start the test on other platforms, simply run the agent from a console session. It will run best from a GUI capable console session, so that
it can test features such as user consent. If you use SU to elevate the self test, it is best to pass in the -p flag, to preserve the envionment
variables. To start the test, simply run the agent with the --selfTest=1 switch:
```
./MeshAgent --selfTest=1
```

To run the self test in IPC Mode, requires a little more preparation. For security reasons, by default the agent does not allow running 'eval' 
commands thru the IPC channel, however, the Self Test IPC Mode, requires this functionality. The simplest way to allow this command, is to add
the following entry in the msh configuration file of the agent, then restart the agent:
```
debugConsole=1
```

To verify if this flag has been enabled, from the console tab for the agent, run the following command:
```
eval debugConsole
```
If this returns 'true', then you are ready to run the self test in IPC Mode.
To start the self test in IPC Mode, start the self test similarly to how you launch the Stand Alone test, from an elevated console, but add the
following command line switch:
```
--serviceName="xxx"
```
substituting xxx, with the service name of the agent you are trying to test. If you do not know the service name, you can navigate to the folder
that contains the agent, and run the the agent from the command line with the following command line switch:
```
-name
```
This will return the service name for that agent.

After concluding the tests, you can again disable the debugConsole flag by editing the msh configuration file of the agent like the following, and restarting the agent:
```
debugConsole=
```
This will ensure that the debugConsole flag is cleared on the agent. This can be verified by running the following console command, similar to before. It should return false:
```
eval debugConsole
```

## Self Test Coverage
The following is the list of basic tests that the Stand Alone test mode will test:
* Server Initialization. This verifies that the agent sends the correct startup sequence to the server.
* AMT/LMS. If detected, will attempt to verify LMS operation.
* Console command. Verifies that the agent is responsive to performing console commands.
* Basic Telemetry. Verifies the operation of some basic telemetry operations requested from the server.
* Web RTC. Verifies ability to establish Peer Data Channels, and transfer large data chunks.
* Non-English UTF8 Dialog Boxes. Linux specific test to verify capability to display non-english utf8 characters on configurable dialog boxes.
* Tunnel Sessions. Verifies ability of agent to establish tunnel session with server.
* Remote Terminal. Verifies ability of agent to establish terminal session with user-consent.
* Remote KVM. Verifies ability of agent to establish KVM session with user-consent, and verifies receipt of correct KVM packets.
* File Transfer Upload. Verifies ability to upload files, by uploading a random stream of bytes.
* File Transfer Download. Verifies ability to doanload files, by downloading the bytes uploaded in previous test, and verifying CRC.

In addition to the above tests, IPC Mode test adds the following tests:
* Mesh Core Dump Test. Attempts to clear/restart JS core while running KVM test, verifying the agent does not crash. 
* Service Restart Test. Verifies that the agent can successfully restart itself.


## Local IPC (child-container and win-dispatcher)

On Windows, `child-container` and `win-dispatcher` start a helper process (for example in another user's session) and talk to it over named pipes.

* Each launch creates a fresh 128-bit random token and an unpredictable pipe name. Both are passed to the helper in its private `-b64exec` bootstrap.
* The first connection to a pipe is not trusted. The helper must send an authentication frame first (`{ "command": "auth", "token": ..., "channel": ... }`). `win-dispatcher` authenticates its primary and control pipes independently (channels `primary` and `control`). No module code or command is sent, and no `ready`/`connection` event is published, before authentication. A connection that fails authentication or framing is closed alone; the legitimate helper can still connect.
* Framed messages use a 4-byte little-endian total length (including the header) followed by UTF-8 JSON. The total frame length is limited to 1 MiB (1,048,576 bytes); shorter than 4 or larger frames, and invalid JSON, close that socket. Messages that would exceed the limit cannot be sent.
* Pipes are writable by all users only when the caller names another user (`options.user` or `options.uid`), because a cross-session helper needs access to the pipe. Same-owner launches use the default pipe ACL.
* The token is not an isolation boundary against administrators, or against local users who can read the helper's command line.

## Native regression integration

`make test` runs the combined ASan/UBSan native suites. Digest and WebSocket fixtures use distinct session helpers. Failed datastore compaction rebuilds its in-memory index without truncating the original file; normal open-time repair remains unchanged.

## Feedback
If you encounter a problem or have a suggestion to improve the product, you may file an [issue report](https://github.com/Ylianst/MeshAgent/issues/)

If you are filing a problem report, you should include:
* The version of the software you are using
* The Operating System and version
* The observed output
* The expected output
* Any troubleshooting you took to resolve the issue yourself
* Any other similar reports

## License
This software is licensed under [Apache 2.0](https://www.apache.org/licenses/LICENSE-2.0).
