'use strict';

var fs = require('fs');

function quote(argument)
{
    if (typeof argument != 'string' || argument.indexOf('\0') >= 0) { throw new Error('Invalid Windows argument'); }
    if (argument.length && !/[\s"]/.test(argument)) { return argument; }
    return '"' + argument.replace(/(\\*)"/g, '$1$1\\"').replace(/(\\+)$/, '$1$1') + '"';
}

function native()
{
    var GM = require('_GenericMarshal');
    var kernel = GM.CreateNativeProxy('kernel32.dll');
    ['CreateProcessW', 'CloseHandle', 'GetLastError', 'OpenProcess', 'WaitForSingleObject',
        'CreateDirectoryW', 'RemoveDirectoryW', 'CopyFileW', 'CreateFileW',
        'SetFileInformationByHandle', 'MoveFileExW', 'TerminateProcess'].forEach(function (name) { kernel.CreateMethod(name); });
    return { GM: GM, kernel: kernel, wide: function (value) { return GM.CreateVariable(value, { wide: true }); } };
}

function paths(name, candidate, target)
{
    [name, candidate, target].forEach(quote);
    function normalize(value)
    {
        if (!/^[a-z]:\\/i.test(value) || /(?:^|\\)\.\.?(?:\\|$)/.test(value) || /\\$/.test(value) || value.indexOf('/') >= 0 || value.substring(2).indexOf(':') >= 0)
        { throw new Error('Expected absolute file path'); }
        return value.toLowerCase();
    }
    var a = normalize(candidate), b = normalize(target);
    if (a == b || a.substring(0, a.lastIndexOf('\\')) != b.substring(0, b.lastIndexOf('\\')))
    { throw new Error('Candidate must be a distinct file beside the service executable'); }
    return { name: name, candidate: candidate, target: target, stage: target + '.update-stage',
        backup: target + '.update-backup', lock: target + '.update-lock', log: target + '.update.log',
        worker: target + '.update-worker.exe' };
}

function log(transaction, message)
{
    fs.writeFileSync(transaction.log, new Date().toISOString() + ' ' + message + '\r\n', { flags: 'ab' });
}

function spawn(api, executable, role, transaction)
{
    var script = 'require("windows-service-update").' + role + '(' + JSON.stringify(transaction) + ');';
    var command = [executable, '-b64exec', Buffer.from(script).toString('base64'), transaction.target].map(quote).join(' ');
    var startup = api.GM.CreateVariable(api.GM.PointerSize == 8 ? 104 : 68);
    startup.toBuffer().writeUInt32LE(startup._size, 0);
    var info = api.GM.CreateVariable(api.GM.PointerSize * 2 + 8);
    if (!api.kernel.CreateProcessW(api.wide(executable), api.wide(command), 0, 0, 0, 0x208, 0, 0, startup, info).Val)
    { throw new Error('CreateProcessW: ' + api.kernel.GetLastError().Val); }
    api.kernel.CloseHandle(info.Deref(0, api.GM.PointerSize).Deref());
    api.kernel.CloseHandle(info.Deref(api.GM.PointerSize, api.GM.PointerSize).Deref());
    return info.toBuffer().readUInt32LE(api.GM.PointerSize * 2);
}

function service(transaction)
{
    var result = require('service-manager').manager.getService(transaction.name);
    try
    {
        var reg = require('win-registry');
        var image = reg.QueryKey(reg.HKEY.LocalMachine, 'SYSTEM\\CurrentControlSet\\Services\\' + transaction.name, 'ImagePath').toString();
        // Reject ambiguous unquoted service paths rather than guessing the executable.
        var match = /^"([^"]+)"(?:\s|$)/.exec(image) || /^(\S+\.exe)(?:\s|$)/i.exec(image);
        if (!match || match[1].toLowerCase() != transaction.target.toLowerCase()) { throw new Error('Service executable mismatch'); }
        return result;
    }
    catch (error) { result.close(); throw error; }
}

function alive(api, pid)
{
    if (!(pid > 0)) { return false; }
    var handle = api.kernel.OpenProcess(0x00100000, 0, pid);
    if (!handle.Val) { return api.kernel.GetLastError().Val != 87; }
    try { return api.kernel.WaitForSingleObject(handle, 0).Val != 0; }
    finally { api.kernel.CloseHandle(handle); }
}

function release(api, transaction)
{
    ['worker.pid', 'go', 'active'].forEach(function (name)
    {
        var path = transaction.lock + '\\' + name;
        if (fs.existsSync(path)) { fs.unlinkSync(path); }
    });
    if (!api.kernel.RemoveDirectoryW(api.wide(transaction.lock)).Val) { throw new Error('Cannot release transaction'); }
}

function reclaim(name, candidate, target)
{
    var transaction = paths(name, candidate, target), api = native(), pid = 0;
    if (fs.existsSync(transaction.lock + '\\worker.pid'))
    { pid = parseInt(fs.readFileSync(transaction.lock + '\\worker.pid').toString(), 10); }
    if (alive(api, pid)) { return; }
    // Backup/stage or active markers are evidence of a real transaction, not a failed launch.
    if (fs.existsSync(transaction.backup) || fs.existsSync(transaction.stage) || fs.existsSync(transaction.lock + '\\active')) { return; }
    if (fs.existsSync(transaction.worker)) { fs.unlinkSync(transaction.worker); }
    if (!fs.existsSync(transaction.lock)) { return; }
    if (fs.existsSync(transaction.candidate)) { fs.unlinkSync(transaction.candidate); }
    release(api, transaction);
    log(transaction, 'reclaimed stale update transaction');
}

function start(name, candidate, target, done)
{
    var transaction = paths(name, candidate, target), api = native(), instance;
    // Complete this read before launch, so inaccessible candidates cannot stop the service.
    var image = fs.readFileSync(candidate);
    if (image.length <= 1048576 || image[0] != 77 || image[1] != 90)
    {
        log(transaction, 'invalid PE candidate: expected MZ header and size > 1 MiB');
        throw new Error('Invalid PE candidate');
    }
    image = null;
    instance = service(transaction);
    try
    {
        if (instance.status.state != 'RUNNING') { throw new Error('Service is not RUNNING'); }
        if (!api.kernel.CreateDirectoryW(api.wide(transaction.lock), 0).Val) { throw new Error('Update transaction already exists'); }
        try
        {
            if (fs.existsSync(transaction.stage) || fs.existsSync(transaction.backup)) { throw new Error('Prior update evidence exists'); }
            if (fs.existsSync(transaction.worker)) { fs.unlinkSync(transaction.worker); }
            if (!api.kernel.CopyFileW(api.wide(process.execPath), api.wide(transaction.worker), 1).Val)
            { throw new Error('worker copy: ' + api.kernel.GetLastError().Val); }
            var pid = spawn(api, transaction.worker, 'worker', transaction);
            log(transaction, 'launch worker PID=' + pid);
            var launched = Date.now();
            function watch()
            {
                if (fs.existsSync(transaction.lock + '\\active')) { if (done) { done(); } return; }
                if (!alive(api, pid) || Date.now() - launched >= 10000)
                {
                    try
                    {
                        if (alive(api, pid))
                        {
                            var stuck = api.kernel.OpenProcess(0x00100001, 0, pid);
                            if (!stuck.Val) { throw new Error('Cannot terminate unresponsive worker'); }
                            try
                            {
                                if (!api.kernel.TerminateProcess(stuck, 1).Val ||
                                    api.kernel.WaitForSingleObject(stuck, 5000).Val != 0)
                                { throw new Error('Cannot terminate unresponsive worker'); }
                            }
                            finally { api.kernel.CloseHandle(stuck); }
                        }
                        reclaim(name, candidate, target);
                        log(transaction, 'worker did not start');
                    }
                    catch (error) { log(transaction, 'worker did not start: ' + error); }
                    if (done) { done(new Error('worker did not start')); }
                    return;
                }
                if (Date.now() - launched >= 1000 && fs.existsSync(transaction.lock + '\\worker.pid') &&
                    parseInt(fs.readFileSync(transaction.lock + '\\worker.pid').toString(), 10) == pid)
                { fs.writeFileSync(transaction.lock + '\\go', '1'); }
                setTimeout(watch, 100);
            }
            setTimeout(watch, 100);
        }
        catch (error)
        {
            if (fs.existsSync(transaction.worker)) { fs.unlinkSync(transaction.worker); }
            release(api, transaction);
            throw error;
        }
    }
    finally { instance.close(); }
}

function waitFor(test, done)
{
    var deadline = Date.now() + 15000, timer = null, finished = false;
    function poll()
    {
        timer = null;
        if (finished) { return; }
        var error = null, ready = false;
        try { ready = test(); } catch (e) { error = e; }
        if (ready || error || Date.now() >= deadline)
        {
            finished = true;
            done(error || (ready ? null : new Error('Timed out waiting for update state')));
        }
        else { timer = setTimeout(poll, 100); }
    }
    poll();
}

function worker(transaction)
{
    var api = native(), instance, processHandle = null, stopped = false, replaced = false, finished = false;
    function finish(error)
    {
        if (finished) { return; }
        finished = true;
        try { log(transaction, error ? 'FAILED: ' + error : 'completion'); } catch (ignored) {}
        if (processHandle) { api.kernel.CloseHandle(processHandle); processHandle = null; }
        if (instance) { instance.close(); instance = null; }
        // Failed transactions retain their lock and evidence for explicit operator recovery.
        process._exit(error ? 1 : 0);
    }
    function running(done)
    {
        waitFor(function () { var status = instance.status; return status.state == 'RUNNING' && status.pid > 0 && status.pid != transaction.oldPid; }, done);
    }
    function rollback(error)
    {
        log(transaction, 'operation failed: ' + error);
        function restore(stopError)
        {
            if (stopError) { finish('rollback stop failed: ' + stopError + '; original: ' + error); return; }
            try
            {
                if (replaced) { fs.renameSync(transaction.backup, transaction.target); log(transaction, 'rollback replacement'); }
                if (stopped && instance.status.state == 'STOPPED') { instance.start(); }
                if (stopped) { running(function (startError) { finish(startError ? 'rollback start failed: ' + startError + '; original: ' + error : error); }); }
                else { finish(error); }
            }
            catch (restoreError) { finish('rollback failed: ' + restoreError + '; original: ' + error); }
        }
        try
        {
            if (replaced && instance.status.state != 'STOPPED')
            {
                var pid = instance.status.pid;
                var handle = api.kernel.OpenProcess(0x00100000, 0, pid);
                if (!handle.Val) { finish('rollback cannot observe process exit: ' + api.kernel.GetLastError().Val); return; }
                instance.stop().then(function ()
                {
                    waitFor(function () { var value = api.kernel.WaitForSingleObject(handle, 0).Val; if (value == 0xFFFFFFFF) { throw new Error('rollback process wait failed'); } return value == 0; }, function (e) { api.kernel.CloseHandle(handle); restore(e); });
                }, function (e) { api.kernel.CloseHandle(handle); restore(e); });
            }
            else { restore(null); }
        }
        catch (e) { finish('rollback failed: ' + e + '; original: ' + error); }
    }
    function run()
    {
    try
    {
        fs.writeFileSync(transaction.lock + '\\active', '1');
        instance = service(transaction);
        var status = instance.status;
        if (status.state != 'RUNNING' || !(status.pid > 0)) { throw new Error('Service is not RUNNING'); }
        transaction.oldPid = status.pid;
        processHandle = api.kernel.OpenProcess(0x00100000, 0, status.pid);
        if (!processHandle.Val) { processHandle = null; throw new Error('Cannot observe service process exit'); }
        if (!api.kernel.CopyFileW(api.wide(transaction.candidate), api.wide(transaction.stage), 1).Val) { throw new Error('stage copy: ' + api.kernel.GetLastError().Val); }
        if (fs.readFileSync(transaction.candidate).toString('hex') != fs.readFileSync(transaction.stage).toString('hex')) { throw new Error('Stage verification failed'); }
        if (!api.kernel.CopyFileW(api.wide(transaction.target), api.wide(transaction.backup), 1).Val) { throw new Error('backup copy: ' + api.kernel.GetLastError().Val); }
        log(transaction, 'preflight');
        stopped = true;
        log(transaction, 'stop');
        instance.stop().then(function ()
        {
            waitFor(function ()
            {
                var value = api.kernel.WaitForSingleObject(processHandle, 0).Val;
                if (value == 0xFFFFFFFF) { throw new Error('Process exit wait failed'); }
                return value == 0;
            }, function (error)
            {
                if (error) { rollback(error); return; }
                try
                {
                    log(transaction, 'exit-observed');
                    fs.renameSync(transaction.stage, transaction.target);
                    replaced = true;
                    log(transaction, 'replacement');
                    instance.start();
                    log(transaction, 'start');
                    running(function (startError)
                    {
                        if (startError) { rollback(startError); return; }
                        try
                        {
                            cleanup(transaction);
                            retire(api, transaction);
                            finish(null);
                        }
                        catch (cleanupError) { finish('success; cleanup launch failed: ' + cleanupError); }
                    });
                }
                catch (e) { rollback(e); }
            });
        }, rollback);
    }
    catch (error) { finish(error); }
    }
    var validated = paths(transaction.name, transaction.candidate, transaction.target);
    if (JSON.stringify(validated) != JSON.stringify(transaction)) { finish('Invalid transaction paths'); return; }
    fs.writeFileSync(transaction.lock + '\\worker.pid', String(process.pid));
    waitFor(function () { return fs.existsSync(transaction.lock + '\\go'); }, function (error)
    {
        if (error) { finish(error); return; }
        run();
    });
}

function retire(api, transaction)
{
    // POSIX disposition can unlink a running image on Windows 10 1709 / Server 2019 and newer.
    var handle = api.kernel.CreateFileW(api.wide(transaction.worker), 0x00010000, 7, 0, 3, 0, 0);
    var removed = false;
    if (handle.Val != -1 && handle.Val != 0xFFFFFFFF)
    {
        try
        {
            var flags = api.GM.CreateVariable(4);
            flags.toBuffer().writeUInt32LE(3, 0);
            removed = !!api.kernel.SetFileInformationByHandle(handle, 21, flags, 4).Val;
            if (!removed)
            {
                var error = api.kernel.GetLastError().Val;
                log(transaction, 'worker POSIX disposition failed: ' + error);
                if (error == 5)
                {
                    // NTFS rejects deletion of the mapped default stream. Move it to an ADS, then unlink the file.
                    var stream = ':retired', offset = api.GM.PointerSize == 8 ? 20 : 12;
                    var rename = api.GM.CreateVariable(offset + stream.length * 2 + 2);
                    rename.toBuffer().writeUInt32LE(stream.length * 2, offset - 4);
                    api.wide(stream).toBuffer().copy(rename.toBuffer(), offset, 0, stream.length * 2);
                    if (api.kernel.SetFileInformationByHandle(handle, 3, rename, rename._size).Val)
                    {
                        api.kernel.CloseHandle(handle);
                        handle = api.kernel.CreateFileW(api.wide(transaction.worker), 0x00010000, 7, 0, 3, 0, 0);
                        if (handle.Val != -1 && handle.Val != 0xFFFFFFFF)
                        {
                            removed = !!api.kernel.SetFileInformationByHandle(handle, 21, flags, 4).Val;
                            if (!removed) { log(transaction, 'worker renamed POSIX disposition failed: ' + api.kernel.GetLastError().Val); }
                        }
                        else { log(transaction, 'worker reopen failed: ' + api.kernel.GetLastError().Val); }
                    }
                    else { log(transaction, 'worker stream rename failed: ' + api.kernel.GetLastError().Val); }
                }
            }
        }
        finally { if (handle.Val != -1 && handle.Val != 0xFFFFFFFF) { api.kernel.CloseHandle(handle); } }
    }
    else { log(transaction, 'worker open failed: ' + api.kernel.GetLastError().Val); }
    if (removed) { log(transaction, 'worker removed'); }
    if (!removed)
    {
        if (!api.kernel.MoveFileExW(api.wide(transaction.worker), 0, 4).Val)
        { throw new Error('Cannot schedule worker removal: ' + api.kernel.GetLastError().Val); }
        log(transaction, 'worker removal deferred until reboot');
    }
}

function cleanup(transaction)
{
    var api = native();
    [transaction.candidate, transaction.backup, transaction.stage].forEach(function (path)
    { if (fs.existsSync(path)) { fs.unlinkSync(path); } });
    release(api, transaction);
    log(transaction, 'cleanup complete');
}

module.exports = { start: start, worker: worker, reclaim: reclaim, quote: quote };
