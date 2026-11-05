/* Windows lifecycle regression tests. Run from the worktree root with the Duktape agent. */
var fs = require('fs');
function assert(value, message) { if (!value) { throw new Error(message); } }
function throwsCode(call, code)
{
    var caught;
    try { call(); } catch (e) { caught = String(e); }
    assert(caught && caught.indexOf(String(code)) >= 0, 'Expected native error ' + code + ', got ' + caught);
}
function Deferred(executor)
{
    var self = this;
    this.then = function (success, failure)
    {
        self.success = success; self.failure = failure;
        if (self.done) { self.deliver(); }
        return { parentPromise: self };
    };
    this.deliver = function ()
    {
        var callback = self.failed ? self.failure : self.success;
        if (callback) { callback.call(self, self.value); }
    };
    executor.call(this, function (value) { self.done = true; self.value = value; self.deliver(); },
        function (error) { self.done = true; self.failed = true; self.value = error; self.deliver(); });
}
function fixture(pointerSize)
{
    var f = { now: 0, timers: [], state: 1, pid: 42, startResult: 1, deleteResult: 1, error: 5,
        stops: 0, starts: 0, deletes: 0, closes: 0, kills: 0, files: [], keys: [], exits: [], commands: [] };
    f.setTimeout = function (callback, delay)
    {
        var timer = { callback: callback, at: f.now + delay, args: Array.prototype.slice.call(arguments, 2) };
        f.timers.push(timer); return timer;
    };
    f.clearTimeout = function (timer) { var index = f.timers.indexOf(timer); assert(index >= 0, 'Cannot cancel an elapsed Duktape timer'); f.timers.splice(index, 1); };
    f.drain = function ()
    {
        var count = 0;
        while (f.timers.length)
        {
            assert(++count < 200, 'Unbounded timer polling');
            f.timers.sort(function (a, b) { return a.at - b.at; });
            var timer = f.timers.shift(); f.now = timer.at;
            timer.callback.apply(null, timer.args);
        }
    };
    function variable(value, buffer)
    {
        var bytes = buffer || Buffer.alloc(typeof value == 'number' ? value : 16);
        return { _size: bytes.length, text: typeof value == 'string' ? value : null, wide: buffer && buffer.wide, Val: 1,
            toBuffer: function () { return bytes; },
            Deref: function (offset, size)
            {
                if (arguments.length == 0) { return { Val: 123 }; }
                var result = variable(0, bytes.slice(offset, offset + size));
                result.IntVal = size >= 4 ? result.toBuffer().readUInt32LE(0) : 0;
                return result;
            } };
    }
    var kernel = { CreateMethod: function () {}, GetLastError: function () { return { Val: f.error }; },
        CloseHandle: function () { ++f.handleCloses; return { Val: 1 }; },
        CreateProcessW: function (exe, command, pa, ta, inherit, flags, env, cwd, startup, info)
        {
            assert(exe.text == (env ? f.process.env.windir + '\\system32\\cmd.exe' : f.process.execPath), 'Explicit helper executable');
            assert(inherit === 0 && flags == (env ? 0x08000600 : 0x208), 'Independent helper without inherited handles');
            if (env) { assert(env.wide === true, 'Unicode environment marshaling'); f.environment = env.text; }
            assert(env ? cwd.text == f.process.env.windir : cwd === 0, 'Deletion helper does not pin the installation directory');
            assert(startup._size == (f.GM.PointerSize == 8 ? 104 : 68), 'STARTUPINFOW ABI');
            assert(startup.toBuffer().readUInt32LE(0) == startup._size, 'STARTUPINFOW cb');
            assert(info._size == f.GM.PointerSize * 2 + 8, 'PROCESS_INFORMATION ABI');
            f.commands.push(command.text);
            return { Val: f.spawnResult };
        } };
    var advapi = { CreateMethod: function () {}, OpenSCManagerA: function () { return { Val: 1 }; },
        OpenServiceW: function () { return { Val: 2 }; },
        QueryServiceStatusEx: function (handle, level, out, size, needed)
        {
            needed.toBuffer().writeUInt32LE(36, 0);
            if (!out) { return { Val: 0 }; }
            if (f.queryFailure) { return { Val: 0 }; }
            if (f.statusHook) { f.statusHook(); }
            out.toBuffer().writeUInt32LE(f.state, 4);
            out.toBuffer().writeUInt32LE(5000, 24);
            out.toBuffer().writeUInt32LE(f.pid, 28);
            return { Val: 1 };
        },
        QueryServiceConfigA: function () { return { Val: 0 }; },
        QueryServiceConfig2A: function () { return { Val: 0 }; },
        StartServiceA: function () { ++f.starts; if (f.startResult) { f.state = 2; } return { Val: f.startResult }; },
        ControlService: function () { ++f.stops; return { Val: f.controlResult }; },
        DeleteService: function () { ++f.deletes; return { Val: f.deleteResult }; },
        CloseServiceHandle: function () { ++f.closes; return { Val: 1 }; } };
    f.handleCloses = 0; f.spawnResult = 1; f.controlResult = 1;
    f.GM = { PointerSize: pointerSize || 8, CreateVariable: variable,
        CreatePointer: function () { return variable(f.GM.PointerSize); },
        CreateNativeProxy: function (name) { return name == 'Kernel32.dll' ? kernel : advapi; } };
    f.process = { platform: 'win32', pid: 42, execPath: 'C:\\test dir\\agent.exe', env: { windir: 'C:\\Windows' },
        stdout: { write: function () {} }, kill: function () { ++f.kills; if (f.killStops) { f.state = 1; } },
        _exit: function (code) { f.exits.push(code); } };
    f.require = function (name)
    {
        if (name == 'promise') { return Deferred; }
        if (name == '_GenericMarshal') { return f.GM; }
        if (name == 'events') { return { EventEmitter: function () { this.on = function () {}; } }; }
        if (name == 'service-manager') { return { manager: f.manager }; }
        if (name == 'fs') { return { unlinkSync: function (path) { assert(f.deletes > 0 && f.closes == 2, 'SCM deletion and handle closure precede file removal'); if (f.unlinkFailure) { throw 'locked'; } f.files.push(path); } }; }
        if (name == 'win-registry') { return { HKEY: { LocalMachine: 1 }, QueryKey: function () { return '"C:\\owned & %test%\\agent.exe"'; },
            DeleteKey: function (root, key) { assert(f.deletes > 0 && f.closes == 2, 'SCM deletion and handle closure precede registration removal'); f.keys.push(key); } }; }
        throw new Error('Unexpected dependency: ' + name);
    };
    f.evaluate = function (source, suffix)
    {
        return new Function('require', 'module', 'process', 'setTimeout', 'clearTimeout', 'Date', 'console',
            source + '\n' + (suffix || 'return module.exports;'))(f.require, { exports: {} }, f.process,
            f.setTimeout, f.clearTimeout, { now: function () { return f.now; } }, { log: function () {} });
    };
    f.manager = f.evaluate(fs.readFileSync('modules/service-manager.js').toString()).manager;
    f.manager.isAdmin = function () { return true; };
    f.service = f.manager.getService('Mesh Test');
    f.observe = function (promise)
    {
        var result = { count: 0 };
        promise.then(function (value) { ++result.count; result.value = value; }, function (error) { ++result.count; result.error = String(error); });
        return result;
    };
    f.helper = function ()
    {
        assert(f.commands.length == 1, 'Exactly one detached helper');
        var command = f.commands[0];
        assert(command.indexOf('"' + f.process.execPath + '" -b64exec ') === 0, 'Encoded helper command');
        return Buffer.from(command.substring(command.indexOf(' -b64exec ') + 10), 'base64').toString();
    };
    return f;
}
exports.nativeResults = function ()
{
    var f = fixture();
    f.startResult = 0; f.error = 1058;
    throwsCode(function () { f.service.start(); }, 1058);
    assert(f.starts == 1 && f.state == 1, 'Failed start preserves STOPPED');
    f.startResult = 7; f.service.start(); assert(f.starts == 2, 'Native nonzero BOOL succeeds');
    f.state = 1; f.deleteResult = 0; f.error = 5;
    throwsCode(function () { f.manager.uninstallService('Mesh Test'); }, 5);
    assert(f.files.length == 0 && f.keys.length == 0 && f.closes == 0, 'Delete failure preserves resources');
    f.deleteResult = 9; f.manager.uninstallService('Mesh Test');
    assert(f.files.length == 1 && f.keys.length == 1 && f.closes == 2, 'Successful deletion closes handles before cleanup');
    console.log('nativeResults PASS');
};
exports.stopPolling = function ()
{
    function poll(setup)
    {
        var f = fixture(); f.state = 4; setup(f);
        var result = f.observe(f.service.stop()); f.drain();
        assert(result.count == 1 && f.timers.length == 0, 'Exactly one settlement, no timers');
        return { f: f, result: result };
    }
    var test = poll(function (f) { f.statusHook = function () { if (f.now >= 500) { f.state = 3; } if (f.now >= 2500) { f.state = 1; } }; });
    assert(!test.result.error && test.f.stops == 1 && test.f.kills == 0, 'Delayed STOP_PENDING');
    test = poll(function () {}); assert(test.result.error.indexOf('RUNNING') >= 0 && test.f.now == 10000, 'Permanent RUNNING deadline');
    test = poll(function (f) { f.statusHook = function () { if (f.now) { f.state = 2; } }; });
    assert(test.result.error.indexOf('START_PENDING') >= 0, 'START_PENDING deadline');
    test = poll(function (f) { f.pid = 0; }); assert(test.result.error, 'pid=0 rejects');
    test = poll(function (f) { f.setTimeout(function () { f.queryFailure = true; }, 100); });
    assert(test.result.error.indexOf('UNKNOWN') >= 0 && test.result.error.indexOf('5') >= 0, 'Status query failure preserves native error');
    test = poll(function (f) { f.statusHook = function () { if (f.now) { throw 'status read failed'; } }; });
    assert(test.result.error == 'status read failed', 'Thrown status query failure settles');
    test = poll(function (f) { f.killStops = true; f.statusHook = function () { if (f.now && !f.kills) { f.state = 3; } }; });
    assert(test.result.value == 'STOPPED/KILLED' && test.f.kills == 1 && test.f.now > 10000, 'Kill requires observed STOPPED');
    test = poll(function (f) { f.statusHook = function () { if (f.now) { f.state = 3; } }; });
    assert(test.result.error && test.f.kills == 1 && test.f.now == 12000, 'Unconfirmed kill rejects');
    test = poll(function (f) { f.state = 3; f.killStops = true; });
    assert(test.result.value == 'STOPPED/KILLED' && test.f.kills == 1 && test.f.now == 250, 'Existing STOP_PENDING kill policy confirms termination');
    test = poll(function (f) { f.controlResult = 0; f.error = 5; });
    assert(test.result.error.indexOf('5') >= 0, 'Native stop failure rejects');
    console.log('stopPolling PASS');
};
exports.restart = function ()
{
    var names = ['Mesh Test', 'Mesh & whoami | %PATH% ^ (test)', 'Mesh ";throw new Error(1);//'];
    for (var n = 0; n < names.length; ++n)
    {
        var f = fixture(n % 2 ? 4 : 8); f.state = 4;
        f.service = f.manager.getService(names[n]); f.service.restart();
        assert(f.handleCloses == 2 && f.stops == 0, 'Parent closes native handles, helper owns stop');
        var getService = f.manager.getService;
        f.manager.getService = function (name) { assert(name == names[n], 'Service name is literal data'); return getService.call(this, name); };
        f.statusHook = function () { if (f.stops && !f.starts && f.now >= 500) { f.state = 1; } if (f.starts && f.now >= 1000) { f.state = 4; } };
        f.evaluate(f.helper()); f.drain();
        assert(f.stops == 1 && f.starts == 1 && f.exits.length == 1 && f.exits[0] == 0, 'One stop, one start, RUNNING confirmed');
    }
    var failed = fixture(); failed.state = 4; failed.spawnResult = 0; failed.error = 87;
    throwsCode(function () { failed.service.restart(); }, 87);
    assert(failed.stops == 0 && failed.handleCloses == 0, 'Spawn failure does not stop service');
    var timeout = fixture(); timeout.state = 4; timeout.service.restart(); timeout.evaluate(timeout.helper()); timeout.drain();
    assert(timeout.exits[0] == 1 && timeout.starts == 0, 'Stop timeout forbids start');
    var startTimeout = fixture(); startTimeout.state = 4; startTimeout.service.restart();
    startTimeout.statusHook = function () { if (startTimeout.stops && !startTimeout.starts && startTimeout.now) { startTimeout.state = 1; } };
    startTimeout.evaluate(startTimeout.helper()); startTimeout.drain();
    assert(startTimeout.exits[0] == 1 && startTimeout.starts == 1 && startTimeout.now <= 30000, 'RUNNING wait is finite');
    var external = fixture(); external.state = 4; external.pid = 43;
    external.statusHook = function () { if (external.stops && !external.starts && external.now) { external.state = 1; } };
    var result = external.observe(external.service.restart()); external.drain();
    assert(result.count == 1 && !result.error && external.starts == 1 && external.commands.length == 0, 'Nonself promise behavior');
    console.log('restart PASS');
};
exports.uninstallFailure = function ()
{
    var f = fixture(); f.deleteResult = 0;
    f.manager.getService = function () { return f.service; };
    var handle = f.service._service;
    throwsCode(function () { f.manager.uninstallService('Mesh Test'); }, 5);
    assert(f.service._service === handle && f.files.length == 0 && f.keys.length == 0 && f.closes == 0, 'SCM failure preserves service, binary, registration');
    f.state = 4;
    throwsCode(function () { f.manager.uninstallService('Mesh Test'); }, 'STOPPED');
    assert(f.deletes == 1 && f.files.length == 0, 'Running service cannot be removed');
    f.state = 1; f.deleteResult = 1;
    f.manager.uninstallService('Mesh Test', { skipDeleteBinary: true });
    assert(f.files.length == 0 && f.keys.length == 1 && f.service._service === null, 'skipDeleteBinary preserved');
    f = fixture(); f.unlinkFailure = true;
    f.manager.uninstallService('Mesh Test');
    assert(f.closes == 2 && f.keys.length == 1, 'Accepted deletion precedes deferred file cleanup');
    assert(f.commands.length == 1 && f.handleCloses == 2, 'One detached cleanup helper, native handles closed');
    assert(f.environment == 'MESH_SERVICE_DELETE=C:\\owned & %test%\\agent.exe\0SystemRoot=C:\\Windows\0\0', 'Exact target in double-NUL Unicode environment');
    assert(f.commands[0].indexOf('C:\\owned') < 0 && f.commands[0].indexOf('!MESH_SERVICE_DELETE!') >= 0, 'Path never interpolated into shell syntax');
    assert(f.commands[0].indexOf('(1,1,30)') >= 0, 'Bounded deferred deletion');
    console.log('uninstallFailure PASS');
};
exports.installerFailure = function ()
{
    for (var fail = 0; fail < 2; ++fail)
    {
        var f = fixture(), pending, captured;
        var service = { appLocation: function () { return 'C:\\owned\\agent.exe'; }, isRunning: function () { return true; },
            close: function () {}, stop: function () { pending = new Deferred(function (resolve, reject) { this.resolve = resolve; this.reject = reject; }); return pending; } };
        f.manager.getService = function () { return service; };
        var uninstall = f.evaluate(fs.readFileSync('modules/agent-installer.js').toString(),
            'uninstallService2 = function(params, msh) { return module.capture(params, msh); }; return function(params, capture) { module.capture=capture; uninstallService(params); };');
        var params = ['--meshServiceName=Mesh Test'];
        uninstall(params, function (actualParams, path) { captured = { params: actualParams, path: path }; });
        if (fail) { pending.reject('stop denied'); } else { pending.resolve(); }
        assert(captured && captured.params === params && captured.path == 'C:\\owned\\agent.msh', 'Both callbacks preserve params and captured msh');
    }
    console.log('installerFailure PASS');
};
exports.run = function (name)
{
    try
    {
        if (name == 'all')
        {
            exports.nativeResults(); exports.stopPolling(); exports.installerFailure(); exports.restart(); exports.uninstallFailure();
        }
        else
        {
            assert(name != 'run' && typeof exports[name] == 'function', 'Unknown lifecycle test: ' + name);
            exports[name]();
        }
        process._exit(0);
    }
    catch (e) { console.log(String(e.stack || e)); process._exit(1); }
};
