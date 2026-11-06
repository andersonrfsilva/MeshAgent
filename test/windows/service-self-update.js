'use strict';

var fs = require('fs');
var config = JSON.parse(fs.readFileSync('C:/build/ma-031-case.json').toString().replace(/^\uFEFF/, ''));
function assert(value, message) { if (!value) { throw new Error(message); } }
function done(error)
{
    console.log(error ? 'FAIL: ' + error : 'PASS: ' + config.action);
    process._exit(error ? 1 : 0);
}
function failures()
{
    var source = fs.readFileSync('C:/build/ma-031/modules/windows-service-update.js').toString();
    ['stage', 'backup', 'rename', 'start', 'timeout', 'stop', 'cleanup'].forEach(function (failure)
    {
        var target = 'C:\\fixture\\agent.exe', candidate = 'C:\\fixture\\agent.update.exe';
        var transaction = { name: 'fixture', candidate: candidate, target: target, stage: target + '.update-stage',
            backup: target + '.update-backup', lock: target + '.update-lock', log: target + '.update.log',
            worker: target + '.update-worker.exe' };
        var files = {}, logs = [], timers = [], handles = [], now = 0, exitCode, starts = 0, stops = 0, spawns = 0, serviceCloses = 0;
        files[target] = 'old'; files[candidate] = 'new';
        files[transaction.lock + '\\go'] = '1';
        function variable(value)
        {
            return { value: value, _size: typeof value == 'number' ? value : 16,
                toBuffer: function () { return Buffer.alloc(104); } };
        }
        var kernel = {
            CreateMethod: function () {}, GetLastError: function () { return { Val: 5 }; },
            OpenProcess: function () { var handle = { Val: handles.length + 1, closed: 0 }; handles.push(handle); return handle; },
            CloseHandle: function (handle) { ++handle.closed; return { Val: 1 }; },
            WaitForSingleObject: function () { return { Val: 0 }; },
            CopyFileW: function (from, to)
            {
                if ((failure == 'stage' && to.value == transaction.stage) || (failure == 'backup' && to.value == transaction.backup)) { return { Val: 0 }; }
                files[to.value] = files[from.value]; return { Val: 1 };
            },
            CreateProcessW: function () { ++spawns; return { Val: 0 }; },
            RemoveDirectoryW: function () { return { Val: 1 }; }
        };
        var instance = {
            status: { state: 'RUNNING', pid: 10 },
            close: function () { ++serviceCloses; },
            stop: function ()
            {
                ++stops;
                var self = this;
                return { then: function (resolve, reject)
                {
                    if (failure == 'stop') { reject('injected stop'); }
                    else { self.status = { state: 'STOPPED', pid: 0 }; resolve(); }
                } };
            },
            start: function ()
            {
                ++starts;
                if (failure == 'start' && starts == 1) { throw new Error('injected start'); }
                this.status = { state: failure == 'timeout' && starts == 1 ? 'START_PENDING' : 'RUNNING', pid: 20 + starts };
            }
        };
        var mockFs = {
            readFileSync: function (path) { assert(files[path] != null, 'mock read ' + path); return Buffer.from(files[path]); },
            writeFileSync: function (path, message) { if (path == transaction.log) { logs.push(message); } else { files[path] = message; } },
            renameSync: function (from, to)
            {
                if (failure == 'rename' && from == transaction.stage) { throw new Error('injected rename'); }
                files[to] = files[from]; delete files[from];
            },
            existsSync: function (path) { return files[path] != null; },
            unlinkSync: function () { throw new Error('Failure must not delete candidate'); }
        };
        function mockRequire(name)
        {
            if (name == 'fs') { return mockFs; }
            if (name == '_GenericMarshal') { return { PointerSize: 8, CreateVariable: variable, CreateNativeProxy: function () { return kernel; } }; }
            if (name == 'service-manager') { return { manager: { getService: function () { return instance; } } }; }
            if (name == 'win-registry') { return { HKEY: { LocalMachine: 0 }, QueryKey: function () { return '"' + target + '"'; } }; }
            throw new Error('Unexpected dependency: ' + name);
        }
        function Clock() { this.toISOString = function () { return 'test'; }; }
        Clock.now = function () { return now; };
        var exported = { exports: {} };
        new Function('require', 'module', 'process', 'setTimeout', 'Date', source)(mockRequire, exported,
            { pid: 99, _exit: function (code) { exitCode = code; } },
            function (callback, delay) { timers.push({ callback: callback, delay: delay }); return timers.length; }, Clock);
        exported.exports.worker(transaction);
        var iterations = 0;
        while (timers.length)
        {
            assert(++iterations < 400, 'bounded timers');
            var timer = timers.shift(); now += timer.delay; timer.callback();
        }
        assert(exitCode == 1, failure + ': failure exit');
        assert(files[candidate] == 'new', failure + ': candidate retained');
        assert(files[target] == (failure == 'cleanup' ? 'new' : 'old'), failure + ': target preserved or restored');
        assert(spawns == 0, failure + ': candidate never executed as helper');
        assert(serviceCloses == 1, failure + ': service closed once');
        handles.forEach(function (handle) { assert(handle.closed == 1, failure + ': process handle closed once'); });
        assert(logs.join('').indexOf('FAILED:') >= 0, failure + ': diagnostic failure');
        if (failure == 'stage' || failure == 'backup') { assert(stops == 0, failure + ': no stop before preflight'); }
        if (failure == 'timeout') { assert(now >= 15000 && now <= 30000, 'bounded start timeout'); }
        console.log('PASS: injected ' + failure + '; bounded timers; exactly-once handles; candidate retained');
    });
}
function unit()
{
    var updater = require('windows-service-update');
    var GM = require('_GenericMarshal');
    var shell = GM.CreateNativeProxy('shell32.dll'); shell.CreateMethod('CommandLineToArgvW');
    var kernel = GM.CreateNativeProxy('kernel32.dll'); kernel.CreateMethod('LocalFree');
    var args = ['program.exe', '', 'a b', '&', '%', '!', '\u00e7\u4e2d', 'a"b', 'a b\\', '\\"'];
    var count = GM.CreateVariable(4);
    var argv = shell.CommandLineToArgvW(GM.CreateVariable(args.map(updater.quote).join(' '), { wide: true }), count);
    assert(argv.Val != 0, 'CommandLineToArgvW');
    try
    {
        assert(count.toBuffer().readUInt32LE(0) == args.length, 'argv count');
        for (var i = 0; i < args.length; ++i)
        {
            assert(argv.Deref(i * GM.PointerSize, GM.PointerSize).Deref().Wide2UTF8 == args[i], 'argv round trip ' + i);
        }
    }
    finally { kernel.LocalFree(argv); }
    var rejected = false;
    try { updater.quote('a\0b'); } catch (e) { rejected = true; }
    assert(rejected, 'NUL rejected');
    console.log('PASS: argv round trips and NUL rejection');
    failures();
    done();
}
try
{
    var manager = require('service-manager').manager, service;
    switch (config.action)
    {
        case 'Unit': unit(); break;
        case 'Install':
            manager.installService({ name: 'ma-031-MeshTest', displayName: 'ma-031-MeshTest', target: 'MeshService64',
                servicePath: process.execPath, installPath: config.directory, startType: 'DEMAND_START', failureRestart: 0,
                parameters: ['--meshServiceName="ma-031-MeshTest"'] });
            service = manager.getService('ma-031-MeshTest');
            try { service.start(); } finally { service.close(); }
            done(); break;
        case 'Update':
            require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target, done);
            break;
        case 'Reject':
            var rejected = false;
            try { require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target); }
            catch (e) { console.log('EXPECTED: ' + e); rejected = true; }
            assert(rejected, 'launcher must reject'); done(); break;
        case 'Unreadable':
            var unreadable = false;
            try { fs.readFileSync(config.candidate); } catch (e) { unreadable = true; }
            assert(unreadable, 'ACL must deny actual updater token');
            var denied = false;
            try { require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target); }
            catch (e) { denied = true; }
            assert(denied, 'unreadable candidate rejected'); done(); break;
        case 'Killed':
            require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target, function (error)
            { assert(error && String(error).indexOf('worker did not start') >= 0, 'killed worker rejected'); done(); });
            break;
        case 'Uninstall':
            service = manager.getService('ma-031-MeshTest');
            function uninstall(error)
            {
                service.close();
                if (error) { done(error); return; }
                try { manager.uninstallService('ma-031-MeshTest'); done(); } catch (e) { done(e); }
            }
            if (service.status.state == 'STOPPED') { uninstall(); }
            else { service.stop().then(function () { uninstall(); }, uninstall); }
            break;
        default: throw new Error('Unknown test action');
    }
}
catch (error) { done(error); }
