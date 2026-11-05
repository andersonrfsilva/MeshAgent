/* Windows process-pipe regression fixtures and runner. */
(function ()
{
    var fs = require('fs');
    var childProcess = require('child_process');
    var marshal = require('_GenericMarshal');
    var kernel = marshal.CreateNativeProxy('kernel32.dll');
    var methods = ['Sleep', 'GetStdHandle', 'ReadFile', 'GetCurrentProcess', 'GetProcessHandleCount', 'CreateEventW', 'SetHandleInformation', 'SetEvent', 'WaitForSingleObject', 'CloseHandle'];
    methods.forEach(function (name) { kernel.CreateMethod(name); });
    var size = 1048576;
    var config = global.windows022 || {};
    var children = [];

    function fail(message)
    {
        console.log('FAIL 022: ' + message);
        children.forEach(function (child) { try { child.kill(); } catch (ignore) {} });
        process._exit(1);
    }
    function assert(value, message) { if (!value) { fail(message); } }
    function handles()
    {
        var count = marshal.CreateVariable(4);
        assert(kernel.GetProcessHandleCount(kernel.GetCurrentProcess(), count).Val !== 0, 'GetProcessHandleCount');
        return count.toBuffer().readUInt32LE(0);
    }
    function fixture()
    {
        if (config.fixture === 'reader')
        {
            kernel.Sleep(500);
            var input = kernel.GetStdHandle(-10);
            var buffer = marshal.CreateVariable(8192);
            var count = marshal.CreateVariable(4);
            var total = 0;
            while (total < size)
            {
                assert(kernel.ReadFile(input, buffer, Math.min(8192, size - total), count, 0).Val !== 0, 'fixture ReadFile');
                var length = count.toBuffer().readUInt32LE(0);
                assert(length > 0, 'fixture premature EOF');
                var bytes = buffer.toBuffer();
                for (var i = 0; i < length; ++i) { assert(bytes[i] === ((total + i) % 251), 'fixture byte ' + (total + i)); }
                total += length;
            }
            console.log('RECEIVED ' + total);
        }
        else if (config.fixture === 'argv')
        {
            var start = process.argv.indexOf('--022-args');
            assert(start >= 0, 'argv sentinel');
            console.log('ARGV ' + JSON.stringify(process.argv.slice(start + 1)));
        }
        else if (config.fixture === 'marker')
        {
            fs.writeFileSync(config.marker, 'marker\n', { flags: 'ab' });
        }
        else if (config.fixture === 'inheritance')
        {
            kernel.SetEvent(config.handle);
            console.log('EVENT PROBED');
        }
        else if (config.fixture === 'idle')
        {
            setTimeout(function () { process._exit(0); }, 1000);
            return;
        }
        else { fail('unknown fixture'); }
        process._exit(0);
    }
    if (config.fixture)
    {
        try { fixture(); } catch (error) { fail('fixture ' + config.fixture + ': ' + error); }
        return;
    }
    assert(process.platform === 'win32', 'Windows required');
    var path = config.path || 'C:/build/ma-022/test/windows-022.js';
    var stage = config.stage || 'all';
    var watchdog = setTimeout(function () { fail('30-second watchdog'); }, 30000);
    function spawn(mode, options, extra, values)
    {
        var settings = values || {};
        settings.fixture = mode;
        var code = 'global.windows022=' + JSON.stringify(settings) + ';eval(require("fs").readFileSync(' + JSON.stringify(path) + ').toString());';
        var args = [process.execPath, '-exec', code].concat(extra || []);
        var child = childProcess.execFile(process.execPath, args, options || {});
        children.push(child);
        return child;
    }
    function collect(child, callback)
    {
        var output = '';
        var errors = '';
        child.stdout.on('data', function (data) { output += data.toString(); });
        child.stderr.on('data', function (data) { errors += data.toString(); });
        child.on('exit', function (code) { assert(code === 0, 'child exit ' + code + ': ' + errors + output); callback(output); });
    }
    function pipe(done)
    {
        var ticks = 0;
        var timer = setInterval(function () { ++ticks; }, 10);
        var child = spawn('reader');
        collect(child, function (output)
        {
            clearInterval(timer);
            assert(ticks > 10, 'write blocked timers: ' + ticks);
            assert(output.indexOf('RECEIVED ' + size) >= 0, 'missing ordered receipt: ' + output);
            console.log('PASS pipe ticks=' + ticks + ' bytes=' + size);
            done();
        });
        var data = Buffer.alloc(size);
        for (var i = 0; i < size; ++i) { data[i] = i % 251; }
        child.stdin.write(data);
        data.fill(255);
    }
    function spawning(done)
    {
        var rejected = false;
        try { spawn('idle', { type: 12345 }); } catch (expectedError) { rejected = true; }
        assert(rejected, 'unknown spawn mode accepted');
        rejected = false;
        try { spawn('idle', {}, [new Array(32769).join('x')]); } catch (lengthError) { rejected = true; }
        assert(rejected, 'oversized command line accepted');
        var expected = ['', 'plain', 'two words', 'a"b', 'tail space\\', 'ordinary\\path', 'slashes\\\\"quote'];
        collect(spawn('argv', {}, ['--022-args'].concat(expected)), function (output)
        {
            var line = output.split('ARGV ')[1];
            assert(line && JSON.stringify(JSON.parse(line.trim())) === JSON.stringify(expected), 'argv round trip: ' + output);
            var event = kernel.CreateEventW(0, 1, 0, 0);
            assert(event.Val !== 0, 'CreateEventW');
            assert(kernel.SetHandleInformation(event, 1, 1).Val !== 0, 'SetHandleInformation');
            collect(spawn('inheritance', {}, [], { handle: event.Val }), function (text)
            {
                // Handle numbers can be reused in the child; test the parent's kernel object instead.
                assert(kernel.WaitForSingleObject(event, 0).Val === 258, 'unrelated event inherited');
                kernel.CloseHandle(event);
                assert(text.indexOf('EVENT PROBED') >= 0, 'inheritance fixture');
                var marker = 'C:/build/ma-022/ma-022-marker.txt';
                fs.writeFileSync(marker, '');
                collect(spawn('marker', {}, [], { marker: marker }), function ()
                {
                    spawn('marker', { type: childProcess.SpawnTypes.DETACHED }, [], { marker: marker });
                    setTimeout(function ()
                    {
                        assert(fs.readFileSync(marker).toString() === 'marker\nmarker\n', 'DEFAULT/DETACHED marker count');
                        fs.unlinkSync(marker);
                        var shell = childProcess.execFile(process.env.windir + '\\System32\\cmd.exe', ['cmd /d /c echo \"raw spaced value\"'], { windowsRawCommandLine: true });
                        children.push(shell);
                        collect(shell, function (text)
                        {
                            assert(text.indexOf('raw spaced value') >= 0, 'raw shell command: ' + text);
                            console.log('PASS spawn');
                            done();
                        });
                    }, 1000);
                });
            });
        });
    }
    function lifetime(done)
    {
        var initial = handles();
        var iteration = 0;
        function next()
        {
            if (iteration === 100)
            {
                setTimeout(function ()
                {
                    if (typeof Duktape !== 'undefined') { Duktape.gc(); }
                    var finalCount = handles();
                    assert(finalCount <= initial + 8, 'handle growth: ' + initial + ' to ' + finalCount);
                    console.log('PASS pending-close iterations=100 handles=' + initial + '/' + finalCount);
                    // The optional IPC reproducer also hangs on master; it is not a lifetime gate.
                    saturation(done);
                }, 200);
                return;
            }
            ++iteration;
            var child = spawn('idle');
            var exits = 0;
            child.stdout.on('data', function () {});
            child.stderr.on('data', function () {});
            child.on('exit', function ()
            {
                assert(++exits === 1, 'duplicate exit');
                children.splice(children.indexOf(child), 1);
                setTimeout(next, 0);
            });
            child.stdin.write(Buffer.alloc(size, 65));
            child.kill();
            try { child.kill(); } catch (ignore) {}
        }
        next();
    }
    function saturation(done)
    {
        var directory = 'C:/build/ma-022/ma-022-watch';
        try { fs.mkdirSync(directory); } catch (ignore) {}
        var watchers = [];
        var rejected = 0;
        var completed = 0;
        for (var i = 0; i < 96; ++i)
        {
            (function ()
            {
                var failed = false;
                var notified = false;
                var watcher = fs.watch(directory, function ()
                {
                    assert(!failed, 'event after watcher failure');
                    if (!notified) { notified = true; ++completed; }
                });
                watcher.on('error', function ()
                {
                    assert(!failed, 'duplicate watcher failure');
                    failed = true;
                    ++rejected;
                });
                watchers.push(watcher);
            }());
        }
        setTimeout(function ()
        {
            fs.writeFileSync(directory + '/signal', 'signal');
            setTimeout(function ()
            {
                assert(rejected > 0, 'wait saturation did not reject excess operations');
                assert(completed > 0, 'wait saturation prevented all completions');
                assert(rejected + completed === 96, 'accepted operation stranded: rejected=' + rejected + ' completed=' + completed);
                watchers.forEach(function (watcher) { watcher.close(); watcher.close(); });
                fs.unlinkSync(directory + '/signal');
                fs.rmdirSync(directory);
                console.log('PASS saturation rejected=' + rejected + ' completed=' + completed);
                done();
            }, 500);
        }, 200);
    }
    function ipc(done)
    {
        var net = require('net');
        var name = '\\\\.\\pipe\\ma-022-' + process.pid;
        var server = net.createServer();
        var received = 0;
        var client;
        server.on('error', function (error) { fail('IPC server: ' + error); });
        server.on('connection', function (socket)
        {
            socket.on('error', function (error) { fail('IPC socket: ' + error); });
            socket.on('data', function (data) { socket.write(data); });
            socket.pause();
            setTimeout(function () { socket.resume(); }, 500);
        });
        server.listen({ path: name });
        client = net.createConnection({ path: name }, function ()
        {
            var data = Buffer.alloc(size);
            for (var i = 0; i < size; ++i) { data[i] = i % 251; }
            this.write(data);
        });
        client.on('error', function (error) { fail('IPC client: ' + error); });
        client.on('data', function (data)
        {
            for (var i = 0; i < data.length; ++i) { assert(data[i] === ((received + i) % 251), 'IPC byte ' + (received + i)); }
            received += data.length;
            assert(received <= size, 'duplicate IPC completion');
            if (received === size)
            {
                client.end();
                server.close();
                console.log('PASS IPC bytes=' + received);
                done();
            }
        });
    }
    function failure(done)
    {
        var initial = handles();
        for (var i = 0; i < 100; ++i)
        {
            var rejected = false;
            try { spawn('idle'); } catch (expected) { rejected = true; }
            assert(rejected, 'injected creation failure did not reject spawn');
        }
        assert(handles() <= initial + 2, 'injected creation failure leaked handles');
        console.log('PASS creation-failure iterations=100');
        done();
    }
    function connected(done)
    {
        var server = require('net').createServer();
        var accepted = 0;
        server.maxConnections = 1;
        server.on('error', function (error) { fail('connected-before-listen: ' + error); });
        server.on('connection', function (socket)
        {
            assert(++accepted === 1, 'duplicate connected callback');
            socket.end();
            server.close();
            setTimeout(function ()
            {
                console.log('PASS connected-before-listen');
                done();
            }, 100);
        });
        server.listen({ path: '\\\\.\\pipe\\ma-022-connected-' + process.pid });
    }
    if (stage === 'assert-failure') { assert(false, 'intentional assertion'); }
    var stages = stage === 'all' ? [pipe, spawning, lifetime] : stage === 'pipe' ? [pipe] : stage === 'spawn' ? [spawning] : stage === 'lifetime' ? [lifetime] : stage === 'failure' ? [failure] : stage === 'connected' ? [connected] : stage === 'ipc' ? [ipc] : [];
    assert(stages.length > 0, 'unknown stage ' + stage);
    function next()
    {
        if (!stages.length)
        {
            clearTimeout(watchdog);
            console.log(stage === 'all' ? 'PASS 022' : 'PASS ' + stage);
            process._exit(0);
            return;
        }
        stages.shift()(next);
    }
    next();
}());
