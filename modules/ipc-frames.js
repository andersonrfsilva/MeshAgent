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

//
// Framing helpers for the local IPC channels used by child-container and win-dispatcher.
//
// Wire format: unsigned 32-bit little-endian TOTAL frame length (including these four header bytes),
// followed by a UTF-8 JSON payload. Total length must be 4..MAX_FRAME.
//
// This module is plain ES5 and has no runtime dependencies, so that it can run in Duktape and in Node (tests).
//

var MAX_FRAME = 1048576;

//
// Encode an object as one complete frame. Throws if the frame would exceed MAX_FRAME.
//
function encode(obj)
{
    var d = Buffer.from(JSON.stringify(obj));
    if (d.length + 4 > MAX_FRAME) { throw ('IPC frame too large'); }
    var f = Buffer.alloc(d.length + 4);
    f.writeUInt32LE(d.length + 4, 0);
    d.copy(f, 4);
    return (f);
}

//
// Compare two strings without bailing out at the first difference
//
function sameString(a, b)
{
    var i, r;
    if (typeof (a) != 'string' || typeof (b) != 'string' || a.length != b.length) { return (false); }
    for (r = 0, i = 0; i < a.length; ++i) { r |= (a.charCodeAt(i) ^ b.charCodeAt(i)); }
    return (r === 0);
}

//
// True only if frame is the authentication frame for this token and channel
//
function isAuth(frame, token, channel)
{
    return (frame != null && typeof (frame) == 'object' && frame.command === 'auth' && frame.channel === channel && sameString(frame.token, token));
}

//
// Build the authentication frame the connecting side sends first
//
function authFrame(token, channel)
{
    return (encode({ command: 'auth', token: token, channel: channel }));
}

//
// Incremental frame decoder.
//
//  onFrame(obj)    Called once per complete, valid JSON frame, in order.
//  onError(msg)    Called at most once, on an invalid length or invalid JSON. After that, push() is ignored
//                  and all retained data is released. The caller closes only the offending socket.
//
// push(buffer)     Feed received bytes. Chunks may split or coalesce frames arbitrarily.
// detach()         Stop interpreting frames and return ownership of every byte not yet consumed
//                  (the rest of the chunk being processed, if called from within onFrame) as a Buffer.
//                  The caller MUST treat the returned bytes as raw stream data. Bytes are returned exactly
//                  once: a second detach() returns an empty Buffer, and push() is ignored after detach().
//
// Retained data is bounded by one header plus one frame body (at most MAX_FRAME bytes).
//
function create(onFrame, onError)
{
    var hdr = Buffer.alloc(4), hdrLen = 0;
    var body = null, bodyLen = 0, bodyFill = 0;
    var state = 0;          // 0 = active, 1 = failed, 2 = detached
    var cur = null, off = 0;

    function fail(msg)
    {
        if (state != 0) { return; }
        state = 1;
        body = null; cur = null; hdrLen = 0;
        if (onError) { onError(msg); }
    }

    return ({
        push: function push(chunk)
        {
            var n, len, frame, obj;
            if (state != 0 || chunk == null || chunk.length == 0) { return; }
            cur = chunk; off = 0;
            while (state == 0 && off < cur.length)
            {
                if (body == null)
                {
                    while (hdrLen < 4 && off < cur.length) { hdr[hdrLen++] = cur[off++]; }
                    if (hdrLen < 4) { break; }
                    len = hdr.readUInt32LE(0);
                    if (len < 4 || len > MAX_FRAME) { fail('invalid frame length'); return; }
                    hdrLen = 0;
                    bodyLen = len - 4; bodyFill = 0;
                    body = Buffer.alloc(bodyLen);
                }
                n = Math.min(bodyLen - bodyFill, cur.length - off);
                if (n > 0) { cur.copy(body, bodyFill, off, off + n); bodyFill += n; off += n; }
                if (bodyFill < bodyLen) { break; }
                frame = body; body = null;
                try { obj = JSON.parse(frame.toString()); } catch (e) { fail('invalid JSON'); return; }
                onFrame(obj);   // 'off' already points past this frame, so detach() sees only the remainder
            }
            if (state == 0) { cur = null; }
        },
        detach: function detach()
        {
            var tail;
            if (state != 0) { return (Buffer.alloc(0)); }
            state = 2;
            tail = cur != null ? cur.slice(off) : Buffer.alloc(0);
            if (body != null) { tail = Buffer.concat([hdr, body.slice(0, bodyFill), tail]); }
            else if (hdrLen > 0) { tail = Buffer.concat([hdr.slice(0, hdrLen), tail]); }
            body = null; cur = null; hdrLen = 0;
            return (tail);
        }
    });
}

module.exports = { MAX_FRAME: MAX_FRAME, create: create, encode: encode, isAuth: isAuth, authFrame: authFrame };
