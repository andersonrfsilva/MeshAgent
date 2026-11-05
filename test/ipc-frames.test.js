'use strict';
// Run with: node --test test/ipc-frames.test.js
var test = require('node:test');
var assert = require('node:assert');
var fs = require('fs');
var path = require('path');
var vm = require('vm');
var frames = require('../modules/ipc-frames.js');

var TOKEN = '00112233445566778899aabbccddeeff';

function raw(len, payload)
{
    var h = Buffer.alloc(4);
    h.writeUInt32LE(len, 0);
    return (payload ? Buffer.concat([h, payload]) : h);
}
function collector()
{
    var c = { frames: [], errors: [] };
    c.p = frames.create(function (o) { c.frames.push(o); }, function (m) { c.errors.push(m); });
    return (c);
}

test('bytewise header and body', function ()
{
    var c = collector(), f = frames.encode({ command: 'x', value: 'héllo' }), i;
    for (i = 0; i < f.length; ++i) { c.p.push(f.slice(i, i + 1)); }
    assert.deepStrictEqual(c.frames, [{ command: 'x', value: 'héllo' }]);
    assert.strictEqual(c.errors.length, 0);
});

test('coalesced frames and partial tail', function ()
{
    var c = collector();
    var a = frames.encode({ n: 1 }), b = frames.encode({ n: 2 }), d = frames.encode({ n: 3 });
    var all = Buffer.concat([a, b, d]);
    c.p.push(all.slice(0, a.length + b.length + 3));
    assert.deepStrictEqual(c.frames, [{ n: 1 }, { n: 2 }]);
    c.p.push(all.slice(a.length + b.length + 3));
    assert.deepStrictEqual(c.frames, [{ n: 1 }, { n: 2 }, { n: 3 }]);
});

test('maximum total length accepted, one more rejected', function ()
{
    var c = collector();
    var pad = frames.MAX_FRAME - 4 - JSON.stringify({ p: '' }).length;
    var body = Buffer.from(JSON.stringify({ p: new Array(pad + 1).join('a') }));
    assert.strictEqual(body.length + 4, 1048576);
    c.p.push(raw(body.length + 4, body));
    assert.strictEqual(c.frames.length, 1);
    assert.strictEqual(c.errors.length, 0);

    var d = collector();
    d.p.push(raw(1048577));
    assert.strictEqual(d.errors.length, 1);
});

test('invalid lengths rejected at header, even split', function ()
{
    [0, 1, 2, 3, 1048577, 0xFFFFFFFF].forEach(function (len)
    {
        var c = collector(), h = raw(len), i;
        for (i = 0; i < 4; ++i) { c.p.push(h.slice(i, i + 1)); }
        assert.strictEqual(c.errors.length, 1, 'len ' + len);
        assert.strictEqual(c.frames.length, 0);
    });
});

test('length 4 fails JSON decoding', function ()
{
    var c = collector();
    c.p.push(raw(4));
    assert.strictEqual(c.errors.length, 1);
});

test('bad JSON errors once and later pushes are ignored', function ()
{
    var c = collector();
    c.p.push(raw(9, Buffer.from('{bad!')));
    c.p.push(frames.encode({ ok: 1 }));
    c.p.push(raw(2));
    assert.strictEqual(c.errors.length, 1);
    assert.strictEqual(c.frames.length, 0);
});

test('detach from onFrame returns raw tail exactly once', function ()
{
    var out = { frames: [], tail: null }, p;
    p = frames.create(function (o)
    {
        out.frames.push(o);
        if (o.command == 'launch') { out.tail = p.detach(); }
    }, function () { out.err = true; });
    var tail = Buffer.from([0x01, 0x00, 0x00, 0x00, 0x7b, 0xff]);   // looks like a bad frame; must not be parsed
    p.push(Buffer.concat([frames.encode({ command: 'addModule' }), frames.encode({ command: 'launch' }), tail]));
    assert.deepStrictEqual(out.frames, [{ command: 'addModule' }, { command: 'launch' }]);
    assert.deepStrictEqual(out.tail, tail);
    assert.strictEqual(p.detach().length, 0);
    p.push(frames.encode({ command: 'late' }));
    assert.strictEqual(out.frames.length, 2);
    assert.ok(!out.err);
});

test('detach with no trailing bytes returns empty buffer', function ()
{
    var tail, p = frames.create(function () { tail = p.detach(); }, function () { });
    p.push(frames.encode({ command: 'launch' }));
    assert.strictEqual(tail.length, 0);
});

test('encode refuses oversize frames', function ()
{
    assert.throws(function () { frames.encode({ p: new Array(frames.MAX_FRAME + 1).join('a') }); });
});

// ---- authentication, using the production predicate/frames ----

// Mirrors the adapters: first frame must authenticate; anything else rejects the candidate.
function candidate(token, channel)
{
    var s = { authed: false, rejected: false, app: [], tail: null };
    s.p = frames.create(function (o)
    {
        if (!s.authed)
        {
            if (frames.isAuth(o, token, channel)) { s.authed = true; } else { s.rejected = true; s.p.detach(); }
            return;
        }
        s.app.push(o);
    }, function () { s.rejected = true; });
    return (s);
}

test('valid token authenticates', function ()
{
    var s = candidate(TOKEN, 'child');
    s.p.push(frames.authFrame(TOKEN, 'child'));
    assert.ok(s.authed && !s.rejected);
});

test('wrong token, missing token, non-string token rejected', function ()
{
    var bad = [{ command: 'auth', token: 'ff' + TOKEN.substring(2), channel: 'child' },
        { command: 'auth', channel: 'child' },
        { command: 'auth', token: 12345, channel: 'child' },
        { command: 'auth', token: [TOKEN], channel: 'child' },
        { command: 'auth', token: TOKEN + 'x', channel: 'child' }];
    bad.forEach(function (o)
    {
        var s = candidate(TOKEN, 'child');
        s.p.push(frames.encode(o));
        assert.ok(s.rejected && !s.authed, JSON.stringify(o));
    });
});

test('wrong channel rejected (primary vs control)', function ()
{
    var s = candidate(TOKEN, 'control');
    s.p.push(frames.authFrame(TOKEN, 'primary'));
    assert.ok(s.rejected && !s.authed);
    assert.ok(!frames.isAuth({ command: 'auth', token: TOKEN }, TOKEN, 'primary'));
});

test('command before auth rejected and not dispatched', function ()
{
    var s = candidate(TOKEN, 'child');
    s.p.push(frames.encode({ command: 'message', value: 'hi' }));
    assert.ok(s.rejected && !s.authed);
    assert.strictEqual(s.app.length, 0);
});

test('auth split across chunks', function ()
{
    var s = candidate(TOKEN, 'child'), f = frames.authFrame(TOKEN, 'child');
    s.p.push(f.slice(0, 2));
    s.p.push(f.slice(2, 20));
    assert.ok(!s.authed);
    s.p.push(f.slice(20));
    assert.ok(s.authed);
});

test('coalesced auth plus next frame', function ()
{
    var s = candidate(TOKEN, 'child');
    s.p.push(Buffer.concat([frames.authFrame(TOKEN, 'child'), frames.encode({ command: 'message', value: 1 })]));
    assert.ok(s.authed);
    assert.deepStrictEqual(s.app, [{ command: 'message', value: 1 }]);
});

test('launch plus raw tail from one data event (dispatcher child)', function ()
{
    var st = { launched: false, raw: [] }, p;
    p = frames.create(function (o)
    {
        if (o.command == 'launch') { st.launched = true; var t = p.detach(); if (t.length) { st.raw.push(t); } }
    }, function () { });
    p.push(Buffer.concat([frames.encode({ command: 'launch' }), Buffer.from('RAW-1')]));
    // later data is not routed to the parser by the adapter; parser must ignore it if it is
    p.push(Buffer.from('RAW-2'));
    assert.ok(st.launched);
    assert.strictEqual(Buffer.concat(st.raw).toString(), 'RAW-1');
});

// ---- proxy-helper log redaction ----

test('proxy-helper logs no credentials but returns the original URL', function ()
{
    var logs = [];
    var user = 'synthuser', pass = 'synthpass';
    var mods = {
        fs: { existsSync: function (p) { return (p == '/usr/bin/gsettings'); } },
        'user-sessions': { Self: function () { return (1000); } },
        'linux-gnome-helpers': { getProxySettings: function () { return ({ mode: 'manual', authEnabled: true, username: user, password: pass, host: 'proxy.example', port: 3128 }); } }
    };
    var sandbox = {
        module: { exports: {} },
        process: { platform: 'linux', env: {} },
        console: { info1: function (s) { logs.push(String(s)); }, log: function () { }, info2: function () { } },
        require: function (n) { if (mods[n]) { return (mods[n]); } throw new Error('unexpected require ' + n); }
    };
    sandbox.exports = sandbox.module.exports;
    vm.createContext(sandbox);
    vm.runInContext('process.argv = [];', sandbox);   // created in the sandbox realm so the module's Array.prototype helpers apply
    vm.runInContext(fs.readFileSync(path.join(__dirname, '..', 'modules', 'proxy-helper.js'), 'utf8'), sandbox);
    var url = sandbox.module.exports.getProxy();
    assert.strictEqual(url, 'http://' + user + ':' + pass + '@proxy.example:3128');
    assert.ok(logs.some(function (l) { return (l.indexOf('FOUND') >= 0); }));
    logs.forEach(function (l) { assert.ok(l.indexOf(user) < 0 && l.indexOf(pass) < 0, l); });
});
