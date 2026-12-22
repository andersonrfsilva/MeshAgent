// The child exits while the loop thread is still busy with its first output, so the next ReadFile fails at once
// (ERROR_BROKEN_PIPE) instead of going pending. waitExit() then frees the pipe and must not wait for that read.
var cp = require('child_process');
var children = parseInt(process.env['PIPE_EXIT_CHILDREN']), delay = parseInt(process.env['PIPE_EXIT_DELAY']);
for (var i = 0; i < children; ++i) {
    var output = '';
    var child = cp.execFile(process.env['windir'] + '\\System32\\cmd.exe', ['cmd', '/c', 'echo hello']);
    child.stdout.on('data', function (chunk) {
        output += chunk.toString();
        var start = Date.now();
        while (Date.now() - start < delay) { }
    });
    child.stderr.on('data', function () { });
    child.waitExit();
    if (output.trim() != 'hello') { console.log('FAIL=' + i + ' [' + output + ']'); process.exit(1); }
}
console.log('PIPE_EXIT PASS ' + children);
process.exit(0);
