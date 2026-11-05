/*
Functional regression checks for Duktape native bindings (buffer spans, fs, dgram, timers, stream unpipe).
ES5 only. Must run inside the MeshAgent Duktape runtime, for example:
    ./meshconsole -exec "$(cat test/duktape-binding-spans.js)"
Node cannot run this: Buffer, timer and fs behavior differ. `node -c` only checks syntax.
Prints one final "PASS" after all asynchronous checks and cleanup finish, otherwise "FAIL: ..." and exit code 1.
*/
var fs = require('fs');
var failures = [];

function check(cond, msg) { if (!cond) { failures.push(msg); console.log('  FAIL: ' + msg); } }
function expectThrow(fn, msg)
{
    var threw = false;
    try { fn(); } catch (e) { threw = true; }
    check(threw, 'expected throw: ' + msg);
}
function expectNoThrow(fn, msg)
{
    try { fn(); } catch (e) { check(false, 'unexpected throw (' + e + '): ' + msg); }
}
function finish()
{
    if (failures.length == 0) { console.log('PASS'); process.exit(0); }
    console.log('FAIL: ' + failures.length + ' check(s) failed');
    process.exit(1);
}
function guardTimer(ms)
{
    setTimeout(function () { check(false, 'watchdog: asynchronous checks did not complete'); finish(); }, ms);
}
function bytes(b) { var a = []; for (var i = 0; i < b.length; ++i) { a.push(b[i]); } return (a.join(',')); }

// ---- Step 1: randomFill and byte order --------------------------------------------------------
function testBuffer()
{
    var b, i, same;

    // Fill only the requested range
    b = Buffer.alloc(8); for (i = 0; i < 8; ++i) { b[i] = 0xAA; }
    b.randomFill(2, 3);
    check(b[0] == 0xAA && b[1] == 0xAA && b[5] == 0xAA && b[6] == 0xAA && b[7] == 0xAA, 'randomFill(2,3) touched bytes outside range');

    // Omitted length means remainder, offset == size is a valid empty fill
    b = Buffer.alloc(8); for (i = 0; i < 8; ++i) { b[i] = 0xAA; }
    b.randomFill(5);
    check(b[0] == 0xAA && b[4] == 0xAA, 'randomFill(5) touched bytes before start');
    expectNoThrow(function () { b.randomFill(8); }, 'randomFill(size)');
    expectNoThrow(function () { b.randomFill(8, 0); }, 'randomFill(size, 0)');
    expectNoThrow(function () { b.randomFill(0, 8); }, 'randomFill(0, size) exact fit');
    expectNoThrow(function () { b.randomFill(); }, 'randomFill()');

    expectThrow(function () { b.randomFill(-1); }, 'randomFill negative start');
    expectThrow(function () { b.randomFill(9); }, 'randomFill start beyond size');
    expectThrow(function () { b.randomFill(0, -1); }, 'randomFill negative length');
    expectThrow(function () { b.randomFill(0, 9); }, 'randomFill length beyond size');
    expectThrow(function () { b.randomFill(4, 5); }, 'randomFill length beyond remaining');
    expectThrow(function () { b.randomFill(2147483647, 2147483647); }, 'randomFill huge');
    expectThrow(function () { b.randomFill(-2147483647, 4); }, 'randomFill huge negative start');

    // Byte order
    b = Buffer.alloc(12);
    htonl(b, 0, 0x01020304);
    check(bytes(b.slice(0, 4)) == '1,2,3,4', 'htonl offset 0');
    check(ntohl(b, 0) == 0x01020304, 'ntohl offset 0');
    htonl(b, 8, 0x0A0B0C0D);
    check(ntohl(b, 8) == 0x0A0B0C0D, 'htonl/ntohl exact fit at end');
    htons(b, 4, 0x0506);
    check(bytes(b.slice(4, 6)) == '5,6', 'htons offset 4');
    check(ntohs(b, 4) == 0x0506, 'ntohs offset 4');
    htons(b, 10, 0x0708);
    check(ntohs(b, 10) == 0x0708, 'htons/ntohs exact fit at end');

    expectThrow(function () { ntohl(b, 9); }, 'ntohl past end');
    expectThrow(function () { ntohl(b, -1); }, 'ntohl negative');
    expectThrow(function () { ntohl(b, 2147483647); }, 'ntohl huge');
    expectThrow(function () { ntohl(b, -2147483647); }, 'ntohl huge negative');
    expectThrow(function () { ntohs(b, 11); }, 'ntohs past end');
    expectThrow(function () { ntohs(b, -1); }, 'ntohs negative');
    expectThrow(function () { ntohs(b, 2147483647); }, 'ntohs huge');
    expectThrow(function () { htonl(b, 9, 1); }, 'htonl past end');
    expectThrow(function () { htonl(b, -1, 1); }, 'htonl negative');
    expectThrow(function () { htonl(b, 2147483647, 1); }, 'htonl huge');
    expectThrow(function () { htons(b, 11, 1); }, 'htons past end');
    expectThrow(function () { htons(b, -1, 1); }, 'htons negative');
    expectThrow(function () { htons(b, 2147483647, 1); }, 'htons huge');
}

// ---- Step 2: filesystem ------------------------------------------------------------------------
var tmpPath = null;
function tmpName() { return (require('os').tmpdir ? require('os').tmpdir() : '/tmp') + '/duk-span-' + process.pid + '-' + Date.now() + '.tmp'; }
function readFile(p) { var fd = fs.openSync(p, 'r'); var b = Buffer.alloc(64); var n = fs.readSync(fd, b, { offset: 0, length: 64 }); fs.closeSync(fd); return (b.slice(0, n).toString()); }
function writeFile(p, s) { var fd = fs.openSync(p, 'w'); fs.writeSync(fd, Buffer.from(s)); fs.closeSync(fd); }

function testFsSync()
{
    var fd, b, i, n;
    tmpPath = tmpName();
    writeFile(tmpPath, '0123456789');

    try
    {
        // reads
        fd = fs.openSync(tmpPath, 'r');
        b = Buffer.alloc(8); for (i = 0; i < 8; ++i) { b[i] = 0x55; }
        n = fs.readSync(fd, b, { offset: 2, length: 4, position: 3 });
        check(n == 4 && b.slice(2, 6).toString() == '3456' && b[0] == 0x55 && b[1] == 0x55 && b[6] == 0x55 && b[7] == 0x55, 'readSync nonzero offset');
        n = fs.readSync(fd, b, { offset: 0, length: 8, position: 0 });
        check(n == 8 && b.toString() == '01234567', 'readSync exact fit');
        n = fs.readSync(fd, b, { offset: 8, length: 0, position: 0 });
        check(n == 0, 'readSync zero length at end');

        for (i = 0; i < 8; ++i) { b[i] = 0x55; }
        expectThrow(function () { fs.readSync(fd, b, { offset: -1, length: 2, position: 0 }); }, 'readSync negative offset');
        expectThrow(function () { fs.readSync(fd, b, { offset: 0, length: -1, position: 0 }); }, 'readSync negative length');
        expectThrow(function () { fs.readSync(fd, b, { offset: 8, length: 1, position: 0 }); }, 'readSync offset==size positive length');
        expectThrow(function () { fs.readSync(fd, b, { offset: 9, length: 0, position: 0 }); }, 'readSync offset beyond size');
        expectThrow(function () { fs.readSync(fd, b, { offset: 4, length: 5, position: 0 }); }, 'readSync crossing span');
        expectThrow(function () { fs.readSync(fd, b, { offset: 2147483647, length: 2147483647, position: 0 }); }, 'readSync huge');
        check(bytes(b) == '85,85,85,85,85,85,85,85', 'rejected readSync changed guard bytes');
        fs.closeSync(fd);

        // writes
        writeFile(tmpPath, 'abcdefgh');
        fd = fs.openSync(tmpPath, 'r+');
        b = Buffer.from('XYZ');
        expectThrow(function () { fs.writeSync(fd, b, -1, 2, 0); }, 'writeSync negative offset');
        expectThrow(function () { fs.writeSync(fd, b, 0, -1, 0); }, 'writeSync negative length');
        expectThrow(function () { fs.writeSync(fd, b, 3, 1, 0); }, 'writeSync offset==size positive length');
        expectThrow(function () { fs.writeSync(fd, b, 4, 0, 0); }, 'writeSync offset beyond size');
        expectThrow(function () { fs.writeSync(fd, b, 1, 3, 0); }, 'writeSync crossing span');
        expectThrow(function () { fs.writeSync(fd, b, 2147483647, 2147483647, 0); }, 'writeSync huge');
        fs.closeSync(fd);
        check(readFile(tmpPath) == 'abcdefgh', 'rejected writeSync changed file');

        fd = fs.openSync(tmpPath, 'r+');
        n = fs.writeSync(fd, b, 1, 2, 2);
        check(n == 2, 'writeSync nonzero offset count');
        n = fs.writeSync(fd, b, 3, 0, 0);
        check(n == 0, 'writeSync zero length at end');
        fs.closeSync(fd);
        check(readFile(tmpPath) == 'abYZefgh', 'writeSync nonzero offset content: ' + readFile(tmpPath));
    }
    catch (e) { check(false, 'fs sync tests threw: ' + e); }
}

function testFsAsync(cb)
{
    // Numeric flags map to a real descriptor, which is what the asynchronous read/write bindings operate on
    var fd, wfd, b, i;
    try
    {
        writeFile(tmpPath, '0123456789');
        fd = fs.openSync(tmpPath, fs.constants ? fs.constants.O_RDONLY : 0);
        b = Buffer.alloc(8); for (i = 0; i < 8; ++i) { b[i] = 0x55; }

        expectThrow(function () { fs.read(fd, { buffer: b, offset: -1, length: 2, position: 0 }, function () { }); }, 'read(options) negative offset');
        expectThrow(function () { fs.read(fd, { buffer: b, offset: 0, length: -1, position: 0 }, function () { }); }, 'read(options) negative length');
        expectThrow(function () { fs.read(fd, { buffer: b, offset: 8, length: 1, position: 0 }, function () { }); }, 'read(options) offset==size positive length');
        expectThrow(function () { fs.read(fd, { buffer: b, offset: 4, length: 5, position: 0 }, function () { }); }, 'read(options) crossing span');
        expectThrow(function () { fs.read(fd, { buffer: b, offset: 2147483647, length: 2147483647, position: 0 }, function () { }); }, 'read(options) huge');
        check(bytes(b) == '85,85,85,85,85,85,85,85', 'rejected read changed guard bytes');

        fs.read(fd, { buffer: b, offset: 2, length: 4, position: 3 }, function (err, bytesRead)
        {
            check(!err && bytesRead == 4 && b.slice(2, 6).toString() == '3456' && b[0] == 0x55 && b[7] == 0x55, 'async read nonzero offset: err=' + err + ' n=' + bytesRead);
            fs.closeSync(fd);

            // Async write (real descriptor)
            writeFile(tmpPath, 'abcdefgh');
            wfd = fs.openSync(tmpPath, fs.constants ? fs.constants.O_RDWR : 2);
            var w = Buffer.from('XYZ');
            expectThrow(function () { fs.write(wfd, w, -1, 2, 0, function () { }); }, 'write negative offset');
            expectThrow(function () { fs.write(wfd, w, 0, -1, 0, function () { }); }, 'write negative length');
            expectThrow(function () { fs.write(wfd, w, 3, 1, 0, function () { }); }, 'write offset==size positive length');
            expectThrow(function () { fs.write(wfd, w, 1, 3, 0, function () { }); }, 'write crossing span');
            expectThrow(function () { fs.write(wfd, w, 2147483647, 2147483647, 0, function () { }); }, 'write huge');
            fs.closeSync(wfd);
            check(readFile(tmpPath) == 'abcdefgh', 'rejected write changed file');
            wfd = fs.openSync(tmpPath, fs.constants ? fs.constants.O_RDWR : 2);
            fs.write(wfd, w, 1, 2, 2, function (err, n)
            {
                check(!err && n == 2, 'async write nonzero offset: err=' + err + ' n=' + n);
                fs.closeSync(wfd);
                check(readFile(tmpPath) == 'abYZefgh', 'async write content: ' + readFile(tmpPath));
                cb();
            });
        });
    }
    catch (e) { check(false, 'fs async tests threw: ' + e); cb(); }
}

// ---- Step 3: datagram --------------------------------------------------------------------------
function testDgram(cb)
{
    var dgram = require('dgram');
    var payload = Buffer.from('..hello..');
    var variants = [ 'udp4', { type: 'udp4' } ];
    var vx = 0;

    function runVariant()
    {
        if (vx >= variants.length) { return (cb()); }
        var v = variants[vx++];
        var rx, tx, timer = null, finished = false;
        try
        {
            rx = dgram.createSocket({ type: 'udp4' });
            tx = dgram.createSocket(v);
        } catch (e) { check(false, 'dgram createSocket(' + JSON.stringify(v) + ') threw: ' + e); return (cb()); }

        function cleanup()
        {
            if (finished) { return; }
            finished = true;
            if (timer != null) { clearTimeout(timer); timer = null; }
            try { rx.close(); } catch (e) { }
            try { tx.close(); } catch (e) { }
            runVariant();
        }
        rx.on('error', function (e) { check(false, 'dgram rx error: ' + e); cleanup(); });
        tx.on('error', function (e) { check(false, 'dgram tx error: ' + e); cleanup(); });
        rx.on('message', function (msg, rinfo)
        {
            // Exactly one packet must arrive: the valid slice. Rejected spans must never reach the wire.
            check(bytes(msg) == bytes(Buffer.from('hello')) && msg.length == 5, 'dgram slice payload exactly "hello", got ' + bytes(msg));
            // Allow a moment for any (erroneous) extra packet, then finish
            clearTimeout(timer);
            timer = setTimeout(function () { timer = null; cleanup(); }, 200);
            rx.removeAllListeners('message');
            rx.on('message', function (m2) { check(false, 'dgram unexpected extra packet: ' + bytes(m2)); });
        });
        tx.on('listening', function ()
        {
            var port = rx.address().port;
            expectThrow(function () { tx.send(payload, -1, 2, port, '127.0.0.1'); }, 'dgram negative offset');
            expectThrow(function () { tx.send(payload, 0, -1, port, '127.0.0.1'); }, 'dgram negative length');
            expectThrow(function () { tx.send(payload, 10, 0, port, '127.0.0.1'); }, 'dgram offset beyond size');
            expectThrow(function () { tx.send(payload, 4, 6, port, '127.0.0.1'); }, 'dgram length beyond remaining');
            expectThrow(function () { tx.send(payload, 2147483647, 2147483647, port, '127.0.0.1'); }, 'dgram huge');
            tx.send(payload, 2, 5, port, '127.0.0.1');
        });
        rx.on('listening', function () { tx.bind({ address: '127.0.0.1', port: 0 }); });
        rx.bind({ address: '127.0.0.1', port: 0 });
        timer = setTimeout(function () { timer = null; check(false, 'dgram receive timed out (loopback unavailable?)'); cleanup(); }, 3000);
    }
    runVariant();
}

// ---- Step 4: timers ----------------------------------------------------------------------------
function testTimers(cb)
{
    var t, iv, count = 0, outstanding = 3;
    function one() { if (--outstanding == 0) { cb(); } }

    // One-shot: retain the handle after it fires, then set metadata
    t = setTimeout(function ()
    {
        expectNoThrow(function () { t.metadata = 'after-fire-in-callback'; }, 'metadata inside one-shot callback');
        setTimeout(function ()
        {
            expectNoThrow(function () { t.metadata = 'after-fire'; }, 'metadata after one-shot fired');
            one();
        }, 20);
    }, 10);

    // Cleared timeout: set metadata after clear
    var c = setTimeout(function () { check(false, 'cleared timeout fired'); }, 20);
    clearTimeout(c);
    expectNoThrow(function () { c.metadata = 'after-clear'; }, 'metadata after clearTimeout');
    setTimeout(one, 50);

    // Interval: metadata during and after successive callbacks, clear from callback
    iv = setInterval(function ()
    {
        ++count;
        expectNoThrow(function () { iv.metadata = 'tick-' + count; }, 'metadata in interval callback #' + count);
        if (count == 3)
        {
            clearInterval(iv);
            expectNoThrow(function () { iv.metadata = 'after-clear-in-callback'; }, 'metadata after clearInterval in callback');
            setTimeout(function ()
            {
                check(count == 3, 'interval ran ' + count + ' times, expected 3');
                expectNoThrow(function () { iv.metadata = 'after-clear-late'; }, 'metadata long after interval cleared');
                one();
            }, 50);
        }
    }, 10);
}

// ---- Steps 5 and 6: stream unpipe / net receive ------------------------------------------------
function testStreams(cb)
{
    var stream = require('stream');
    var r, dest = [], got, i;
    // unpipe() is applied asynchronously, so let it settle before pushing data
    function step(unpipe, pipe, data, expected, label, next)
    {
        var j;
        for (j = 0; j < pipe.length; ++j) { r.pipe(dest[pipe[j]]); }
        for (j = 0; j < unpipe.length; ++j) { r.unpipe(dest[unpipe[j]]); }
        setTimeout(function ()
        {
            got[0] = got[1] = got[2] = '';
            r.push(data);
            setTimeout(function ()
            {
                check(got.join('|') == expected, label + ': got ' + got.join('|') + ' expected ' + expected);
                next();
            }, 50);
        }, 50);
    }
    try
    {
        got = [ '', '', '' ];
        r = new stream.Readable({ read: function () { } });
        for (i = 0; i < 3; ++i)
        {
            (function (ix)
            {
                dest[ix] = new stream.Writable({ write: function (chunk, flush) { got[ix] += chunk.toString(); flush(); } });
                r.pipe(dest[ix]);
            })(i);
        }
        // middle, then its successor (the tail); head keeps receiving
        step([ 1 ], [], 'A', 'A|' + '|A', 'unpipe middle', function ()
        {
            step([ 2 ], [], 'B', 'B||', 'unpipe tail after middle', function ()
            {
                // head, then new head
                step([ 0 ], [ 1, 2 ], 'C', '|C|C', 'unpipe head (re-piped 1,2)', function ()
                {
                    step([ 1 ], [], 'D', '||D', 'unpipe new head', function ()
                    {
                        // tail only
                        step([ 2 ], [ 0, 1 ], 'E', 'E|E|', 'unpipe tail', cb);
                    });
                });
            });
        });
    }
    catch (e) { check(false, 'stream tests threw: ' + e); cb(); }
}
// The net receive path (nonzero begin pointer + unshift) cannot be driven deterministically from the public runtime: UNVERIFIED here.
// This check only covers loopback delivery without duplicated trailing bytes.
function testNet(cb)
{
    var net = require('net');
    var server, expected = 'ABCDEFGHIJ', received = '', timer, finished = false;
    function end() { if (finished) { return; } finished = true; clearTimeout(timer); try { server.close(); } catch (e) { } cb(); }
    try
    {
        server = net.createServer(function (s)
        {
            s.on('data', function (d) { received += d.toString(); if (received.length >= expected.length) { check(received == expected, 'net received ' + received); end(); } });
        });
        server.listen({ port: 0, host: '127.0.0.1' }, function ()
        {
            var c = net.connect({ host: '127.0.0.1', port: server.address().port }, function () { c.write(expected.substring(0, 4)); c.write(expected.substring(4)); });
            c.on('error', function () { });
        });
        timer = setTimeout(function () { check(false, 'net loopback timed out, received "' + received + '"'); end(); }, 3000);
    }
    catch (e) { check(false, 'net test threw: ' + e); end(); }
}

// ---- Run ---------------------------------------------------------------------------------------
guardTimer(20000);
testBuffer();
testFsSync();
testFsAsync(function ()
{
    try { if (tmpPath != null) { fs.unlinkSync(tmpPath); } } catch (e) { }
    testDgram(function () { testTimers(function () { testStreams(function () { testNet(finish); }); }); });
});
