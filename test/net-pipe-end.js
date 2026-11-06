var net = require('net');
var fs = require('fs');
var mode = process.env.MA032_CASE || 'end';
var count = mode === 'sequential' ? 100 : 1;
var seen = 0;
var errors = 0;
var settled = 0;
var path = process.platform === 'win32' ? '\\\\.\\pipe\\ma-032-end-' + process.pid : '/tmp/ma-032.sock';
var deadline = setTimeout(function () { fail('Timeout'); }, 30000);
function cleanup() {
    clearTimeout(deadline);
    clearInterval(poller);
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
// The connection callback must contain no timer or other deferred work: the native accept path has to
// survive the synchronous end() on its own, so shutdown is driven from outside the callback.
var server = net.createServer(function (c) {
    c.end();
    if (mode === 'double') { c.end(); }
    console.log('END_RETURNED');
    ++seen;
    if (mode === 'close') { server.close(); }
    if (mode === 'throw') { throw new Error('ma-032-expected'); }
});
var maxConnections = Number(process.env.MA032_MAX || 1);
server.on('error', fail);
function announce() { console.log('PATH=' + path); console.log('LISTENING'); }
server.on('listening', announce);
server.listen({ path: path, writableAll: true, maxConnections: maxConnections });
// The Windows named-pipe listen path never emits 'listening'; the pipe exists once listen() returns.
if (process.platform === 'win32') { announce(); }
// Once every expected connection has been ended, give the chain several later turns, then shut down.
var poller = setInterval(function () {
    if (seen < count) { return; }
    if (++settled < 5) { return; }
    if (mode === 'throw' && errors !== 1) { fail('Expected one exception'); }
    clearInterval(poller);
    if (mode !== 'close') { server.close(); }
    setTimeout(function () { cleanup(); process._exit(0); }, 100);
}, 100);
