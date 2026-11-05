/*
Copyright 2019-2022 Intel Corporation

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/


//
// win-dispatcher is used as a helper function to be able to dispatch
// code to be executed by a child process, by way of using an IPC to interact
// with the child process
//

//
// This was an anonymous function that was pulled out, so that the 
// JS runtime would not try to create strong references to parent scoped objects, 
// when the anonymous function was used as a function callback
//
function empty_func()
{
    var p = this.parent;
    if (p != null)
    {
        if (p._ipc) { p._ipc.parent = null };
        if (p._ipc2) { p._ipc2.parent = null; }
        if (p._client) { p._client._parent = null; }
        p._client = null;
        if (p._control) { p._control._parent = null; }
        p._control = null;
        p = null;
    }
}

//
// This was an anonymous function that was pulled out, so that the 
// JS runtime would not try to create strong references to parent scoped objects, 
// when the anonymous function was used as a function callback
//
function empty_func2()
{
}

//
// This function sends a command via IPC to the child process to invoke an action
//
function ipc_invoke(method, args)
{
    this._control.write(require('ipc-frames').encode({ command: 'invoke', value: { method: method, args: args } }));
}

function ipc1_finalized()
{
    //console.log('IPC1 Finalized');
}
function ipc2_finalized()
{
    //console.log('IPC2 Finalized');
}
function ipc1_server_finalized()
{
    //console.log('IPC1 Server Finalized');
}
function ipc2_server_finalized()
{
    //console.log('IPC2 Server Finalized');
}

//
// Returns numBytes of cryptographic randomness as hex. Throws if the native RNG is unavailable; there is no weaker fallback.
//
function newHex(numBytes)
{
    var b = require('EncryptionStream').GenerateRandom(numBytes);
    if (b == null || b.length != numBytes) { throw ('Secure random generator unavailable'); }
    return (b.toString('hex'));
}

//
// Close a socket that failed authentication or framing. Only that socket is affected.
//
function dropSocket(s)
{
    try { if (typeof (s.destroy) == 'function') { s.destroy(); } else { s.end(); } } catch (x) { }
}

function removeCandidate(srv, s)
{
    var i;
    if (srv._candidates && (i = srv._candidates.indexOf(s)) >= 0) { srv._candidates.splice(i, 1); }
}

// Data handler for every framed socket; the parser is kept in s._frames
function framed_data(c)
{
    this._frames.push(c);
}

// The child cannot trust a parent that sends invalid frames
function frame_error_exit()
{
    process.exit();
}

//
// Connection handler for both pipes. The first connection is NOT trusted: every connection is a candidate until its
// first frame is a valid { command: 'auth', token: <token>, channel: <this pipe's channel> }. Nothing is sent to a
// candidate before that, and a bad candidate only closes itself.
//
function candidate_connection(s)
{
    var srv = this;
    srv._candidates.push(s);
    s._authed = false;
    s.on('error', empty_func2);
    s.on('close', function () { removeCandidate(srv, s); });
    s._frames = require('ipc-frames').create(function (cmd)
    {
        if (s._authed) { return; }  // The child sends nothing after authentication on the control channel
        if (require('ipc-frames').isAuth(cmd, srv._token, srv._channel)) { s._authed = true; dispatcher_authenticated(srv, s); }
        else { s._frames.detach(); removeCandidate(srv, s); dropSocket(s); }
    }, function () { removeCandidate(srv, s); dropSocket(s); });
    s.on('data', framed_data);
}

//
// A candidate authenticated. Publish its channel; the connection event fires only when BOTH channels are authenticated.
//
function dispatcher_authenticated(srv, s)
{
    var i, d, p = srv.parent;
    for (i = 0; i < srv._candidates.length; ++i) { if (srv._candidates[i] != s) { dropSocket(srv._candidates[i]); } }
    srv._candidates = [];
    if (p == null) { dropSocket(s); return; }

    if (srv._channel == 'control')
    {
        // Secondary channel: stays framed
        p._control = s;
        p._controlAuthed = true;
        s._parent = srv;
        srv.close();
        p.invoke = ipc_invoke;
        s.on('end', empty_func2); // DO NOT DELETE this line! 
        s.on('~', ipc2_finalized);
    }
    else
    {
        // Primary channel: switches from framing to a raw stream. Keep any bytes that arrived with the auth frame.
        s._tail = s._frames.detach();
        s.removeListener('data', framed_data);
        s.pause();
        p._client = s;
        p._primaryAuthed = s;
        s._parent = srv;
        srv.close();
        s.descriptorMetadata = 'win-dispatcher, ' + p.options.launch.module + '.' + p.options.launch.method + '()'; // Set metadata for FDSNAPSHOT

        for (var m in p.options.modules)
        {
            // Enumerate each module passed in, and pass it along to the child via IPC
            s.write(require('ipc-frames').encode({ command: 'addModule', value: { name: p.options.modules[m].name, js: p.options.modules[m].script } }));
        }

        // Launch the specified module/function via IPC
        s.write(require('ipc-frames').encode({ command: 'launch', value: { split: p.options.launch.split ? true : false, module: p.options.launch.module, method: p.options.launch.method, args: p.options.launch.args } }));
        s.on('~', ipc1_finalized);
    }

    if (p._primaryAuthed != null && p._controlAuthed)
    {
        s = p._primaryAuthed;
        p._primaryAuthed = null;
        d = s._tail;
        s._tail = null;
        p.emit('connection', s);
        if (d != null && d.length > 0) { s.unshift(d); }
    }
}

// Shutdown the IPC to the child. The child will detect this and shutdown as well.
function dispatcher_shutdown()
{
    var i;
    for (i = 0; this._ipc && i < this._ipc._candidates.length; ++i) { dropSocket(this._ipc._candidates[i]); }
    for (i = 0; this._ipc2 && i < this._ipc2._candidates.length; ++i) { dropSocket(this._ipc2._candidates[i]); }
    this._ipc.close();
    this._ipc2.close();
    this._ipc = null;
    this._ipc2 = null;
}

//
// Dispatch an operation to a child process
//
function dispatch(options)
{
    // These are the minimum options that MUST be passed in
    if (!options || !options.modules || !options.launch || !options.launch.module || !options.launch.method || !options.launch.args) { throw ('Invalid Parameters'); }

    var ret = { options: options };
    require('events').EventEmitter.call(ret, true).createEvent('connection');

    //
    // Create TWO IPC channels to the child process... The primary is used to implement a stream directly to the child process's stream object
    // The secondary IPC channel is used as a "control channel" with the child process itself.
    //
    ret._ipc = require('net').createServer(); ret._ipc.parent = ret;
    ret._ipc2 = require('net').createServer(); ret._ipc2.parent = ret;
    ret._ipc.on('close', empty_func);
    ret._ipc2.on('close', empty_func);
    ret._ipc.once('~', ipc1_server_finalized);
    ret._ipc2.once('~', ipc2_server_finalized);

    // Fresh per-dispatch secrets. There is deliberately no fallback to a weaker random source.
    var token = newHex(16);
    var ipcId = newHex(8);
    ret._ipcPath = '\\\\.\\pipe\\taskRedirection-' + ipcId;
    ret._ipc._token = token; ret._ipc._channel = 'primary'; ret._ipc._candidates = [];
    ret._ipc2._token = token; ret._ipc2._channel = 'control'; ret._ipc2._candidates = [];

    // Cross-session launches (explicit user/uid) need the other user's access to the pipes, so only then are they writable by all.
    // Same-owner launches keep the default ACL. The token only defends against accidental or hostile first connectors;
    // it is not a boundary against administrators or anyone who can read the child's command line.
    var all = (options.user != null || options.uid != null);
    ret._ipc.listen({ path: ret._ipcPath, writableAll: all });
    ret._ipc2.listen({ path: ret._ipcPath + 'C', writableAll: all });

    //
    // The child process will hide the console, and then initalize as a client to the parent process
    //
    var str = Buffer.from("require('win-console').hide();require('win-dispatcher').connect(" + JSON.stringify(ipcId) + "," + JSON.stringify(token) + ");").toString('base64');
    ret._ipc2.on('connection', candidate_connection);
    ret._ipc.on('connection', candidate_connection);
    ret.close = dispatcher_shutdown;

    try
    {
        //
        // Try to fetch user/domain settings to configure the child process
        //
        var user = null;
        var domain = null;
        if(options.user == null)
        {
            // 
            // If no user was specified, we'll use the same user as the parent
            //
            if (require('user-sessions').getProcessOwnerName(process.pid).tsid == 0)
            {
                user = 'SYSTEM'
            }
            else
            {
                var info = require('user-sessions').getProcessOwnerName(process.pid);
                user = info.name;
                domain = info.domain;
            }   
        }
        else
        {
            var u = options.user;
            if (u[0] == '"') { u = u.substring(1, u.length - 1); }
            var tokens = u.split('\\');
            if(tokens.length!=2) { throw('invalid user format');}
            user = tokens[1];
            domain = tokens[0];
        }

        console.info1('user- ' + user, 'domain- ' + domain);

        //
        // Use the windows scheduler to schedule the child process to run as the specified user, immediately
        //
        var task = { name: 'MeshUserTask', user: user, domain: domain, execPath: process.execPath, arguments: ['-b64exec ' + str] };
        require('win-tasks').addTask(task);
        require('win-tasks').getTask({ name: 'MeshUserTask' }).run();
        require('win-tasks').deleteTask('MeshUserTask');
        return (ret);
    }
    catch(xx)
    {
        console.info1(xx);
    }

    //
    // If we get here, it means we were unable to use the Windows Task Schedular COM API, so we will
    // fallback to using SCHTASKS instead
    //
    console.info1('Using SCHTASKS...');

    var taskoptions = { env: { _target: process.execPath, _args: '-b64exec ' + str, _user: '"' + options.user + '"' } };
    for (var c1e in process.env)
    {
        taskoptions.env[c1e] = process.env[c1e];
    }

    //
    // We're going to use Windows Powershell to schedule the task, because there are a few settings that we need to
    // also specify which cannot be set directly with SCHTASKS
    //
    var child = require('child_process').execFile(process.env['windir'] + '\\System32\\WindowsPowerShell\\v1.0\\powershell.exe', ['powershell', '-noprofile', '-nologo', '-command', '-'], taskoptions);
    child.stderr.on('data', empty_func2);
    child.stdout.on('data', empty_func2);
    child.stdin.write('SCHTASKS /CREATE /F /TN MeshUserTask /SC ONCE /ST 00:00 ');
    if (options.user)
    {
        child.stdin.write('/RU $env:_user ');
    }
    else
    {
        if (require('user-sessions').getProcessOwnerName(process.pid).tsid == 0)
        {
            // LocalSystem
            child.stdin.write('/RU SYSTEM ');
        }
    }
    child.stdin.write('/TR "$env:_target $env:_args"\r\n');
    child.stdin.write('$ts = New-Object -ComObject Schedule.service\r\n');
    child.stdin.write('$ts.connect()\r\n');
    child.stdin.write('$tsfolder = $ts.getfolder("\\")\r\n');
    child.stdin.write('$task = $tsfolder.GetTask("MeshUserTask")\r\n');
    child.stdin.write('$taskdef = $task.Definition\r\n');                               
    child.stdin.write('$taskdef.Settings.StopIfGoingOnBatteries = $false\r\n');         // This needs to be set, so that the task will be scheduled regardless of AC power state
    child.stdin.write('$taskdef.Settings.DisallowStartIfOnBatteries = $false\r\n');     // This needs to be set, so that the task will be scheduled regardless of AC power state
    child.stdin.write('$taskdef.Actions.Item(1).Path = $env:_target\r\n');
    child.stdin.write('$taskdef.Actions.Item(1).Arguments = $env:_args\r\n');
    child.stdin.write('$tsfolder.RegisterTaskDefinition($task.Name, $taskdef, 4, $null, $null, $null)\r\n');

    child.stdin.write('SCHTASKS /RUN /TN MeshUserTask\r\n');
    child.stdin.write('SCHTASKS /DELETE /F /TN MeshUserTask\r\nexit\r\n');

    child.waitExit();
    return (ret);
}

//
// This function is called by the child process, so that it can act as client to the parent process
// It contains all the logic to establish the two IPC channels
//
function connect(ipc, token)
{
    var frames = require('ipc-frames');
    var ipcPath = '\\\\.\\pipe\\taskRedirection-' + ipc;
    global.ipc2Client = require('net').createConnection({ path: ipcPath + 'C' }, function ()
    {
        //
        // This is the secondary channel, that is used as a control channel after the child operation is launched
        // It stays framed for its whole life.
        //
        this._frames = frames.create(function (cmd)
        {
            switch (cmd.command)
            {
                case 'invoke':
                    global._proxyStream[cmd.value.method].apply(global._proxyStream, cmd.value.args);
                    break;
            }
        }, frame_error_exit);
        this.on('data', framed_data);
        this.write(frames.authFrame(token, 'control'));    // Listeners are installed, so authenticate
    });
    global.ipcClient = require('net').createConnection({ path: ipcPath }, function ()
    {
        //
        // This is the primary IPC channel. It is used to establish/initialize what will run in the child process
        // It will ultimately result in a stream object being piped to whatever function is launched
        //
        var sock = this;
        this.on('close', function () { process.exit(); });
        this._frames = frames.create(function (cmd)
        {
            switch (cmd.command)
            {
                case 'addModule':
                    addModule(cmd.value.name, cmd.value.js);        // Adds a JS module to the module loader
                    break;
                case 'launch':                                      // Launches the specified module/function
                    var obj = require(cmd.value.module);
                    global._proxyStream = obj[cmd.value.method].apply(obj, cmd.value.args);

                    // From here on, this channel is a raw stream. Stop parsing frames, and keep any bytes that
                    // arrived in the same data event as the launch command, so they are delivered exactly once.
                    var tail = sock._frames.detach();
                    sock.removeListener('data', framed_data);
                    if (cmd.value.split)
                    {
                        global._proxyStream.out.pipe(sock, { end: false });
                        sock.pipe(global._proxyStream.in, { end: false });
                        global._proxyStream.out.on('end', function () { process.exit(); });
                        if (tail.length > 0) { global._proxyStream.in.write(tail); }
                    }
                    else
                    {
                        global._proxyStream.pipe(sock, { end: false });
                        sock.pipe(global._proxyStream, { end: false });
                        global._proxyStream.on('end', function () { process.exit(); });
                        if (tail.length > 0) { global._proxyStream.write(tail); }
                    }
                    sock.on('end', function () { process.exit(); });
                    break;
            }
        }, frame_error_exit);
        this.on('data', framed_data);
        this.write(frames.authFrame(token, 'primary'));    // Listeners are installed, so authenticate
    });
    global.ipcClient.on('error', function () { process.exit(); });
    global.ipc2Client.on('error', function () { process.exit(); });
}

module.exports = { dispatch: dispatch, connect: connect };

