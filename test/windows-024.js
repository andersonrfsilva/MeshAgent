/* Run with MeshService64.exe -exec and load this source from disk. */
var fs = require('fs');
if (process.platform != 'win32')
{
    var check = require('assert');
    var source = fs.readFileSync('modules/win-userconsent.js', 'utf8');
    var start = source.indexOf('function openConsentLink(');
    var end = source.indexOf('function pump_onMessage(', start);
    var calls = [], status = 33;
    var open = new Function('GM', 'shell32', 'ws2_32', source.slice(start, end) + '; return openConsentLink;')(
        { CreateVariable: function (value, options) { return { value: value, wide: options && options.wide }; } },
        { ShellExecuteW: function () { calls.push(Array.prototype.slice.call(arguments)); return { Val: status }; } },
        { InetPtonW: function (family, ip, out) { check.strictEqual(family, 23); check.strictEqual(out.value, 16); return { Val: ip.value === '::1' ? 1 : 0 }; } });
    open('https://example.com/a?x=1&y=2');
    check.deepStrictEqual(calls[0], [0, { value: 'open', wide: true }, { value: 'https://example.com/a?x=1&y=2', wide: true }, 0, 0, 1]);
    ['file:///tmp/a', 'javascript:alert(1)', 'https://', 'https://example.com\n', 'https://example.com:65536', 'https://example.com/%zz', 'https://[invalid]/'].forEach(function (url)
    {
        var count = calls.length;
        check.throws(function () { open(url); });
        check.strictEqual(calls.length, count);
    });
    open('http://[::1]/');
    [0, 2, 31, 32].forEach(function (code) { status = code; check.throws(function () { open('https://example.com/'); }, /ShellExecuteW failed/); });
    check(!/manage-bde|recoveryPassword/.test(fs.readFileSync('modules/identifiers.js', 'utf8')));
    var events = require('events');
    var child, argv, executable;
    function emitter() { return new events.EventEmitter(); }
    function fakePromise(executor) { executor.call(this, function () { }, function () { }); }
    var sandbox = {
        module: { exports: {} }, Buffer: Buffer, console: { info1: function () { } },
        process: { platform: 'win32', env: { windir: 'C:\\Windows' } },
        require: function (name)
        {
            if (name == 'promise') { return fakePromise; }
            if (name == 'events') { return { EventEmitter: function () { this.on = events.EventEmitter.prototype.on; this.emit = events.EventEmitter.prototype.emit; this.createEvent = function () { return this; }; return this; } }; }
            if (name == 'uuid/v4') { return function () { return 'fixture'; }; }
            if (name == 'net') { return { createServer: function () { var server = emitter(); server.listen = function () { }; server.close = function () { server.closed = true; }; return server; } }; }
            if (name == 'child_process')
            {
                return { execFile: function (target, args)
                {
                    executable = target; argv = args; child = emitter(); child.stdout = emitter(); child.stderr = emitter(); child.kill = function () { }; return child;
                } };
            }
            throw new Error('Unexpected module ' + name);
        }
    };
    require('vm').runInNewContext(fs.readFileSync('modules/file-search.js', 'utf8'), sandbox);
    var found = sandbox.module.exports.find("C:\\O'Brien", ["*.txt'; marker; #", '*.pdf']);
    var encoded = Buffer.from(argv[4], 'base64').toString('utf16le');
    check.strictEqual(executable, 'C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe');
    check.deepStrictEqual(Array.prototype.slice.call(argv, 0, 4), ['powershell', '-NoProfile', '-NonInteractive', '-EncodedCommand']);
    check(encoded.indexOf("-LiteralPath 'C:\\O''Brien'") >= 0);
    check(encoded.indexOf("@('*.txt''; marker; #','*.pdf')") >= 0);
    var results = [], connection = emitter();
    connection.end = function () { };
    found.on('result', function (value) { results.push(value); });
    found.server.emit('connection', connection);
    connection.emit('data', Buffer.from('first\r\nlast'));
    connection.emit('end');
    check.deepStrictEqual(results, ['first', 'last']);
    check.strictEqual(found.server.closed, true);
    var failed = sandbox.module.exports.find('C:\\fixture', '*.txt');
    var failure;
    failed._rej = function (error) { failure = error; };
    child.emit('error', 'spawn failed');
    check.strictEqual(failure, 'spawn failed');
    check.strictEqual(failed.server.closed, true);
    var launches = [], writes = [], removed = [], taskExit = 0;
    var dependencies = {
        promise: fakePromise, 'service-manager': function () { },
        fs: { writeFileSync: function (path, data) { writes.push([path, data.toString('utf16le')]); }, existsSync: function () { return true; }, unlinkSync: function (path) { removed.push(path); } },
        os: { tmpdir: function () { return 'C:\\Temp\\'; } },
        EncryptionStream: { GenerateRandom: function (length) { return Buffer.alloc(length, 1); } },
        child_process: { execFile: function (target, args)
        {
            launches.push([target, args, writes.length]);
            return { stdout: { on: function () { } }, stderr: { on: function () { } }, on: function (event, callback) { if (event == 'exit') { this.exit = callback; } }, waitExit: function () { if (this.exit) { this.exit(taskExit); } } };
        } }
    };
    var schedulerSandbox = { module: { exports: {} }, require: function (name) { if (!dependencies[name]) { throw new Error(name); } return dependencies[name]; }, process: { platform: 'win32', env: { windir: 'C:\\Windows' } }, Buffer: Buffer, console: { log: function () { } } };
    require('vm').runInNewContext(fs.readFileSync('modules/task-scheduler.js', 'utf8'), schedulerSandbox);
    var scheduler = schedulerSandbox.module.exports;
    launches.length = 0;
    scheduler.editActionCommand('task & %PATH%', 'C:\\A&B\\app.exe', '<arg> "quoted"', '<Task><Actions><Exec><Command>old</Command><WorkingDirectory>C:\\</WorkingDirectory></Exec></Actions></Task>');
    check.strictEqual(launches.length, 1);
    check.strictEqual(launches[0][0], 'C:\\Windows\\system32\\schtasks.exe');
    check.deepStrictEqual(Array.prototype.slice.call(launches[0][1], 0, 6), ['schtasks', '/CREATE', '/F', '/TN', 'task & %PATH%', '/XML']);
    check.strictEqual(launches[0][2], 1);
    check.strictEqual(removed[0], writes[0][0]);
    check(writes[0][1].indexOf('<Command>C:\\A&amp;B\\app.exe</Command><Arguments>&lt;arg&gt; &quot;quoted&quot;</Arguments><WorkingDirectory>') >= 0);
    scheduler.advancedEditActionCommand("task O'Brien", "C:\\O'Brien\\app.exe", "$(literal) & 'arg'");
    var args = launches[launches.length - 1][1];
    var command = Buffer.from(args[args.indexOf('-EncodedCommand') + 1], 'base64').toString('utf16le');
    check(command.indexOf("'C:\\O''Brien\\app.exe'") >= 0);
    check(command.indexOf("'$(literal) & ''arg'''") >= 0);
    check(command.indexOf("'task O''Brien'") >= 0);
    scheduler.create({ name: 'task & %PATH%', service: 'svc & %PATH%', minute: 1 });
    args = launches[launches.length - 1][1];
    check.strictEqual(args[args.indexOf('/TR') + 1], '"C:\\Windows\\system32\\net.exe" start "svc & %PATH%"');
    taskExit = 1;
    var beforeFailure = launches.length;
    check.throws(function () { scheduler.editActionCommand('existing task', 'new.exe', '', '<Task><Actions><Exec><Command>old.exe</Command></Exec></Actions></Task>'); });
    check.strictEqual(launches.length, beforeFailure + 1);
    check.strictEqual(launches[beforeFailure][1][1], '/CREATE');
    check.strictEqual(removed.length, 2);
    console.log('PASS native boundary fixtures');
    process.exit(0);
}
var root = "C:\\build\\ma-024-search O'Brien";
function assert(value, message) { if (!value) { throw new Error(message); } }
function loadModule(path)
{
    var module = { exports: {} };
    eval(fs.readFileSync(path).toString());
    return module.exports;
}
var search = loadModule('C:/build/ma-024/modules/file-search.js');
var seen = [];
var timer = setTimeout(function () { console.log('FAIL search timeout'); process._exit(1); }, 30000);
var operation = search.find(root, '*.txt');
operation.on('result', function (path) { seen.push(path); });
operation.then(function ()
{
    try
    {
        assert(seen.length === 1 && seen[0].indexOf('needle.txt') >= 0, 'literal root search: ' + JSON.stringify(seen));
        console.log(JSON.stringify(seen));
        var injection = search.find(root, "*.txt'; New-Item C:\\build\\ma-024-marker; #");
        injection.then(function ()
        {
            assert(!fs.existsSync('C:/build/ma-024-marker'), 'search executed criteria');
            clearTimeout(timer);
            console.log('PASS search');
            process._exit(0);
        }, function (error) { console.log('FAIL ' + error); process._exit(1); });
    }
    catch (error) { console.log('FAIL ' + error); process._exit(1); }
}, function (error) { console.log('FAIL ' + error); process._exit(1); });
