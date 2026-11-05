'use strict';

// The -exec host has no MeshAgent binding; exercise its real KVM child mode.
module.exports.run = function (count)
{
    var marshal = require('_GenericMarshal');
    var kernel = marshal.CreateNativeProxy('kernel32.dll');
    kernel.CreateMethod('GetCurrentProcess');
    kernel.CreateMethod('GetProcessHandleCount');
    kernel.CreateMethod('OpenProcess');
    kernel.CreateMethod('WaitForSingleObject');
    kernel.CreateMethod('CloseHandle');
    var child = null, cycle = -3, samples = [], pictureFrames = 0, frames = 0;
    function fail(message)
    {
        console.log('KVM FAIL: ' + message);
        if (child) { child.kill(); }
        process._exit(1);
    }
    function handles()
    {
        var value = marshal.CreateVariable(4);
        if (!kernel.GetProcessHandleCount(kernel.GetCurrentProcess(), value).Val) { throw new Error('GetProcessHandleCount'); }
        return value.toBuffer().readUInt32LE(0);
    }
    function next()
    {
        var pending = Buffer.alloc(0), stopped = false;
        child = require('child_process').execFile(process.execPath, [process.execPath, '-kvm1']);
        var pid = child.pid;
        function stop() { stopped = true; child.kill(); }
        child.stdout.on('data', function (data)
        {
            pending = Buffer.concat([pending, data]);
            while (pending.length >= 4)
            {
                var type = pending.readUInt16BE(0), length = pending.readUInt16BE(2);
                if (type === 27)
                {
                    if (pending.length < 8) { return; }
                    length = pending.readUInt32BE(4) + 8;
                }
                if (length < 4 || length > 256 * 1024 * 1024) { fail('malformed child frame'); }
                if (pending.length < length) { return; }
                ++frames;
                if (type === 3 || (type === 27 && pending.readUInt16BE(8) === 3))
                {
                    ++pictureFrames;
                }
                pending = pending.slice(length);
            }
        });
        child.stderr.on('data', function () {});
        child.on('exit', function ()
        {
            if (!stopped) { fail('child exited before requested stop'); return; }
            child = null;
            setTimeout(function ()
            {
                var processHandle = kernel.OpenProcess(0x100000, 0, pid);
                if (processHandle.Val)
                {
                    var state = kernel.WaitForSingleObject(processHandle, 0).Val;
                    kernel.CloseHandle(processHandle);
                    if (state !== 0) { fail('surviving child PID ' + pid); return; }
                }
                ++cycle;
                if (typeof Duktape !== 'undefined') { Duktape.gc(); Duktape.gc(); }
                if (cycle === 5 || cycle === 10 || cycle === 20)
                {
                    samples.push(handles());
                    console.log('handles cycle=' + cycle + ' count=' + samples[samples.length - 1]);
                }
                if (cycle === count)
                {
                    if (samples.length !== 3 || samples[0] !== samples[1] || samples[1] !== samples[2]) { fail('handle count increased'); return; }
                    console.log('KVM cycles=' + count + ' PASS frames=' + frames + ' pictures=' + pictureFrames);
                    process._exit(0);
                }
                next();
            }, 150);
        });
        // Refresh, scale to 50%, select all displays, and resume capture.
        child.stdin.write(Buffer.from([0, 6, 0, 4, 0, 5, 0, 8, 1, 50, 2, 0, 0, 12, 0, 6, 255, 255, 0, 8, 0, 5, 0]));
        // Capture may be unavailable on a disconnected desktop; this gate checks process lifetime.
        // Let host RPC/threadpool startup settle during the three warm-up cycles.
        setTimeout(stop, cycle < 0 ? 5000 : 500);
    }
    next();
};
