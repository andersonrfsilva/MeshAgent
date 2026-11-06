/*
Copyright 2020 Intel Corporation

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

var promise = require('promise');

function filesearch()
{
    this._ObjectID = 'fileSearch';
    switch (process.platform)
    {
        case 'win32':
            this.find = function find(root, criteria)
            {
                var ret = new promise(function (res, rej) { this._res = res; this._rej = rej; });
                require('events').EventEmitter.call(ret, true)
                    .createEvent('result')
                    .createEvent('end');
                ret.server = require('net').createServer();
                ret.server.promise = ret;
                ret._clientpath = 'mesh-' + require('uuid/v4')();
                ret.path = '\\\\.\\pipe\\' + ret._clientpath;
                try { ret.server.listen({ path: ret.path }); } catch (e) { throw ('SearchError: Cannot create connection'); }
                ret.server.on('connection', function (c)
                {
                    console.info1('Powershell Search Client connected...');
                    c.str = '';
                    this._connection = c;
                    c.parent = this;
                    c.on('end', function ()
                    {
                        var last = this.str.trim();
                        if (last != '') { this.parent.promise.emit('result', last); }
                        console.info1('Powershell Search Client disconnected');
                        this.end(); 
                        this.parent._connection = null;
                        this.parent.close();
                        this.parent.promise.emit('end');
                        this.parent.promise._res();
                    });
                    c.on('data', function (chunk)
                    {
                        this.str += chunk.toString();
                        var lines = this.str.split('\r\n');
                        while (lines.length > 1)
                        {
                            this.parent.promise.emit('result', lines.shift());
                        }
                        this.str = lines[0];
                    });
                });

                function literal(value) { return "'" + String(value).split("'").join("''") + "'"; }
                var patterns = Array.isArray(criteria) ? criteria : [criteria];
                var script = "$ErrorActionPreference='Stop'; $pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', " + literal(ret._clientpath) + ", 3); " +
                    "$pipe.Connect(10000); $sw = New-Object System.IO.StreamWriter($pipe); try { " +
                    "Get-ChildItem -LiteralPath " + literal(root) + " -Include @(" + patterns.map(literal).join(',') + ") -File -Recurse -ErrorAction SilentlyContinue | " +
                    "ForEach-Object { $sw.WriteLine($_.FullName); $sw.Flush(); } } finally { $sw.Dispose(); $pipe.Dispose(); }";
                ret.fail = function (error)
                {
                    if (this.server._connection) { this.server._connection.destroy(); this.server._connection = null; }
                    this.server.close();
                    this._rej(error);
                };
                try
                {
                    var encoded = Buffer.alloc(script.length * 2);
                    for (var i = 0; i < script.length; ++i) { encoded.writeUInt16LE(script.charCodeAt(i), i * 2); }
                    ret.child = require('child_process').execFile(process.env['windir'] + '\\System32\\WindowsPowerShell\\v1.0\\powershell.exe',
                        ['powershell', '-NoProfile', '-NonInteractive', '-EncodedCommand', encoded.toString('base64')]);
                    if (!ret.child) { throw new Error('SearchError: Cannot start PowerShell'); }
                    ret.child.parent = ret;
                    ret.child.stdout.on('data', function () { });
                    ret.child.stderr.on('data', function () { });
                    ret.child.on('error', function (error) { this.parent.fail(error); });
                    ret.child.on('exit', function (code)
                    {
                        if (code != 0) { this.parent.fail('SearchError: PowerShell exited with ' + code); }
                    });
                }
                catch (error) { ret.fail(error); }

                ret.cancel = function cancel()
                {
                    if (this.child) { this.child.kill(); }
                    this.fail('Search cancelled');
                }
                return (ret);
            };
            break;
        default:
            this.find = function find(root, criteria)
            {
                var ret = new promise(function (res, rej) { this._res = res; this._rej = rej; });
                require('events').EventEmitter.call(ret, true)
                    .createEvent('result')
                    .createEvent('end');
                var searchArgs = ['find', root];
                if(process.platform == 'linux') 
                {
                    searchArgs.push('-type');
                    searchArgs.push('f');
                    searchArgs.push('(');
                }
                if (Array.isArray(criteria))
                {
                    searchArgs.push('-name');
                    searchArgs.push(criteria.shift());

                    while(criteria.length>0)
                    {
                        searchArgs.push('-o');
                        searchArgs.push('-name');
                        searchArgs.push(criteria.shift());
                    }
                }
                else
                {
                    searchArgs.push('-name');
                    searchArgs.push(criteria);
                }
                if (process.platform == 'linux') { searchArgs.push(')'); }
                ret.child = require('child_process').execFile('/usr/bin/find', searchArgs);
                if (ret.child == null)
                {
                    ret._res();
                    return (ret);
                }
                ret.child.stdout.str = ''; ret.child.stdout.p = ret;
                ret.child.stdout.on('data', function (c)
                {
                    this.str += c.toString();
                    var lines = this.str.split('\n');
                    while (lines.length > 1)
                    {
                        this.p.emit('result', lines.shift());
                    }
                    this.str = lines.pop();
                });
                ret.child.stderr.on('data', function (c) { });
                ret.child.on('exit', function (c)
                {
                    if (this.stdout.str.trim() != '') { this.stdout.p.emit('result', this.stdout.str.trim()); }
                    this.stdout.p.emit('end');
                    this.stdout.p._res();
                });
                ret.cancel = function cancel()
                {
                    this.child.kill();
                }
                return (ret);
            };
            break;
    }
}

module.exports = new filesearch();