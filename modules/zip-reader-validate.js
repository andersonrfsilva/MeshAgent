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

// Pure validation helpers for zip-reader. No native dependencies: every function
// returns an object with an 'error' string on failure, never throws on bad input.
//
// Path containment is lexical only. It does not protect against a symlink that
// already exists in (or is concurrently planted in) the destination tree.

var EOCDR = 101010256;
var CDR = 33639248;
var LFR = 67324752;
var EOCD_SIZE = 22;
var CDR_SIZE = 46;
var LFR_SIZE = 30;
var MAX_TAIL = 65535 + EOCD_SIZE;

function sepOf(win) { return (win ? '\\' : '/'); }

//
// Validate a ZIP entry name. Returns { segments: [...], dir: bool } or { error: '...' }
//
function normalizeName(name, win)
{
    var s, segs, i, last;
    if (typeof (name) != 'string' || name.length == 0) { return ({ error: 'Invalid entry name: empty' }); }
    if (name.indexOf('\0') >= 0) { return ({ error: 'Invalid entry name: NUL' }); }
    if (win)
    {
        s = name.split('/').join('\\');
        if (s.indexOf(':') >= 0) { return ({ error: 'Invalid entry name: drive or stream: ' + name }); }
        if (s.charAt(0) == '\\') { return ({ error: 'Invalid entry name: absolute or UNC: ' + name }); }
    }
    else
    {
        s = name;
        if (s.indexOf('\\') >= 0) { return ({ error: 'Invalid entry name: backslash: ' + name }); }
        if (s.charAt(0) == '/') { return ({ error: 'Invalid entry name: absolute: ' + name }); }
        if (/^[A-Za-z]:/.test(s)) { return ({ error: 'Invalid entry name: drive: ' + name }); }
    }
    segs = s.split(sepOf(win));
    var dir = false;
    if (segs[segs.length - 1] == '') { dir = true; segs.pop(); }
    if (segs.length == 0) { return ({ error: 'Invalid entry name: empty filename' }); }
    last = segs.length - 1;
    for (i = 0; i < segs.length; ++i)
    {
        if (segs[i] == '') { return ({ error: 'Invalid entry name: empty segment: ' + name }); }
        if (segs[i] == '..') { return ({ error: 'Invalid entry name: traversal: ' + name }); }
        if (segs[i] == '.' && i == last) { return ({ error: 'Invalid entry name: empty filename' }); }
        // Windows silently strips trailing dots/spaces, so '.. ' would become '..'
        if (win && segs[i] != '.' && /[. ]$/.test(segs[i])) { return ({ error: 'Invalid entry name: trailing dot or space: ' + name }); }
    }
    return ({ segments: segs, dir: dir });
}

function validateName(name, win)
{
    var r = normalizeName(name, win);
    return (r.error ? r.error : null);
}

//
// Make the destination folder absolute (once) and remove one trailing separator.
//
function resolveBase(dest, cwd, win)
{
    var sep = sepOf(win);
    if (win)
    {
        dest = dest.split('/').join('\\');
        if (dest.indexOf(':\\') < 0 && dest.indexOf('\\\\') != 0) { dest = cwd + sep + dest; }
    }
    else
    {
        if (dest.charAt(0) != '/') { dest = cwd + sep + dest; }
    }
    if (dest.length > 0 && dest.charAt(dest.length - 1) == sep) { dest = dest.substring(0, dest.length - 1); }
    return (dest);
}

//
// Join a validated entry name onto the base folder, and prove the result is a child of base
// using a segment boundary. Returns { path, dir } or { error }.
//
function joinPath(base, name, win)
{
    var n = normalizeName(name, win);
    if (n.error) { return (n); }
    var sep = sepOf(win);
    var b = base;
    if (b.length > 0 && b.charAt(b.length - 1) == sep) { b = b.substring(0, b.length - 1); }
    var prefix = b + sep;
    var dest = prefix + n.segments.join(sep);
    if (dest.length <= prefix.length || dest.substring(0, prefix.length) != prefix) { return ({ error: 'Invalid entry name: escapes destination: ' + name }); }
    return ({ path: dest, dir: n.dir });
}

//
// Locate and validate the End Of Central Directory record.
// tail: the last min(fileSize, 65557) bytes of the archive.
// Returns { offset, size, count, eocdOffset } or { error }.
//
function parseEocd(tail, fileSize)
{
    var i, comLen, disk, cdDisk, countDisk, count, size, offset, abs;
    if (fileSize < EOCD_SIZE) { return ({ error: 'Parse Error: file too small' }); }
    if (tail.length > fileSize || tail.length > MAX_TAIL) { return ({ error: 'Parse Error: invalid tail' }); }
    for (i = tail.length - EOCD_SIZE; i >= 0; --i)
    {
        if (tail.readUInt32LE(i) != EOCDR) { continue; }
        comLen = tail.readUInt16LE(i + 20);
        if (i + EOCD_SIZE + comLen != tail.length) { continue; }

        disk = tail.readUInt16LE(i + 4);
        cdDisk = tail.readUInt16LE(i + 6);
        countDisk = tail.readUInt16LE(i + 8);
        count = tail.readUInt16LE(i + 10);
        size = tail.readUInt32LE(i + 12);
        offset = tail.readUInt32LE(i + 16);

        if (disk != 0 || cdDisk != 0 || countDisk != count) { return ({ error: 'Parse Error: multi-disk archives are not supported' }); }
        if (count == 0xFFFF || size == 0xFFFFFFFF || offset == 0xFFFFFFFF) { return ({ error: 'Parse Error: ZIP64 archives are not supported' }); }

        abs = fileSize - tail.length + i;
        if (offset > fileSize || size > fileSize - offset) { return ({ error: 'Parse Error: central directory out of range' }); }
        if (offset + size > abs) { return ({ error: 'Parse Error: central directory overlaps end record' }); }
        return ({ offset: offset, size: size, count: count, eocdOffset: abs });
    }
    return ({ error: 'Parse Error: end of central directory not found' });
}

//
// Parse the central directory. buffer holds exactly the directory bytes.
// Returns { entries: [ { name, compressedSize, uncompressedSize, offset, compression, crc } ] } or { error }.
// Only entries with a non-zero CRC are listed (directories and empty files are skipped, as before).
//
function parseCentral(buffer, count, fileSize)
{
    var entries = [];
    var pos = 0, consumed = 0, remaining, nameLength, efLength, comLength, total, offset;
    while (pos < buffer.length)
    {
        remaining = buffer.length - pos;
        if (remaining < CDR_SIZE) { return ({ error: 'Parse Error: truncated central directory record' }); }
        if (buffer.readUInt32LE(pos) != CDR) { return ({ error: 'Parse Error' }); }
        nameLength = buffer.readUInt16LE(pos + 28);
        efLength = buffer.readUInt16LE(pos + 30);
        comLength = buffer.readUInt16LE(pos + 32);
        total = CDR_SIZE + nameLength + efLength + comLength;
        if (total > remaining) { return ({ error: 'Parse Error: central directory record exceeds directory' }); }
        offset = buffer.readUInt32LE(pos + 42);
        if (offset > fileSize - LFR_SIZE) { return ({ error: 'Parse Error: local header offset out of range' }); }
        if (buffer.readUInt32LE(pos + 16) != 0)
        {
            var name = buffer.slice(pos + CDR_SIZE, pos + CDR_SIZE + nameLength).toString();
            entries.push({
                name: name,
                compressedSize: buffer.readUInt32LE(pos + 20),
                uncompressedSize: buffer.readUInt32LE(pos + 24),
                offset: offset,
                compression: buffer.readUInt16LE(pos + 10),
                crc: buffer.readUInt32LE(pos + 16)
            });
        }
        pos += total;
        ++consumed;
    }
    if (consumed != count) { return ({ error: 'Parse Error: entry count mismatch' }); }
    return ({ entries: entries });
}

//
// Validate a local file header (bytesRead bytes in buffer) and that the entry data fits in the archive.
// info: { offset, compressedSize }. Returns { dataOffset, crc } or { error }.
//
function checkLocalHeader(buffer, bytesRead, info, fileSize)
{
    if (bytesRead != LFR_SIZE || buffer.length < LFR_SIZE) { return ({ error: 'Parse Error: truncated local header' }); }
    if (buffer.readUInt32LE(0) != LFR) { return ({ error: 'Parse Error: bad local header signature' }); }
    if (info.offset > fileSize - LFR_SIZE) { return ({ error: 'Parse Error: local header out of range' }); }
    var dataOffset = info.offset + LFR_SIZE + buffer.readUInt16LE(26) + buffer.readUInt16LE(28);
    if (dataOffset > fileSize || info.compressedSize > fileSize - dataOffset) { return ({ error: 'Parse Error: entry data out of range' }); }
    return ({ dataOffset: dataOffset, crc: buffer.readUInt32LE(14) });
}

module.exports =
    {
        MAX_TAIL: MAX_TAIL,
        validateName: validateName,
        resolveBase: resolveBase,
        joinPath: joinPath,
        parseEocd: parseEocd,
        parseCentral: parseCentral,
        checkLocalHeader: checkLocalHeader
    };
