'use strict';
// Pure collector tests only. Never import test/self-test.js or modules/agent-selftest.js here:
// they need the Duktape agent runtime.
const test = require('node:test');
const assert = require('node:assert/strict');
const createResults = require('./selftest-results.js');

test('empty collector maps to exit code 0', function ()
{
    assert.deepEqual(createResults().summary(), { results: [], total: 0, passed: 0, failures: 0, exitCode: 0 });
});

test('one pass', function ()
{
    const r = createResults();
    r.record('a', true);
    const s = r.summary();
    assert.deepEqual(s.results, [{ name: 'a', ok: true, detail: '' }]);
    assert.equal(s.total, 1); assert.equal(s.passed, 1); assert.equal(s.failures, 0); assert.equal(s.exitCode, 0);
});

test('one failure', function ()
{
    const r = createResults();
    r.record('a', false, 'boom');
    const s = r.summary();
    assert.deepEqual(s.results, [{ name: 'a', ok: false, detail: 'boom' }]);
    assert.equal(s.failures, 1); assert.equal(s.passed, 0); assert.equal(s.exitCode, 1);
});

test('mixed outcomes keep order', function ()
{
    const r = createResults();
    r.record('a', true); r.record('b', false, 'x'); r.record('c', true);
    const s = r.summary();
    assert.deepEqual(s.results.map(function (x) { return x.name; }), ['a', 'b', 'c']);
    assert.equal(s.total, 3); assert.equal(s.passed, 2); assert.equal(s.failures, 1); assert.equal(s.exitCode, 1);
});

test('failure followed by pass stays failed', function ()
{
    const r = createResults();
    r.record('a', false, 'x'); r.record('b', true);
    assert.equal(r.summary().exitCode, 1);
});

test('collectors are independent', function ()
{
    const a = createResults(), b = createResults();
    a.record('a', false, 'x');
    assert.equal(b.summary().total, 0);
    assert.equal(b.summary().exitCode, 0);
    assert.equal(a.summary().exitCode, 1);
});

test('summary is a snapshot', function ()
{
    const r = createResults();
    r.record('a', true);
    const s = r.summary();
    const json = JSON.stringify(s);
    r.record('b', false, 'late');
    s.results[0].ok = false;
    assert.equal(JSON.stringify(r.summary().results[0]), JSON.stringify({ name: 'a', ok: true, detail: '' }));
    assert.equal(s.total, 1);
    assert.equal(json, JSON.stringify({ results: [{ name: 'a', ok: true, detail: '' }], total: 1, passed: 1, failures: 0, exitCode: 0 }));
});

test('detail is a string and survives JSON round trip', function ()
{
    const r = createResults();
    r.record('a', false, 'quote " newline \n unicode \u00e9');
    r.record('b', true, 42);
    r.record('c', true, null);
    r.record('d', 'yes', undefined);
    const s = JSON.parse(JSON.stringify(r.summary()));
    assert.equal(s.results[0].detail, 'quote " newline \n unicode \u00e9');
    assert.equal(s.results[1].detail, '42');
    assert.equal(s.results[2].detail, '');
    assert.equal(s.results[3].ok, false); // only Boolean true passes
    assert.equal(s.exitCode, 1);
});

test('exit code is exactly 0 or 1', function ()
{
    const r = createResults();
    for (let i = 0; i < 5; ++i) { r.record('f' + i, false); }
    assert.equal(r.summary().exitCode, 1);
    assert.equal(r.summary().failures, 5);
});

test('parseJsonPath', function ()
{
    const p = createResults.parseJsonPath;
    assert.deepEqual(p(['MeshAgent', 'x.js']), { path: null, error: null });
    assert.deepEqual(p(['a', '--json', '/tmp/r.json', '--Digest']), { path: '/tmp/r.json', error: null });
    assert.deepEqual(p(['--json=/tmp/r.json']), { path: '/tmp/r.json', error: null });
    assert.deepEqual(p(['--json="/tmp/r r.json"']), { path: '/tmp/r r.json', error: null });
    assert.equal(p(['--json']).error, '--json requires a file path');
    assert.equal(p(['--json', '']).path, null);
    assert.equal(p(['--json', '--Digest']).error, '--json requires a file path');
    assert.equal(p(['--json=']).error, '--json requires a file path');
});
