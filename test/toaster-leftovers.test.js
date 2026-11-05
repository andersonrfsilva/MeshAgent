var test = require('node:test');
var assert = require('node:assert/strict');
var vm = require('node:vm');
var source = require('node:fs').readFileSync(require('node:path').join(__dirname, '../modules/toaster.js'), 'utf8');

test('Linux helpers pass literal argv and parse service files without a shell', function () {
    var calls = [], output = 'app: /usr/bin/app /usr/share/man/app.1';
    var missing = false;
    var name = 'org.example.[x];"$(touch nope)';
    var dbus = {};
    var context = {
        process: { platform: 'linux' }, module: { exports: {} },
        require: function (id) {
            if (id === 'promise') { return function () {}; }
            if (id === 'linux-dbus') { return dbus; }
            if (id === 'child_process') {
                return { execFile: function (path, args) {
                    calls.push([path, Array.from(args)]);
                    var stdout = { on: function (event, callback) { this.callback = callback; } };
                    return { stdout: stdout, waitExit: function () { stdout.callback.call(stdout, output); } };
                } };
            }
            if (id === 'fs') {
                return {
                    readdirSync: function () { if (missing) { throw Error('missing'); } return ['bad.service', 'good.service', 'ignored.txt']; },
                    readFileSync: function (path) {
                        if (/bad.service$/.test(path)) { throw Error('unreadable'); }
                        return 'Name=' + name + '\nOther=literal\n';
                    }
                };
            }
            throw Error('Unexpected dependency: ' + id);
        }
    };
    vm.createContext(context);
    vm.runInContext(source, context);
    assert.equal(context.findPath(name), '/usr/bin/app');
    assert.deepEqual(calls, [['/usr/bin/whereis', ['whereis', name]]]);
    output = 'app:';
    assert.equal(context.findPath('app'), null);
    var count = calls.length;
    assert.equal(dbus.hasService(name), true);
    assert.equal(dbus.hasService('org.example.x'), false);
    assert.equal(dbus.hasService('absent'), false);
    missing = true;
    assert.equal(dbus.hasService(name), false);
    assert.equal(calls.length, count);
});
