/*
Copyright 2020 Intel Corporation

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
// Returns numBytes of cryptographic randomness as hex. Throws if the native RNG is unavailable; there is no weaker fallback.
//
function newHex(numBytes)
{
    var b = require('EncryptionStream').GenerateRandom(numBytes);
    if (b == null || b.length != numBytes) { throw ('Secure random generator unavailable'); }
    return (b.toString('hex'));
}

function windowsArgument(value)
{
    return ('"' + String(value).replace(/(\\*)"/g, '$1$1\\"').replace(/(\\+)$/g, '$1$1') + '"');
}

function runScheduledTask(args, name)
{
    var child = require('child_process').execFile(process.env['windir'] + '\\system32\\schtasks.exe', ['schtasks'].concat(args));
    child.stderr.on('data', function (c) { });
    child.stdout.on('data', function (c) { });
    child.stdin.end();
    child.on('exit', function (code) { this.exitCode = code; });
    child.waitExit();
    if (child.exitCode !== 0) { throw ('schtasks ' + args[0] + ' failed for ' + name + ': ' + child.exitCode); }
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

//
// The first connection to the pipe is NOT trusted. Every connection is a candidate until its first frame is a
// valid { command: 'auth', token: <token>, channel: 'child' }. Nothing is sent to a candidate before that.
//
function candidateConnection(s)
{
    var srv = this;
    s._authed = false;
    srv._candidates.push(s);
    s.on('error', function () { });
    s.on('close', function () { removeCandidate(srv, s); });
    s._frames = require('ipc-frames').create(function (cmd)
    {
        if (!s._authed)
        {
            if (require('ipc-frames').isAuth(cmd, srv._token, 'child')) { childAuthenticated(srv, s); }
            else { s._frames.detach(); removeCandidate(srv, s); dropSocket(s); }
            return;
        }
        switch (cmd.command)
        {
            case 'message':
                s._parent.parent.emit('message', cmd.value);
                break;
            default:
                break;
        }
    }, function () { removeCandidate(srv, s); dropSocket(s); });
    s.on('data', function (c) { this._frames.push(c); });
}

function childAuthenticated(srv, s)
{
    var i, data, parent = srv.parent;
    s._authed = true;
    for (i = 0; i < srv._candidates.length; ++i) { if (srv._candidates[i] != s) { dropSocket(srv._candidates[i]); } }
    srv._candidates = [];
    srv.close();
    s.descriptorMetadata = 'child-container';
    parent._client = s;
    s._parent = srv;
    for (var m in parent.options.modules)
    {
        data = { command: 'addModule', value: { name: parent.options.modules[m].name, js: parent.options.modules[m].script } };
        parent.send(data);
    }
    data = { command: 'launch', value: { module: parent.options.launch.module, method: parent.options.launch.method, args: parent.options.launch.args } };
    parent.send(data);
    parent.emit('ready');
}

function childContainer()
{
    this._ObjectID = 'child-container';
    this.create = function create(options)
    {
        if (!options || !options.launch || !options.launch.module || !options.launch.method || !options.launch.args) { throw ('Invalid Parameters'); }

        var ret = { options: options };
        require('events').EventEmitter.call(ret, true)
            .createEvent('ready')
            .createEvent('message')
            .createEvent('exit')
            .addMethod('disconnect', function ()
            {
                console.log('Disconnect child =>');
                this._client.end();
            })
            .addMethod('message', function (msg)
            {
                this.send({ command: 'message', value: msg });
            })
            .addMethod('exit', function (code)
            {
                try
                {
                    this.send({ command: 'exit', value: code });
                }
                catch(z)
                {
                    // IPC is not connected, so we need to shutdown the IPC Server, to prevent the child from hanging
                    this._ipc.close();
                }
            })
            .addMethod('send', function child_container_send2(obj)
            {
                if (!this._client) { throw ('Not Connected'); }
                this._client.write(require('ipc-frames').encode(obj));
            });
        Object.defineProperty(ret, "descriptorMetadata", {
            set: function (v)
            {
                if (this._client) { this._client.descriptorMetadata = v; }
                if (this._proc) { this._proc.descriptorMetadata = v; }
            }
        });
        ret._ipc = require('net').createServer(); ret._ipc.parent = ret;       
        ret._ipc.on('close', function () { this.parent.emit('exit'); });

        // Fresh per-creation secrets. There is deliberately no fallback to a weaker random source.
        var token = newHex(16);
        var ipcId = newHex(8);
        ret._ipcPath = '\\\\.\\pipe\\taskRedirection-' + ipcId;
        ret._ipc._token = token;
        ret._ipc._candidates = [];

        // Cross-session launches (explicit user/uid) need the other user's access to the pipe, so only then is it writable by all.
        // Same-owner launches keep the default ACL. The token only defends against accidental or hostile first connectors;
        // it is not a boundary against administrators or anyone who can read the child's command line.
        ret._ipc.listen({ path: ret._ipcPath, writableAll: (options.user != null || options.uid != null) });
        var script = Buffer.from("console.log('CHILD/START');require('child-container').connect(" + JSON.stringify(ipcId) + "," + JSON.stringify(token) + ");").toString('base64');
        ret._ipc.on('connection', candidateConnection);

        if (options._debugIPC)
        {
            console.log('-b64exec ' + script);
            return (ret);
        }

        // Spawn the child
        if(options.user && process.platform == 'win32')
        {
            var taskName = 'MeshUserTask-' + ipcId;
            var nativeCreated = false;
            var nativeStarted = false;
            try
            {
                // First try to use Win-Task
                var u = options.user;
                if (u[0] == '"') { u = u.substring(1, u.length - 1); }
                var tokens = u.split('\\');
                if (tokens.length != 2) { throw ('invalid user format'); }
                var user = tokens[1];
                var domain = tokens[0];

                var task = { name: taskName, user: user, domain: domain, execPath: process.execPath, arguments: ['-b64exec ' + script] };
                require('win-tasks').addTask(task);
                nativeCreated = true;
                require('win-tasks').getTask({ name: taskName }).run();
                nativeStarted = true;
            }
            catch(z)
            {
            }
            if (nativeCreated)
            {
                try { require('win-tasks').deleteTask(taskName); }
                catch (cleanupError) { ret._ipc.close(); throw (cleanupError); }
            }
            if (nativeStarted) { return (ret); }

            // Use Task Scheduler, as failover
            var created = false;
            var taskError = null;
            try
            {
                var createArgs = ['/CREATE', '/TN', taskName, '/SC', 'ONCE', '/ST', '00:00', '/RU', options.user, '/IT', '/TR', windowsArgument(process.execPath) + ' -b64exec ' + windowsArgument(script)];
                if (String(options.user).toUpperCase() != 'SYSTEM') { createArgs.push('/RP', ''); }
                runScheduledTask(createArgs, taskName);
                created = true;
                runScheduledTask(['/RUN', '/TN', taskName], taskName);
            }
            catch (launchError)
            {
                taskError = launchError;
            }
            finally
            {
                if (created)
                {
                    try { runScheduledTask(['/DELETE', '/F', '/TN', taskName], taskName); }
                    catch (cleanupError) { taskError = taskError == null ? cleanupError : String(taskError) + '; ' + String(cleanupError); }
                }
            }
            if (taskError != null) { ret._ipc.close(); throw (taskError); }
        }
        else
        {
            var child_options = {};
            if(options.uid != null)
            {
                var tsid;
                if ((tsid = require('user-sessions').getProcessOwnerName(process.pid).tsid) == 0)
                {
                    // We are running as LocalSystem
                    if (process.platform == 'win32' && options.uid == -1)
                    {
                        child_options.type = require('child_process').SpawnTypes.WINLOGON;
                    }
                    else
                    {
                        child_options.uid = options.uid;
                        child_options.type = require('child_process').SpawnTypes.USER;
                    }
                }
                else
                {
                    // We won't be able to switch session IDs, so check to make sure we are running as this sid
                    if (options.sid != tsid) { throw ('Insufficient permission to run as this user'); }
                }
            }
            console.info1('child-container passed in options: ' + JSON.stringify(options));
            console.info1('child-container options: ' + JSON.stringify(child_options));
            ret._proc = require('child_process').execFile(process.execPath, [process.execPath.split(process.platform == 'win32' ? '\\' : '/').pop(), '-b64exec', script], child_options);
            ret._proc.descriptorMetadata = "child-container";
            ret._proc.parent = ret;
            ret._proc.stdout.on('data', function (c) { console.info2(c.toString()); });
            ret._proc.stderr.on('data', function (c) { });
            ret._proc.on('exit', function (code)
            {
                this.parent.emit('exit', code);
            });
        }
        return (ret);
    }
    this.connect = function (ipcId, token)
    {
        var frames = require('ipc-frames');
        var ipcPath = '\\\\.\\pipe\\taskRedirection-' + ipcId;
        this._ipcClient = require('net').createConnection({ path: ipcPath });
        this._ipcClient._parent = this;
        require('events').EventEmitter.call(this, true)
            .createEvent('message')
            .createEvent('exit')
            .addMethod('message', function (msg)
            {
                this.send({ command: 'message', value: msg });
            })
            .addMethod('send', function child_container_send1(data)
            {
                if (!this._ipcClient) { throw ('Not Connected'); }
                this._ipcClient.write(require('ipc-frames').encode(data));
            });
        Object.defineProperty(this, 'child', { value: true });
        this._ipcClient.on('error', function () { console.log('ERROR/EXITING'); process._exit(); }); // If the child can't connect to the parent, we must exit, because otherwise we will just hang around forever.
        this._ipcClient.on('connect', function ()
        {
            var sock = this;
            this._frames = frames.create(function (cmd)
            {
                switch (cmd.command)
                {
                    case 'addModule':
                        addModule(cmd.value.name, cmd.value.js);
                        break;
                    case 'launch':
                        var obj = require(cmd.value.module);
                        sock._result = obj[cmd.value.method].apply(obj, cmd.value.args);
                        sock.on('end', function () { process.exit(); });
                        break;
                    case 'message':
                        sock._parent.emit('message', cmd.value);
                        break;
                    case '_disconnect':
                        console.log('Disconnecting...');
                        sock.end();
                        break;
                    case 'exit':
                        try
                        {
                            sock._parent.emit('exit');
                        }
                        catch (ee)
                        { }
                        process._exit(0);
                        break;
                }
            }, function () { process._exit(0); }); // Invalid frame from the parent: nothing here can be trusted, so exit
            this.on('close', function () { process._exit(0); });
            this.on('data', function (c) { this._frames.push(c); });

            // Listeners are in place, so authenticate. The parent sends nothing until this frame is accepted.
            this.write(frames.authFrame(token, 'child'));
        });
    };
}


module.exports = new childContainer();