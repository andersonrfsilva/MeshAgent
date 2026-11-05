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
var duplex = require('stream').Duplex;
var zv = require('zip-reader-validate');

//
// Extraction is lexically contained: entry names are validated by zip-reader-validate before
// any filesystem side effect. This does not defend against a symlink that already exists in
// (or is planted concurrently into) the destination tree; extract into a fresh, trusted folder.
//

function checkFolderPath(dest)
{
    var sep = (process.platform == 'win32' ? '\\' : '/');
    var tokens = dest.split(sep);

    var base = tokens.shift();
    while(tokens.length > 1)
    {
        base += (sep + tokens.shift());
        if(!require('fs').existsSync(base))
        {
            require('fs').mkdirSync(base);
        }
    }
}

// Single failure path for extraction: stop the active streams, close the source, reject once.
function extractFail(p, err)
{
    if (p._settled) { return; }
    p._settled = true;
    try { if (p._stream && p._output && p._stream.unpipe) { p._stream.unpipe(p._output); } } catch (x) { }
    try { if (p._output && p._output.destroy) { p._output.destroy(); } } catch (x) { }
    try { p.source.close(); } catch (x) { }
    p._rej(err);
}

function extractNext(p)
{
    if (p._settled) { return; }
    if (p.pending.length == 0)
    {
        p._settled = true;
        try { p.source.close(); } catch (x) { }
        p._res();
        return;
    }
    var next = p.pending.pop();
    var dest = next.dest;
    console.info1('Extracting: ' + dest);
    try
    {
        checkFolderPath(dest);
        p._stream = p.source.getStream(next.name);
        p._stream.on('error', function (e) { extractFail(p, e); });
        p._output = require('fs').createWriteStream(dest, { flags: 'wb' });
        p._output.name = next.name;
        p._output.promise = p;
        p._output.on('error', function (e) { extractFail(p, e); });
        p._output.on('close', function ()
        {
            if (p._settled) { return; }
            if (p._stream.crc != p.source.crc(this.name))
            {
                extractFail(p, 'CRC Check failed');
                return;
            }
            extractNext(p);
        });
        p._stream.pipe(p._output);
    }
    catch (e)
    {
        extractFail(p, e);
    }
}

function zippedObject(table, fd, fileSize, owned)
{
    this._ObjectID = 'zip-reader.zippedObject';
    this._table = table;
    this._FD = fd;
    this._fileSize = fileSize;
    this._owned = owned;
    this._closed = false;
    Object.defineProperty(this, 'files', {
        get: function ()
        {
            var ret = [];
            var i;
            for(i in this._table)
            {
                ret.push(this._table[i].name);
            }
            return (ret);
        }
    });
    this.crc = function crc(name)
    {
        return (this._table[name].crc);
    };
    this.getStream = function getStream(name)
    {
        if (this._table == null) { throw ('closed'); }
        var info = this._table[name];
        if (!info) { throw ('not found'); }

        var ret;
        var zo = this;
        var fd = this._FD;
        var fileSize = this._fileSize;
        var failed = false;
        var pos = 0;

        if (info.compression == 0)
        {
            console.info1('No Compression!');
            ret = new duplex(
            {
                write: function (chunk, flush)
                {
                    console.info1('Pass/Thru: ' + chunk.length + ' bytes');
                    this.crc = crc32(chunk, this.crc);
                    if(this._pushOK)
                    {
                        this._pushOK = this.push(chunk);
                        if (this._pushOK)
                        {
                            flush();
                            this._flush = null;
                        }
                        else
                        {
                            this._flush = flush;
                        }
                    }
                    else
                    {
                        this._pendingData.push(chunk);
                        this._flush = flush;
                    }
                },
                final: function (flush)
                {
                    if (this._pushOK)
                    {
                        this.push(null);
                        flush();
                    }
                    else
                    {
                        this._ended = true;
                    }
                },
                read: function (size)
                {
                    this._pushOK = true;
                    while (this._pendingData.length > 0 && (this._pushOK = this.push(this._pendingData.shift())));
                    if (this._pushOK)
                    {
                        if(this._flush)
                        {
                            this._flush(); 
                            this._flush = null;
                        }
                        else
                        {
                            this.emit('drain');
                        }
                    }
                    
                }
            });
            ret.bufferMode = 1;
            ret._pendingData = [];
            ret._pushOK = false;
            ret._ended = false;
            ret._flush = null;
            ret.crc = 0;
            ret.pause();
        }
        else
        {
            ret = require('compressed-stream').createDecompressor({ WBITS: -15 });
        }
        ret._info = info;

        // Report a read/parse failure once, as an 'error' event on the stream
        function fail(e)
        {
            if (failed) { return; }
            failed = true;
            ret.emit('error', e);
        }
        function requestData()
        {
            require('fs').read(fd, { buffer: ret._buffer, length: ret._bytesLeft > 4096 ? 4096 : ret._bytesLeft, position: pos }, readSink);
        }
        function readSink(err, bytesRead, buffer)
        {
            if (failed || zo._closed) { return; }
            try
            {
                console.info2('read ' + bytesRead + ' bytes [ERR: ' + err + ']', ret._bytesLeft);
                if (err) { fail('Read Error: ' + err); return; }
                if (!bytesRead || bytesRead > ret._bytesLeft) { fail('Read Error: unexpected end of data'); return; }
                ret._bytesLeft -= bytesRead;
                pos += bytesRead;
                ret.write(buffer.slice(0, bytesRead), function ()
                {
                    if (failed || zo._closed) { return; }
                    try
                    {
                        // Done Writing, so read the next block
                        if (ret._bytesLeft == 0)
                        {
                            console.info1('DONE Reading This record');
                            ret.end();
                        }
                        else
                        {
                            console.info2('Requesting More Data: ' + ret._bytesLeft, ret._ObjectID);
                            requestData();
                        }
                    }
                    catch (e) { fail(e); }
                });
            }
            catch (e) { fail(e); }
        }
        function localHeaderSink(err, bytesRead, buffer)
        {
            if (failed || zo._closed) { return; }
            try
            {
                if (err) { fail('Read Error: ' + err); return; }
                var h = zv.checkLocalHeader(buffer, bytesRead, info, fileSize);
                if (h.error) { fail(h.error); return; }
                console.info1('General Purpose Flag: ' + buffer.readUInt16LE(6));
                console.info1('Compression Method: ' + buffer.readUInt16LE(8));
                console.info1('FileName Length: ' + buffer.readUInt16LE(26));
                console.info1('Extra Length: ' + buffer.readUInt16LE(28));
                info.uncompressedCRC = h.crc;
                pos = h.dataOffset;
                if (ret._bytesLeft == 0) { ret.end(); return; }
                console.info1('Requesting to read: ' + (ret._bytesLeft > 4096 ? 4096 : ret._bytesLeft) + ' bytes');
                requestData();
            }
            catch (e) { fail(e); }
        }
        ret.once('drain', function ()
        {
            if (failed || zo._closed) { return; }
            try
            {
                this._bytesLeft = this._info.compressedSize;
                this._buffer = Buffer.alloc(4096);
                console.info1('Local Header @ ' + this._info.offset);
                console.info1(' -> Compressed Size = ' + this._bytesLeft);
                require('fs').read(fd, { buffer: Buffer.alloc(30), position: this._info.offset }, localHeaderSink);
            }
            catch (e) { fail(e); }
        });
        return (ret);
    };
    this.extractAll = function extractAll(destFolder)
    {
        var win = (process.platform == 'win32');
        destFolder = zv.resolveBase(destFolder, process.cwd(), win);

        var i, j;
        var ret = new promise(function (res, rej) { this._res = res; this._rej = rej; });
        ret.source = this;
        ret.baseFolder = destFolder;
        ret.pending = [];
        ret._settled = false;
        var files = this.files;
        // Validate every name before creating anything, so a late bad entry cannot cause partial extraction
        for (i in files)
        {
            j = zv.joinPath(destFolder, files[i], win);
            if (j.error) { extractFail(ret, j.error); return (ret); }
            if (!j.dir) { ret.pending.push({ name: files[i], dest: j.path }); }
        }

        extractNext(ret);
        return (ret);
    };
    this._extractAllStreams2 = function _extractAllStreams2(prom)
    {
        if (prom.files.length == 0)
        {
            // finished
            prom._res(prom.results);
            this.close();
            return;
        }
        prom.results.push({ name: prom.files.pop() });
        prom.results.peek().stream = this.getStream(prom.results.peek().name);
        prom.results.peek().stream.ret = prom;
        prom.results.peek().stream.on('error', function (e)
        {
            this.ret.z.close();
            this.ret._rej(e);
        });
        prom.results.peek().stream.on('data', function (c)
        {
            console.info2('DATA: ' + c.length);
            if (this._buf == null)
            {
                this._buf = Buffer.concat([c]);
            }
            else
            {
                this._buf = Buffer.concat([this._buf, c]);
            }
        });
        prom.results.peek().stream.on('end', function ()
        {
            console.info2('End of current stream');
            this.ret.results.peek().buffer = this._buf;
            this.ret.z._extractAllStreams2(this.ret);
        });
    };
    this.extractAllStreams = function extractAllStreams()
    {
        var ret = new promise(function (res, rej) { this._res = res; this._rej = rej; });
        ret.files = this.files;
        ret.results = [];
        ret.z = this;
        this._extractAllStreams2(ret);
        return (ret);
    };
    // Diagnostic only: dumps a local file header to the debug log
    this.readLocalHeader = function readLocalHeader(name)
    {
        var info = this._table[name];
        var fd = this._FD;
        var fileSize = this._fileSize;
        require('fs').read(fd, { buffer: Buffer.alloc(30), position: info.offset }, function (err, bytesRead, buffer)
        {
            if (err) { console.info1('Read Error: ' + err); return; }
            var h = zv.checkLocalHeader(buffer, bytesRead, info, fileSize);
            if (h.error) { console.info1(h.error); return; }
            var filenameLength = buffer.readUInt16LE(26);
            console.info1('Local File Record -> ');
            console.info1('   General Purpose Flag: ' + buffer.readUInt16LE(6));
            console.info1('   CRC-32 of uncompressed data: ' + buffer.readUInt32LE(14));
            console.info1('   Compression Method: ' + buffer.readUInt16LE(8));
            console.info1('   Compressed Size: ' + buffer.readUInt32LE(18));
            console.info1('   Uncompressed Size: ' + buffer.readUInt32LE(22));
            console.info1('   Last Modification Time: ' + buffer.readUInt16LE(10));
            console.info1('   Last Modification Date: ' + buffer.readUInt16LE(12));
            console.info1('   Extra Field Length: ' + buffer.readUInt16LE(28));
            require('fs').read(fd, { buffer: Buffer.alloc(filenameLength), position: info.offset + 30 }, function (e, b, f)
            {
                if (e || !b) { return; }
                console.info1('   File Name: ' + f.toString());
                var sample = info.compressedSize > 10 ? 10 : info.compressedSize;
                if (sample == 0) { return; }
                require('fs').read(fd, { buffer: Buffer.alloc(sample), position: h.dataOffset }, function (e2, b2, f2)
                {
                    if (e2 || !b2) { return; }
                    console.info1('   Compressed Data Sample: ' + f2.toString('hex'));
                });
            });
        });
    };

    // Idempotent. Only a descriptor this object owns is closed; buffer-backed descriptors never reach the OS.
    this.close = function close()
    {
        if (this._closed) { return; }
        this._closed = true;
        var fd = this._FD;
        var owned = this._owned;
        this._FD = null;
        this._owned = false;
        this._table = null;
        if (owned) { require('fs').closeSync(fd); }
    }
    require('events').EventEmitter.call(this);
    this.on('~', function () { this.close(); });
}

function read(path)
{
    var ret = new promise(function (res, rej) { this._res = res; this._rej = rej; });
    var fd = null, owned = false, len = 0, done = false;

    // Single settle-once failure path; closes a descriptor we opened, exactly once
    function fail(err)
    {
        if (done) { return; }
        done = true;
        if (owned)
        {
            owned = false;
            try { require('fs').closeSync(fd); } catch (x) { }
        }
        ret._rej(err);
    }
    // Descriptor ownership moves to the zippedObject, even when the table is empty
    function succeed(table)
    {
        if (done) { return; }
        var z;
        try { z = new zippedObject(table, fd, len, owned); }
        catch (e) { fail(e); return; }
        done = true;
        owned = false;
        ret._res(z);
    }
    function cdr(err, bytesRead, buffer, eocd)
    {
        if (done) { return; }
        try
        {
            if (err) { fail('Read Error: ' + err); return; }
            if (bytesRead != eocd.size) { fail('Parse Error: short read of central directory'); return; }
            var p = zv.parseCentral(buffer.slice(0, bytesRead), eocd.count, len);
            if (p.error) { fail(p.error); return; }
            var table = {}, i;
            for (i = 0; i < p.entries.length; ++i) { table[p.entries[i].name] = p.entries[i]; }
            succeed(table);
        }
        catch (e) { fail(e); }
    }
    function eocdr(err, bytesRead, buffer)
    {
        if (done) { return; }
        try
        {
            if (err) { fail('Read Error: ' + err); return; }
            var tailLength = len < zv.MAX_TAIL ? len : zv.MAX_TAIL;
            if (bytesRead != tailLength) { fail('Parse Error: short read'); return; }
            var eocd = zv.parseEocd(buffer.slice(0, bytesRead), len);
            if (eocd.error) { fail(eocd.error); return; }
            if (eocd.size == 0)
            {
                cdr(null, 0, Buffer.alloc(0), eocd);
                return;
            }
            // eocd.size is bounded by the file size here
            require('fs').read(fd, { buffer: Buffer.alloc(eocd.size), position: eocd.offset }, function (e, b, f) { cdr(e, b, f, eocd); });
        }
        catch (e) { fail(e); }
    }

    try
    {
        if (typeof (path) == 'string')
        {
            if (!require('fs').existsSync(path))
            {
                fail('File not found');
                return (ret);
            }
            len = require('fs').statSync(path).size;
            fd = require('fs').openSync(path, require('fs').constants.O_RDONLY);
            owned = true;
        }
        else
        {
            len = path.length;
            fd = { _ObjectID: 'fs.bufferDescriptor', buffer: path, position: 0 };
        }
        if (len < 22) { fail('Parse Error: file too small'); return (ret); }
        var tail = len < zv.MAX_TAIL ? len : zv.MAX_TAIL;
        require('fs').read(fd, { buffer: Buffer.alloc(tail), position: len - tail }, eocdr);
    }
    catch (e) { fail(e); }
    return(ret);
}

function isZip(path)
{
    if (require('fs').statSync(path).size < 30) { return (false); }
    var fd = require('fs').openSync(path, 'rb');
    var jsFile = Buffer.alloc(4);
    var bytesRead;
    try { bytesRead = require('fs').readSync(fd, jsFile, { position: 0 }); }
    finally { require('fs').closeSync(fd); }

    if (bytesRead == 4 && jsFile[0] == 0x50 && jsFile[1] == 0x4B && jsFile[2] == 0x03 && jsFile[3] == 0x04)
    {
        return (true);
    }
    return (false);
}

module.exports = { read: read, isZip: isZip };
