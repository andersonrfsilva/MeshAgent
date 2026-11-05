var test = require('node:test');
var assert = require('assert');
var buildNotifyArgs = require('../modules/toaster-notify-args.js').buildNotifyArgs;

var cases = [
    ['Hello', 'World'],
    ['', ''],
    ['Olá \u2603 日本', 'café \ud83d\ude00'],
    ["it's", "can't"],
    ['say "hi"', '"quoted"'],
    ['a; rm -rf /', 'b ; c'],
    ['line1\nline2', 'x\r\ny'],
    ['$HOME', '${PATH} $(id)'],
    ['`id`', 'a`b`c'],
    ['--title', '--caption']
];

cases.forEach(function (c)
{
    test('literal argv: ' + JSON.stringify(c), function ()
    {
        assert.deepStrictEqual(buildNotifyArgs(c[0], c[1]), ['notify-send', '--', c[0], c[1]]);
    });
});
