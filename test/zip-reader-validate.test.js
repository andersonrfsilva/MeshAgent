/*
Copyright 2022 Intel Corporation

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

// Run with: node --test test/zip-reader-validate.test.js
//
// Part 1 tests the pure helpers in modules/zip-reader-validate.js directly.
// Part 2 ("adapter tests") runs modules/zip-reader.js against a small fake of the
// Duktape fs/promise/stream APIs. It checks descriptor ownership and settlement logic;
// it is NOT proof that the module behaves identically inside the real runtime.

var test = require('node:test');
var assert = require('node:assert');
var fs = require('node:fs');
var path = require('node:path');
var EventEmitter = require('node:events').EventEmitter;

var zv = require('../modules/zip-reader-validate.js');
var READER_SRC = fs.readFileSync(path.join(__dirname, '..', 'modules', 'zip-reader.js'), 'utf8');

// ---------------------------------------------------------------- fixtures

var crcTable = (function ()
{
    var t = [], n, k, c;
    for (n = 0; n < 256; ++n) { c = n; for (k = 0; k < 8; ++k) { c = (c & 1) ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1); } t.push(c >>> 0); }
    return (t);
})();
function crc32(buf, prev)
{
    var c = ((prev || 0) ^ 0xFFFFFFFF) >>> 0, i;
    for (i = 0; i < buf.length; ++i) { c = (crcTable[(c ^ buf[i]) & 0xFF] ^ (c >>> 8)) >>> 0; }
    return ((c ^ 0xFFFFFFFF) >>> 0);
}

function eocd(o)
{
    o = o || {};
    var comment = o.comment || Buffer.alloc(0);
    var b = Buffer.alloc(22);
    b.writeUInt32LE(101010256, 0);
    b.writeUInt16LE(o.disk || 0, 4);
    b.writeUInt16LE(o.cdDisk || 0, 6);
    b.writeUInt16LE(o.countDisk != null ? o.countDisk : o.count, 8);
    b.writeUInt16LE(o.count, 10);
    b.writeUInt32LE(o.size, 12);
    b.writeUInt32LE(o.offset, 16);
    b.writeUInt16LE(o.commentLength != null ? o.commentLength : comment.length, 20);
    return (Buffer.concat([b, comment]));
}

// Builds a stored-only archive. entries: [{ name, data, crc }]
function makeZip(entries, o)
{
    o = o || {};
    var locals = [], cds = [], offset = 0;
    entries.forEach(function (e)
    {
        var name = Buffer.from(e.name), data = e.data || Buffer.alloc(0);
        var crc = e.crc != null ? e.crc : crc32(data);
        var l = Buffer.alloc(30);
        l.writeUInt32LE(67324752, 0); l.writeUInt16LE(20, 4); l.writeUInt16LE(0, 8);
        l.writeUInt32LE(crc, 14); l.writeUInt32LE(data.length, 18); l.writeUInt32LE(data.length, 22);
        l.writeUInt16LE(name.length, 26);
        var c = Buffer.alloc(46);
        c.writeUInt32LE(33639248, 0); c.writeUInt16LE(20, 4); c.writeUInt16LE(20, 6); c.writeUInt16LE(0, 10);
        c.writeUInt32LE(crc, 16); c.writeUInt32LE(data.length, 20); c.writeUInt32LE(data.length, 24);
        c.writeUInt16LE(name.length, 28);
        c.writeUInt32LE(e.localOffset != null ? e.localOffset : offset, 42);
        locals.push(l, name, data);
        cds.push(c, name);
        offset += 30 + name.length + data.length;
    });
    var cd = Buffer.concat(cds);
    var parts = [Buffer.concat(locals), cd, eocd({
        count: o.count != null ? o.count : entries.length,
        size: o.cdSize != null ? o.cdSize : cd.length,
        offset: o.cdOffset != null ? o.cdOffset : offset,
        comment: o.comment, commentLength: o.commentLength, disk: o.disk, countDisk: o.countDisk
    })];
    return (Buffer.concat(parts));
}

// Mirrors what zip-reader.js does with the helpers, for pure tests
function parseAll(buf)
{
    var tail = buf.slice(Math.max(0, buf.length - zv.MAX_TAIL));
    var e = zv.parseEocd(tail, buf.length);
    if (e.error) { return (e); }
    return (zv.parseCentral(buf.slice(e.offset, e.offset + e.size), e.count, buf.length));
}

// ---------------------------------------------------------------- pure helper tests

test('names: reject traversal and absolute forms', function ()
{
    ['../x', 'a/../../x', 'a/..', '/x', 'C:/x', 'C:x', '//srv/share/x', 'a\0b', '', 'a//b', './', '.', 'a/.'].forEach(function (n)
    {
        assert.ok(zv.validateName(n, false), 'posix should reject ' + JSON.stringify(n));
    });
    ['..\\x', 'a/../x', 'a\\..\\..\\x', '\\x', '/x', 'C:\\x', 'C:x', '\\\\srv\\share\\x', '//srv/share/x', 'a:stream', 'a\0b', '.. /x', '...'].forEach(function (n)
    {
        assert.ok(zv.validateName(n, true), 'win should reject ' + JSON.stringify(n));
    });
});

test('names: POSIX backslash is rejected, not converted', function ()
{
    assert.ok(zv.validateName('a\\b', false));
    assert.ok(zv.validateName('..\\x', false));
    assert.strictEqual(zv.validateName('a\\b', true), null);
});

test('names: accept ordinary and directory markers', function ()
{
    assert.strictEqual(zv.validateName('a/b.txt', false), null);
    assert.strictEqual(zv.validateName('a/b.txt', true), null);
    assert.strictEqual(zv.validateName('./a/b', false), null);
    assert.strictEqual(zv.validateName('dir/', false), null);
    var j = zv.joinPath('/base', 'dir/', false);
    assert.strictEqual(j.dir, true);
    assert.strictEqual(j.path, '/base/dir');
    assert.strictEqual(zv.joinPath('/base', 'a/b.txt', false).path, '/base/a/b.txt');
    assert.strictEqual(zv.joinPath('C:\\base', 'a/b.txt', true).path, 'C:\\base\\a\\b.txt');
});

test('joinPath: sibling-prefix and traversal never escape base', function ()
{
    assert.ok(zv.joinPath('/base', '../base2/x', false).error);
    assert.ok(zv.joinPath('/base', '../base/x', false).error);
    assert.strictEqual(zv.joinPath('/base/', 'x', false).path, '/base/x');
    assert.strictEqual(zv.joinPath('', 'x', false).path, '/x');
});

test('resolveBase: relative base gets separator, trailing separator stripped', function ()
{
    assert.strictEqual(zv.resolveBase('out', '/cwd', false), '/cwd/out');
    assert.strictEqual(zv.resolveBase('/abs/out/', '/cwd', false), '/abs/out');
    assert.strictEqual(zv.resolveBase('out', 'C:\\cwd', true), 'C:\\cwd\\out');
    assert.strictEqual(zv.resolveBase('C:/abs/out/', 'C:\\cwd', true), 'C:\\abs\\out');
});

test('eocd: 0-21 byte files are rejected', function ()
{
    var n;
    for (n = 0; n <= 21; ++n) { assert.ok(zv.parseEocd(Buffer.alloc(n), n).error, n + ' bytes'); }
});

test('eocd: valid tiny archive', function ()
{
    var z = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }]);
    var r = parseAll(z);
    assert.ifError(r.error);
    assert.strictEqual(r.entries.length, 1);
    assert.strictEqual(r.entries[0].name, 'a.txt');
    assert.strictEqual(r.entries[0].compressedSize, 5);
    var empty = makeZip([]);
    assert.strictEqual(empty.length, 22);
    assert.deepStrictEqual(parseAll(empty).entries, []);
});

test('eocd: maximum 65535-byte comment is found', function ()
{
    var z = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { comment: Buffer.alloc(65535, 0x41) });
    assert.ifError(parseAll(z).error);
});

test('eocd: fake EOCD inside a comment does not hide the real one', function ()
{
    // fake record claims a comment that would run past the end of the file, so it is skipped
    var fake = eocd({ count: 7, size: 0, offset: 0, commentLength: 9 });
    var z = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { comment: fake });
    var r = parseAll(z);
    assert.ifError(r.error);
    assert.strictEqual(r.entries[0].name, 'a.txt');
    // a truncated fake record cannot match either
    assert.ifError(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { comment: fake.slice(0, 10) })).error);
});

test('eocd: absent EOCD rejects', function ()
{
    assert.ok(zv.parseEocd(Buffer.alloc(100), 100).error);
    var z = makeZip([{ name: 'a', data: Buffer.from('x') }]);
    assert.ok(parseAll(Buffer.concat([z, Buffer.from('trailing junk')])).error);
});

test('central directory: truncated, oversized, wrong count', function ()
{
    var z = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }]);
    // directory declared larger than the file
    assert.ok(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { cdSize: 0x7FFFFFFF })).error);
    // directory offset past the end
    assert.ok(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { cdOffset: z.length })).error);
    // directory shorter than its record
    assert.ok(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { cdSize: 20 })).error);
    // name length beyond directory
    var bad = Buffer.from(z);
    var cdStart = z.length - 22 - 46 - 5;
    bad.writeUInt16LE(60000, cdStart + 28);
    assert.ok(parseAll(bad).error);
    // wrong count
    assert.ok(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { count: 2 })).error);
    assert.ok(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello') }], { count: 0 })).error);
    // local header offset out of range
    assert.ok(parseAll(makeZip([{ name: 'a.txt', data: Buffer.from('hello'), localOffset: 100000 }])).error);
});

test('eocd: ZIP64 sentinels and multi-disk are rejected', function ()
{
    var z = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }]);
    var b = Buffer.from(z), e = z.length - 22;
    b.writeUInt16LE(0xFFFF, e + 10); b.writeUInt16LE(0xFFFF, e + 8);
    assert.match(zv.parseEocd(b, b.length).error, /ZIP64/);
    b = Buffer.from(z); b.writeUInt32LE(0xFFFFFFFF, e + 16);
    assert.match(zv.parseEocd(b, b.length).error, /ZIP64/);
    b = Buffer.from(z); b.writeUInt32LE(0xFFFFFFFF, e + 12);
    assert.match(zv.parseEocd(b, b.length).error, /ZIP64/);
    assert.match(parseAll(makeZip([{ name: 'a', data: Buffer.from('x') }], { disk: 1 })).error, /multi-disk/);
    assert.match(parseAll(makeZip([{ name: 'a', data: Buffer.from('x') }], { countDisk: 3 })).error, /multi-disk/);
});

test('local header: signature, size and span checks', function ()
{
    var z = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }]);
    var info = { offset: 0, compressedSize: 5 };
    var h = zv.checkLocalHeader(z.slice(0, 30), 30, info, z.length);
    assert.ifError(h.error);
    assert.strictEqual(h.dataOffset, 35);
    assert.ok(zv.checkLocalHeader(z.slice(0, 30), 29, info, z.length).error, 'short');
    var bad = Buffer.from(z.slice(0, 30)); bad.writeUInt32LE(1, 0);
    assert.ok(zv.checkLocalHeader(bad, 30, info, z.length).error, 'signature');
    // data crossing end of file
    assert.ok(zv.checkLocalHeader(z.slice(0, 30), 30, { offset: 0, compressedSize: z.length }, z.length).error);
    assert.ok(zv.checkLocalHeader(z.slice(0, 30), 30, { offset: 0, compressedSize: 0xFFFFFFFF }, z.length).error);
    // oversize extra field pushes data start out of range
    var ex = Buffer.from(z.slice(0, 30)); ex.writeUInt16LE(65535, 28);
    assert.ok(zv.checkLocalHeader(ex, 30, info, z.length).error);
    // filename length is 16 bits: high bytes belong to the next field and must not be read
    var wide = Buffer.from(z.slice(0, 30)); wide.writeUInt16LE(0xFFFF, 28);
    assert.ok(zv.checkLocalHeader(wide, 30, info, z.length).error);
});

// ---------------------------------------------------------------- adapter tests (fake Duktape APIs)

function FakeEnv(files, platform)
{
    var env = this;
    this.files = files || {};
    this.dirs = {};
    this.opens = 0;
    this.closes = [];
    this.badCloses = 0;
    this.created = [];
    this.written = {};
    this.mkdirs = [];
    this.readThrows = false;
    this.readError = null;     // error value delivered to the callback
    this.shortRead = false;    // deliver one byte fewer than asked
    this.fds = {};
    this.nextFd = 10;
    this.promises = [];

    function Prom(exec)
    {
        var self = this;
        this.calls = 0;
        this.state = 'pending';
        this.done = new Promise(function (resolve)
        {
            self._settle = resolve;
        });
        function res(v) { ++self.calls; if (self.state == 'pending') { self.state = 'resolved'; self.value = v; self._settle(); } }
        function rej(e) { ++self.calls; if (self.state == 'pending') { self.state = 'rejected'; self.value = e; self._settle(); } }
        exec.call(this, res, rej);
        env.promises.push(this);
    }

    function WStream(dest)
    {
        EventEmitter.call(this);
        this.chunks = [];
        this.dest = dest;
    }
    WStream.prototype = Object.create(EventEmitter.prototype);
    WStream.prototype.write = function (c) { this.chunks.push(Buffer.from(c)); return (true); };
    WStream.prototype.end = function ()
    {
        var self = this;
        env.written[self.dest] = Buffer.concat(self.chunks);
        setImmediate(function () { self.emit('close'); });
    };
    WStream.prototype.destroy = function () { this.destroyed = true; };

    function Duplex(opts)
    {
        EventEmitter.call(this);
        this._opts = opts;
    }
    Duplex.prototype = Object.create(EventEmitter.prototype);
    Duplex.prototype.pause = function () { };
    Duplex.prototype.write = function (chunk, cb) { this._opts.write.call(this, chunk, cb); };
    Duplex.prototype.end = function () { this._opts.final.call(this, function () { }); };
    Duplex.prototype.push = function (c) { if (c === null) { this.emit('end'); return (false); } this.emit('data', c); return (true); };
    Duplex.prototype.unpipe = function () { this._unpiped = true; };
    Duplex.prototype.pipe = function (dest)
    {
        this.on('data', function (c) { dest.write(c); });
        this.on('end', function () { dest.end(); });
        this._opts.read.call(this);
    };

    this.fs = {
        constants: { O_RDONLY: 0 },
        existsSync: function (p) { return (p in env.files || p in env.dirs); },
        statSync: function (p) { return ({ size: env.files[p].length }); },
        mkdirSync: function (p) { env.mkdirs.push(p); env.dirs[p] = true; },
        openSync: function (p) { ++env.opens; var fd = env.nextFd++; env.fds[fd] = env.files[p]; return (fd); },
        closeSync: function (fd)
        {
            if (typeof (fd) != 'number') { ++env.badCloses; throw new Error('closeSync on non-OS descriptor'); }
            env.closes.push(fd);
        },
        createWriteStream: function (dest) { env.created.push(dest); return (new WStream(dest)); },
        read: function (fd, opts, cb)
        {
            if (env.readThrows) { throw new Error('read exploded'); }
            var src = typeof (fd) == 'number' ? env.fds[fd] : fd.buffer;
            setImmediate(function ()
            {
                if (env.readError) { cb(env.readError, 0, opts.buffer); return; }
                var pos = opts.position || 0;
                var want = opts.length != null ? opts.length : opts.buffer.length;
                var n = Math.max(0, Math.min(want, src.length - pos));
                if (env.shortRead && n > 0) { --n; }
                src.copy(opts.buffer, 0, pos, pos + n);
                cb(null, n, opts.buffer);
            });
        }
    };
    // Duktape's EventEmitter.call(this) installs the methods on the instance
    function FakeEE()
    {
        var self = this, ee = new EventEmitter();
        ['on', 'once', 'emit', 'removeListener'].forEach(function (m) { self[m] = ee[m].bind(ee); });
    }
    var mods = { promise: Prom, stream: { Duplex: Duplex }, fs: this.fs, events: { EventEmitter: FakeEE }, 'zip-reader-validate': zv };
    this.mods = mods;
    var module = { exports: {} };
    var fakeProcess = { platform: platform || 'linux', cwd: function () { return ('/cwd'); } };
    var fakeConsole = { info1: function () { }, info2: function () { } };
    new Function('require', 'module', 'process', 'console', 'Buffer', 'crc32', READER_SRC)(
        function (n) { if (!(n in mods)) { throw new Error('unexpected require ' + n); } return (mods[n]); },
        module, fakeProcess, fakeConsole, Buffer, crc32);
    this.reader = module.exports;
}

// Wait until the promise settles, then a few ticks more so duplicate settlements show up
async function settled(p)
{
    await p.done;
    await new Promise(function (r) { setImmediate(r); });
    await new Promise(function (r) { setImmediate(r); });
    return (p);
}

var GOOD = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }, { name: 'd/b.txt', data: Buffer.from('world!') }]);

test('adapter: buffer-backed archive reads and is never closed at the OS', async function ()
{
    var env = new FakeEnv({});
    var p = await settled(env.reader.read(GOOD));
    assert.strictEqual(p.state, 'resolved');
    assert.deepStrictEqual(p.value.files.sort(), ['a.txt', 'd/b.txt']);
    p.value.close();
    p.value.close();
    assert.strictEqual(env.badCloses, 0);
    assert.strictEqual(env.closes.length, 0);
});

test('adapter: empty archive resolves, owns the fd, closes exactly once', async function ()
{
    var env = new FakeEnv({ '/z/empty.zip': makeZip([]) });
    var p = await settled(env.reader.read('/z/empty.zip'));
    assert.strictEqual(p.state, 'resolved');
    assert.strictEqual(p.calls, 1);
    assert.strictEqual(env.opens, 1);
    assert.strictEqual(env.closes.length, 0, 'still open until the zippedObject is closed');
    assert.deepStrictEqual(p.value.files, []);
    p.value.close();
    p.value.close();
    assert.strictEqual(env.closes.length, 1);
    // extracting an empty archive succeeds and releases the descriptor
    var env2 = new FakeEnv({ '/z/empty.zip': makeZip([]) });
    var z = (await settled(env2.reader.read('/z/empty.zip'))).value;
    var x = await settled(z.extractAll('/out'));
    assert.strictEqual(x.state, 'resolved');
    assert.strictEqual(env2.closes.length, 1);
    z.close();
    assert.strictEqual(env2.closes.length, 1);
});

test('adapter: parse failure after open closes the descriptor once and rejects once', async function ()
{
    var env = new FakeEnv({ '/z/bad.zip': Buffer.alloc(200) });
    var p = await settled(env.reader.read('/z/bad.zip'));
    assert.strictEqual(p.state, 'rejected');
    assert.strictEqual(p.calls, 1);
    assert.strictEqual(env.opens, 1);
    assert.strictEqual(env.closes.length, 1);
    var env2 = new FakeEnv({ '/z/tiny.zip': Buffer.alloc(10) });
    p = await settled(env2.reader.read('/z/tiny.zip'));
    assert.strictEqual(p.state, 'rejected');
    assert.strictEqual(env2.closes.length, env2.opens);
    var env3 = new FakeEnv({});
    p = await settled(env3.reader.read('/z/missing.zip'));
    assert.strictEqual(p.state, 'rejected');
    assert.strictEqual(env3.opens, 0);
});

test('adapter: synchronous read exception is contained', async function ()
{
    var env = new FakeEnv({ '/z/good.zip': GOOD });
    env.readThrows = true;
    var p = await settled(env.reader.read('/z/good.zip'));
    assert.strictEqual(p.state, 'rejected');
    assert.strictEqual(p.calls, 1);
    assert.strictEqual(env.closes.length, 1);
});

test('adapter: asynchronous read error and short read reject', async function ()
{
    var env = new FakeEnv({ '/z/good.zip': GOOD });
    env.readError = 'EIO';
    var p = await settled(env.reader.read('/z/good.zip'));
    assert.strictEqual(p.state, 'rejected');
    assert.strictEqual(p.calls, 1);
    assert.strictEqual(env.closes.length, 1);

    var env2 = new FakeEnv({ '/z/good.zip': GOOD });
    env2.shortRead = true;
    p = await settled(env2.reader.read('/z/good.zip'));
    assert.strictEqual(p.state, 'rejected');
    assert.strictEqual(p.calls, 1);
    assert.strictEqual(env2.closes.length, 1);
});

test('adapter: extractAll writes entries and closes the source once', async function ()
{
    var env = new FakeEnv({ '/z/good.zip': GOOD });
    var z = (await settled(env.reader.read('/z/good.zip'))).value;
    var x = await settled(z.extractAll('/out/'));
    assert.strictEqual(x.state, 'resolved');
    assert.strictEqual(x.calls, 1);
    assert.strictEqual(env.written['/out/a.txt'].toString(), 'hello');
    assert.strictEqual(env.written['/out/d/b.txt'].toString(), 'world!');
    assert.strictEqual(env.closes.length, 1);
    z.close();
    assert.strictEqual(env.closes.length, 1);
});

test('adapter: relative destination gets a separator after cwd', async function ()
{
    var env = new FakeEnv({ '/z/good.zip': GOOD });
    var z = (await settled(env.reader.read('/z/good.zip'))).value;
    await settled(z.extractAll('out'));
    assert.ok(env.created.indexOf('/cwd/out/a.txt') >= 0, env.created.join(','));
});

test('adapter: traversal name rejects before any directory or file is created', async function ()
{
    var zip = makeZip([{ name: 'ok.txt', data: Buffer.from('fine') }, { name: '../evil.txt', data: Buffer.from('bad') }]);
    var env = new FakeEnv({ '/z/evil.zip': zip });
    var z = (await settled(env.reader.read('/z/evil.zip'))).value;
    var x = await settled(z.extractAll('/out'));
    assert.strictEqual(x.state, 'rejected');
    assert.strictEqual(x.calls, 1);
    assert.deepStrictEqual(env.created, []);
    assert.deepStrictEqual(env.mkdirs, []);
    assert.strictEqual(env.closes.length, 1);
});

test('adapter: backslash entry on POSIX is rejected, not converted', async function ()
{
    var env = new FakeEnv({ '/z/bs.zip': makeZip([{ name: 'a\\..\\..\\x', data: Buffer.from('bad') }]) });
    var z = (await settled(env.reader.read('/z/bs.zip'))).value;
    var x = await settled(z.extractAll('/out'));
    assert.strictEqual(x.state, 'rejected');
    assert.deepStrictEqual(env.created, []);
});

test('adapter: CRC failure rejects once, stops, and closes once', async function ()
{
    // entries extract last-to-first, so the bad one goes last in the archive and first in the queue
    var zip = makeZip([{ name: 'a.txt', data: Buffer.from('hello') }, { name: 'b.txt', data: Buffer.from('world'), crc: 0x12345678 }]);
    var env = new FakeEnv({ '/z/crc.zip': zip });
    var z = (await settled(env.reader.read('/z/crc.zip'))).value;
    var x = await settled(z.extractAll('/out'));
    assert.strictEqual(x.state, 'rejected');
    assert.match(String(x.value), /CRC/);
    assert.strictEqual(x.calls, 1);
    assert.strictEqual(env.created.length, 1, 'no further entry starts after failure');
    assert.strictEqual(env.closes.length, 1);
    z.close();
    assert.strictEqual(env.closes.length, 1);
});

test('adapter: bad local header signature fails extraction promptly', async function ()
{
    var zip = Buffer.from(GOOD);
    zip.writeUInt32LE(0, 0);
    var env = new FakeEnv({ '/z/lh.zip': zip });
    var z = (await settled(env.reader.read('/z/lh.zip'))).value;
    var x = await settled(z.extractAll('/out'));
    assert.strictEqual(x.state, 'rejected');
    assert.strictEqual(x.calls, 1);
    assert.strictEqual(env.closes.length, 1);
});

test('adapter: data read failure mid-extraction rejects once', async function ()
{
    var env = new FakeEnv({ '/z/good.zip': GOOD });
    var z = (await settled(env.reader.read('/z/good.zip'))).value;
    env.readError = 'EIO';
    var x = await settled(z.extractAll('/out'));
    assert.strictEqual(x.state, 'rejected');
    assert.strictEqual(x.calls, 1);
    assert.strictEqual(env.closes.length, 1);
});

test('adapter: mkdir failure routes through the single failure path', async function ()
{
    var env = new FakeEnv({ '/z/good.zip': GOOD });
    var z = (await settled(env.reader.read('/z/good.zip'))).value;
    env.fs.mkdirSync = function () { throw new Error('mkdir denied'); };
    var x = await settled(z.extractAll('/newdir'));
    assert.strictEqual(x.state, 'rejected');
    assert.strictEqual(x.calls, 1);
    assert.strictEqual(env.closes.length, 1);
});
