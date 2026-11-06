var net = require('net');
var fs = require('fs');
var mode = process.env.MA032_CASE || 'end';
var count = mode === 'sequential' ? 100 : 1;
var seen = 0;
var errors = 0;
var path = process.platform === 'win32' ? '\\\\.\\pipe\\ma-032-end-' + process.pid : '/tmp/ma-032.sock';
var deadline = setTimeout(function () { fail('Timeout'); }, 15000);
function cleanup() {
    clearTimeout(deadline);
    if (process.platform !== 'win32' && fs.existsSync(path)) { fs.unlinkSync(path); }
}
function fail(error) {
    console.log('FAIL=' + error);
    cleanup();
    process._exit(1);
}
process.on('uncaughtException', function (error) {
    if (mode === 'throw' && String(error).indexOf('ma-032-expected') >= 0 && ++errors === 1) {
        console.log('EXPECTED_EXCEPTION');
    } else { fail(error); }
});
var server = net.createServer(function (c) {
    c.end();
    if (mode === 'double') { c.end(); }
    console.log('END_RETURNED');
    ++seen;
    if (mode === 'close') { server.close(); }
    if (seen === count) {
        setTimeout(function () {
            if (mode === 'throw' && errors !== 1) { fail('Expected one exception'); }
            if (mode !== 'close') { server.close(); }
            setTimeout(function () { cleanup(); process._exit(0); }, 100);
        }, 300);
    }
    if (mode === 'throw') { throw new Error('ma-032-expected'); }
});
server.maxConnections = Number(process.env.MA032_MAX || 1);
server.on('error', fail);
function announce() { console.log('PATH=' + path); console.log('LISTENING'); }
server.on('listening', announce);
server.listen({ path: path, writableAll: true });
// The Windows named-pipe listen path never emits 'listening'; the pipe exists once listen() returns.
if (process.platform === 'win32') { announce(); }
