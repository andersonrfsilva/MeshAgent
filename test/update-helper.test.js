'use strict';
// Evaluates modules/update-helper.js with injected fake dependencies. This isolates the helper
// logic; it does not run Duktape.
var test = require('node:test');
var assert = require('node:assert');
var fs = require('node:fs');
var path = require('node:path');

var source = fs.readFileSync(path.join(__dirname, '..', 'modules', 'update-helper.js'), 'utf8');

// Minimal synchronous stand-in for the agent's 'promise' module (constructor body gets this._res/_rej)
function FakePromise(executor)
{
    var self = this;
    this.settled = false;
    this.value = undefined;
    this.handlers = [];
    this._res = function (v) { settle(self, true, v); };
    this._rej = function (v) { settle(self, false, v); };
    executor.call(this, this._res, this._rej);
}
function settle(p, ok, v)
{
    if (p.settled) { return; }
    p.settled = true; p.ok = ok; p.value = v;
    p.handlers.forEach(function (h) { run(p, h); });
}
function run(p, h)
{
    var cb = p.ok ? h.onOk : h.onErr;
    if (!cb) { if (p.ok) { h.child._res(p.value); } else { h.child._rej(p.value); } return; }
    try
    {
        var r = cb(p.value);
        if (r instanceof FakePromise)
        {
            r.handlers.push({ onOk: function (v) { h.child._res(v); }, onErr: function (e) { h.child._rej(e); }, child: new FakePromise(function () { }) });
            if (r.settled) { run(r, r.handlers[r.handlers.length - 1]); }
        }
        else { h.child._res(r); }
    }
    catch (e) { h.child._rej(e); }
}
FakePromise.prototype.then = function (onOk, onErr)
{
    var h = { onOk: onOk, onErr: onErr, child: new FakePromise(function () { }) };
    this.handlers.push(h);
    if (this.settled) { run(this, h); }
    return h.child;
};
FakePromise.prototype.catch = function (onErr) { return this.then(null, onErr); };

function load(fakeFs, zipReader)
{
    var mod = { exports: {} };
    var fakeRequire = function (name)
    {
        if (name === 'promise') { return FakePromise; }
        if (name === 'fs') { return fakeFs; }
        if (name === 'zip-reader') { return zipReader; }
        throw new Error('unexpected require: ' + name);
    };
    new Function('require', 'module', source)(fakeRequire, mod);
    return mod.exports;
}

// Fake fs over an in-memory map; ops records the order of calls
function makeFs(files, failOn)
{
    var ops = [];
    failOn = failOn || {};
    var f = {
        files: files, ops: ops,
        createWriteStream: function (p)
        {
            var handlers = {};
            return {
                on: function (n, cb) { handlers[n] = cb; },
                // Simulates pipe completion: write the file, then emit close
                finish: function () { files[p] = 'unzipped-bytes'; handlers.close.call(this); }
            };
        },
        copyFileSync: function (a, b)
        {
            ops.push('copy ' + a + ' ' + b);
            if (failOn.copy) { throw new Error('copy failed'); }
            files[b] = files[a];
        },
        renameSync: function (a, b)
        {
            ops.push('rename ' + a + ' ' + b);
            if (failOn.rename) { throw new Error('rename failed'); }
            files[b] = files[a]; delete files[a];
        },
        unlinkSync: function (p)
        {
            ops.push('unlink ' + p);
            if (failOn.unlink) { throw new Error('unlink failed'); }
            delete files[p];
        }
    };
    return f;
}

function makeZip(fakeFs, updatePath)
{
    var closed = 0;
    return {
        closed: function () { return closed; },
        isZip: function () { return true; },
        read: function ()
        {
            return new FakePromise(function (res)
            {
                res({
                    files: [{ name: 'agent' }],
                    close: function () { closed++; },
                    getStream: function ()
                    {
                        return { pipe: function (dest) { dest.finish(); } };
                    }
                });
            });
        }
    };
}

var P = '/opt/agent/meshagent.update';

test('success: stages a copy then renames over the update without unlinking it first', function ()
{
    var files = {}; files[P] = 'zip-bytes';
    var fsx = makeFs(files); var zip = makeZip(fsx, P);
    var r = load(fsx, zip).start(P);
    assert.strictEqual(r.settled, true); assert.strictEqual(r.ok, true); assert.strictEqual(r.value, 'done');
    assert.strictEqual(files[P], 'unzipped-bytes');
    assert.ok(!(P + '_staging' in files)); assert.ok(!(P + '_unzipped' in files));
    assert.deepStrictEqual(fsx.ops, [
        'copy ' + P + '_unzipped ' + P + '_staging',
        'rename ' + P + '_staging ' + P,
        'unlink ' + P + '_unzipped'
    ]);
});

test('copy failure rejects, preserves the original and cleans temporaries', function ()
{
    var files = {}; files[P] = 'zip-bytes';
    var fsx = makeFs(files, { copy: true }); var zip = makeZip(fsx, P);
    var r = load(fsx, zip).start(P);
    assert.strictEqual(r.ok, false); assert.strictEqual(r.value.message, 'copy failed');
    assert.strictEqual(files[P], 'zip-bytes');
    assert.ok(!(P + '_unzipped' in files));
    assert.ok(fsx.ops.indexOf('unlink ' + P) < 0);
});

test('rename failure rejects, preserves the original and removes the staging file', function ()
{
    var files = {}; files[P] = 'zip-bytes';
    var fsx = makeFs(files, { rename: true }); var zip = makeZip(fsx, P);
    var r = load(fsx, zip).start(P);
    assert.strictEqual(r.ok, false); assert.strictEqual(r.value.message, 'rename failed');
    assert.strictEqual(files[P], 'zip-bytes');
    assert.ok(fsx.ops.indexOf('unlink ' + P + '_staging') >= 0);
    assert.ok(fsx.ops.indexOf('unlink ' + P) < 0);
});

test('cleanup failure does not mask success or the primary error', function ()
{
    var files = {}; files[P] = 'zip-bytes';
    var fsx = makeFs(files, { unlink: true });
    var r = load(fsx, makeZip(fsx, P)).start(P);
    assert.strictEqual(r.ok, true);
    assert.strictEqual(files[P], 'unzipped-bytes');

    files = {}; files[P] = 'zip-bytes';
    fsx = makeFs(files, { rename: true, unlink: true });
    r = load(fsx, makeZip(fsx, P)).start(P);
    assert.strictEqual(r.ok, false); assert.strictEqual(r.value.message, 'rename failed');
    assert.strictEqual(files[P], 'zip-bytes');
});

test('non-zip update resolves without touching files', function ()
{
    var fsx = makeFs({});
    var r = load(fsx, { isZip: function () { return false; } }).start(P);
    assert.strictEqual(r.ok, true);
    assert.deepStrictEqual(fsx.ops, []);
});
