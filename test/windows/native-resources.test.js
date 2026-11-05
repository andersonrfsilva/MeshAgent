'use strict';

var fs = require('fs');
function assert(value, message)
{
    if (!value) { throw new Error(message); }
}
function loadModule(name, dependencies)
{
    var module = { exports: {} };
    var source = fs.readFileSync((exports.sourceDirectory || 'modules') + '/' + name + '.js').toString();
    var localRequire = function (key)
    {
        if (Object.prototype.hasOwnProperty.call(dependencies, key)) { return dependencies[key]; }
        return require(key);
    };
    new Function('require', 'module', 'exports', 'console', 'Date', source)(localRequire, module, module.exports,
        { info1: function () {} }, dependencies.Date || Date);
    return module.exports;
}

exports.tasks = function ()
{
    function scenario(failAt, operation)
    {
        var acquired = [], released = [], calls = 0, finalizer;
        function acquire()
        {
            var value = { Val: acquired.length + 1, live: true };
            acquired.push(value);
            return value;
        }
        function call()
        {
            ++calls;
            return calls === failAt;
        }
        var com = {
            IID_IUnknown: {},
            CLSIDFromString: function (value) { return value; },
            IIDFromString: function (value) { return value; },
            createInstance: function ()
            {
                if (call()) { throw new Error('injected createInstance'); }
                return acquire();
            },
            marshalFunctions: function (pointer, names)
            {
                assert(pointer.live, 'marshaling released interface');
                var result = {};
                names.forEach(function (name)
                {
                    result[name] = function (self)
                    {
                        assert(self.live, name + ' after Release');
                        if (name === 'Release')
                        {
                            self.live = false;
                            released.push(self);
                            return { Val: 0 };
                        }
                        if (call()) { return { Val: -1 }; }
                        if (['GetFolder', 'NewTask', 'get_RegistrationInfo', 'get_Principal', 'get_Settings',
                            'get_Triggers', 'Create', 'QueryInterface', 'get_Actions', 'RegisterTaskDefinition',
                            'GetTask', 'Run'].indexOf(name) >= 0)
                        {
                            arguments[arguments.length - 1].value = acquire();
                        }
                        return { Val: 0 };
                    };
                });
                return result;
            }
        };
        var gm = {
            PointerSize: 8,
            CreatePointer: function ()
            {
                return { value: { Val: 0 }, Deref: function () { return this.value; } };
            },
            CreateVariable: function () { return {}; },
            CreateNativeProxy: function () { return { CreateMethod: function () {} }; }
        };
        var tasks = loadModule('win-tasks', {
            '_GenericMarshal': gm,
            'win-com': com,
            'events': { EventEmitter: function ()
            {
                this.once = function (name, callback) { finalizer = callback; };
            } }
        });
        var failed = false, task;
        try
        {
            if (operation === 'add')
            {
                tasks.addTask({ name: 'mock', user: 'SYSTEM', execPath: 'cmd.exe', arguments: ['/c', 'exit', '0'],
                    workingDirectory: 'C:\\', startTime: '2090-01-01T00:00', endTime: '2090-01-01T00:30' });
            }
            else
            {
                task = tasks.getTask({ name: 'mock' });
                task.run();
            }
        }
        catch (error)
        {
            if (!failAt) { throw error; }
            failed = true;
        }
        finally
        {
            if (task)
            {
                task.close();
                task.close();
                finalizer.call(task);
                var rejected = false;
                try { task.run(); } catch (closed) { rejected = true; }
                assert(rejected, 'closed task allowed Run');
            }
        }
        assert(failed === !!failAt, 'injected call did not fail: ' + failAt);
        assert(acquired.length === released.length, operation + ' leaked references at ' + failAt);
        acquired.forEach(function (value) { assert(!value.live, 'outstanding reference'); });
        if (operation === 'add')
        {
            released.forEach(function (value, index)
            {
                assert(value === acquired[acquired.length - index - 1], 'release order');
            });
        }
        return calls;
    }
    ['add', 'run'].forEach(function (operation)
    {
        var count = scenario(0, operation);
        for (var failAt = 1; failAt <= count; ++failAt) { scenario(failAt, operation); }
    });
    console.log('tasks PASS');
};

exports.wmi = function ()
{
    function scenario(failAt, timeout)
    {
        var calls = 0, refs = 0, variants = 0, arrays = 0, locks = 0, now = 0, next = 0;
        function failed() { return ++calls === failAt; }
        function variable(size)
        {
            var buffer = Buffer.alloc(size);
            return {
                Val: 1,
                toBuffer: function () { return buffer; },
                Deref: function (offset, length)
                {
                    if (offset === undefined) { return this.value || { Val: 0 }; }
                    if (offset === 8 && this.value)
                    {
                        var value = this.value;
                        return { Deref: function () { return value; } };
                    }
                    var slice = buffer.slice(offset, offset + length);
                    return { toBuffer: function () { return slice; } };
                }
            };
        }
        function pointer() { return { Deref: function () { return this.value || { Val: 0 }; } }; }
        function reference() { ++refs; return { Val: 1, live: true }; }
        function array(names)
        {
            ++arrays;
            var result = { Val: 1, live: true, locked: false };
            result.Deref = function ()
            {
                var length = variable(4);
                length.toBuffer().writeUInt32LE(names ? 3 : 2);
                return length;
            };
            result.data = {
                increment: function (index)
                {
                    return { Deref: function () { return { Wide2UTF8: ['scalar', 'string', 'array'][index / 8] }; } };
                },
                Deref: function (offset)
                {
                    var value = variable(4);
                    value.toBuffer().writeInt32LE(offset === 0 ? 7 : 9);
                    return value;
                }
            };
            return result;
        }
        function destroy(value)
        {
            assert(value.live && !value.locked, 'invalid SAFEARRAY destroy');
            value.live = false;
            --arrays;
        }
        var ole = {
            CreateMethod: function () {},
            VariantInit: function (value) { value.initialized = true; ++variants; },
            VariantClear: function (value)
            {
                assert(value.initialized, 'VARIANT double clear');
                if (value.array) { destroy(value.array); }
                value.initialized = false;
                --variants;
            },
            SafeArrayAccessData: function (value, output)
            {
                if (failed()) { return { Val: -1 }; }
                assert(value.live && !value.locked, 'invalid SAFEARRAY access');
                value.locked = true;
                ++locks;
                output.value = value.data;
                return { Val: 0 };
            },
            SafeArrayUnaccessData: function (value)
            {
                assert(value.locked, 'unbalanced SAFEARRAY unlock');
                value.locked = false;
                --locks;
            },
            SafeArrayDestroy: destroy
        };
        var gm = {
            PointerSize: 8,
            CreateNativeProxy: function () { return ole; },
            CreatePointer: pointer,
            CreateVariable: function (value)
            {
                if (typeof value === 'string') { return { text: value }; }
                return variable(value);
            }
        };
        var com = {
            CLSIDFromString: function (value) { return value; },
            createInstance: function ()
            {
                if (failed()) { throw new Error('injected create'); }
                return reference();
            },
            marshalFunctions: function (value)
            {
                assert(value.live, 'released COM interface');
                return {
                    Release: function (self) { assert(self.live, 'double Release'); self.live = false; --refs; },
                    ConnectToServer: function ()
                    {
                        if (failed()) { return { Val: -1 }; }
                        arguments[8].value = reference();
                        return { Val: 0 };
                    },
                    ExecQuery: function (self, language, query, flags, context, output)
                    {
                        assert(flags === 0x30, 'query not semisynchronous forward-only');
                        if (failed()) { return { Val: -1 }; }
                        output.value = reference();
                        return { Val: 0 };
                    },
                    Next: function (self, wait, count, output, returned)
                    {
                        assert(wait > 0 && wait <= 1000, 'unbounded Next wait');
                        if (failed()) { return { Val: -1 }; }
                        if (timeout) { now += wait; return { Val: 0x40004 }; }
                        assert(next++ === 0, 'final result was not terminal');
                        output.value = reference();
                        returned.toBuffer().writeUInt32LE(1);
                        return { Val: 1 };
                    },
                    GetNames: function (self, qualifier, flags, filter, output)
                    {
                        if (failed()) { return { Val: -1 }; }
                        output.value = array(true);
                        return { Val: 0 };
                    },
                    Get: function (self, name, flags, output)
                    {
                        if (failed()) { return { Val: -1 }; }
                        if (name.text === 'scalar')
                        {
                            output.toBuffer().writeUInt16LE(3);
                            output.toBuffer().writeInt32LE(42, 8);
                        }
                        else if (name.text === 'string')
                        {
                            output.toBuffer().writeUInt16LE(8);
                            output.value = { Wide2UTF8: 'copied' };
                        }
                        else
                        {
                            output.toBuffer().writeUInt16LE(0x2003);
                            output.value = output.array = array(false);
                        }
                        return { Val: 0 };
                    }
                };
            }
        };
        var wmi = loadModule('win-wmi', { '_GenericMarshal': gm, 'win-com': com, promise: function () {},
            Date: { now: function () { return now; } } });
        var threw = false, result;
        try { result = wmi.query('ROOT\\\\CIMV2', 'mock'); }
        catch (error)
        {
            threw = true;
            if (!failAt && !timeout) { throw error; }
            if (timeout) { assert(String(error).indexOf('timed out') >= 0, 'wrong timeout error'); }
        }
        assert(refs === 0 && variants === 0 && arrays === 0 && locks === 0,
            'WMI ownership imbalance at ' + failAt);
        if (!failAt && !timeout)
        {
            assert(result.length === 1 && result[0].scalar === 42 && result[0].string === 'copied' &&
                result[0].array.join(',') === '7,9', 'property conversion or final partial result');
        }
        if (timeout) { assert(threw && now === 10000, 'deadline did not terminate'); }
        return calls;
    }
    var count = scenario(0, false);
    for (var failAt = 1; failAt <= count; ++failAt) { scenario(failAt, false); }
    scenario(0, true);
    console.log('wmi PASS');
};

exports.sessionsAndRegistry = function ()
{
    var variables = [];
    function variable(size)
    {
        if (typeof size === 'string') { return { text: size }; }
        var storage = Buffer.alloc(size + 4, 0xA5), buffer = storage.slice(0, size);
        buffer.fill(0);
        var value = { Val: 1, Wide2UTF8: 'mock', toBuffer: function () { return buffer; },
            Deref: function () { return this.value || this; } };
        variables.push({ storage: storage, size: size });
        return value;
    }
    function pointer() { return { Deref: function () { return this.value || { Val: 0 }; } }; }
    var gm = { CreateVariable: variable, CreatePointer: pointer, PointerSize: 8 };
    var source = fs.readFileSync((exports.sourceDirectory || 'modules') + '/user-sessions.js').toString();
    var begin = source.indexOf('this.getProcessOwnerName =');
    var end = source.indexOf('if (!global._noMessagePump)', begin);
    assert(begin >= 0 && end > begin, 'session test source boundaries');
    function ownerScenario(failure)
    {
        var open = 0, calls = 0;
        function success() { return ++calls === failure ? 0 : 1; }
        var host = {
            _marshal: gm,
            _kernel32: {
                OpenProcess: function (access, inherit)
                {
                    assert(inherit === 0, 'inheritable process handle');
                    if (!success()) { return { Val: 0 }; }
                    ++open;
                    return { Val: 1, live: true };
                },
                CloseHandle: function (handle) { assert(handle.live, 'double handle close'); handle.live = false; --open; }
            },
            _advapi: {
                OpenProcessToken: function (handle, access, output)
                {
                    if (!success()) { return { Val: 0 }; }
                    ++open; output.value = { Val: 1, live: true };
                    return { Val: 1 };
                },
                GetTokenInformation: function (token, kind, output, size, length)
                {
                    length.toBuffer().writeUInt32LE(16);
                    if (size === 0) { return { Val: 0 }; }
                    return { Val: success() };
                },
                LookupAccountSidW: function (system, sid, name, nameLength, domain, domainLength)
                {
                    assert(nameLength !== domainLength, 'shared in/out lengths');
                    assert(nameLength.toBuffer().readUInt32LE() * 2 <= name.toBuffer().length, 'name overflow');
                    assert(domainLength.toBuffer().readUInt32LE() * 2 <= domain.toBuffer().length, 'domain overflow');
                    return { Val: success() };
                }
            }
        };
        new Function('PROCESS_QUERY_INFORMATION', 'TOKEN_QUERY', 'TokenSessionId', 'TokenUser', 'showActiveOnly',
            source.substring(begin, end)).call(host, 0x400, 8, 12, 1, function (value) { return value; });
        var threw = false;
        try { host.getProcessOwnerName(123); } catch (error) { threw = true; }
        assert(threw === !!failure && open === 0, 'process/token failure cleanup ' + failure);
        return host;
    }
    var host = ownerScenario(0);
    for (var failure = 1; failure <= 5; ++failure) { ownerScenario(failure); }
    [7022, 5].forEach(function (code)
    {
        var freed = 0;
        host.InfoClass = { WTSUserName: 5, WTSDomainName: 7 };
        host.SessionStates = ['Active'];
        host._kernel32.GetLastError = function () { return { Val: code }; };
        host._wts = {
            WTSEnumerateSessionsA: function (server, reserved, version, output, count)
            {
                count.toBuffer().writeUInt32LE(1);
                output.value = { Deref: function ()
                {
                    var info = variable(24);
                    info.Deref = function (offset)
                    {
                        if (offset === 8) { return { Deref: function () { return { String: 'station' }; } }; }
                        return variable(4);
                    };
                    return info;
                } };
                return { Val: 1 };
            },
            WTSQuerySessionInformationW: function () { return { Val: 0 }; },
            WTSFreeMemory: function () { ++freed; }
        };
        var threw = false, result;
        try { result = host.Current(); } catch (error) { threw = true; assert(error.code === code, 'lost session error'); }
        assert(freed === 1 && threw === (code === 5), 'session enumeration cleanup');
        if (!threw) { assert(Object.keys(result).length === 0, 'disappeared session retained'); }
    });
    [0, 234].forEach(function (failure)
    {
        var closed = 0;
        var advapi = {
            CreateMethod: function () {},
            RegOpenKeyExW: function (key, path, reserved, access, output) { output.value = {}; return { Val: 0 }; },
            RegQueryValueExW: function () { return { Val: 2 }; },
            RegQueryInfoKeyW: function (key, data, capacity, reserved, keys, maxKey, maxClass, values)
            {
                assert(capacity.toBuffer().readUInt32LE() * 2 === data.toBuffer().length, 'class capacity overflow');
                keys.toBuffer().writeUInt32LE(2); values.toBuffer().writeUInt32LE(2);
                return { Val: 0 };
            },
            RegEnumKeyExW: function (key, index, data, capacity)
            {
                assert(capacity.toBuffer().readUInt32LE() * 2 === data.toBuffer().length, 'key capacity not reset');
                capacity.toBuffer().writeUInt32LE(1);
                return { Val: failure };
            },
            RegEnumValueW: function (key, index, data, capacity)
            {
                assert(capacity.toBuffer().readUInt32LE() * 2 === data.toBuffer().length, 'value capacity not reset');
                capacity.toBuffer().writeUInt32LE(1);
                return { Val: failure };
            },
            RegCloseKey: function () { ++closed; }
        };
        gm.CreateNativeProxy = function () { return advapi; };
        var registry = loadModule('win-registry', { '_GenericMarshal': gm });
        var threw = false;
        try { registry.QueryKey(0, 'mock'); } catch (error) { threw = true; if (!failure) { throw error; } }
        assert(closed === 1 && threw === !!failure, 'registry error cleanup');
    });
    variables.forEach(function (value)
    {
        assert(value.storage.readUInt32LE(value.size) === 0xA5A5A5A5, 'sentinel overwritten');
    });
    console.log('sessionsAndRegistry PASS');
};

function wifiResourceTests()
{
    var source = require('fs').readFileSync((exports.sourceDirectory || 'modules') + '/wifi-scanner-windows.js').toString();
    function scenario(options)
    {
        options = options || {};
        var allocations = [], calls = [], pending = [], proxy, scanner, finalizer, emitted = [];
        function result(code) { return { Val: code || 0 }; }
        function memory(size)
        {
            var root = { buffer: new Buffer(size), live: true };
            root.buffer.fill(0);
            function view(offset, length)
            {
                var value = {
                    Val: 1,
                    Deref: function (start, count)
                    {
                        assert(root.live, 'WLAN read after free');
                        assert(start >= 0 && count >= 0 && start + count <= length, 'WLAN out-of-bounds read');
                        return view(offset + start, count);
                    },
                    toBuffer: function ()
                    {
                        assert(root.live, 'WLAN buffer after free');
                        return root.buffer.slice(offset, offset + length);
                    }
                };
                Object.defineProperty(value, 'HexString', { get: function () { return value.toBuffer().toString('hex'); } });
                Object.defineProperty(value, 'HexString2', { get: function () { return value.toBuffer().toString('hex'); } });
                value.root = root;
                return value;
            }
            return view(0, size);
        }
        function allocation(size)
        {
            var value = memory(size);
            allocations.push(value);
            return value;
        }
        var native = {
            CreateMethod: function () {},
            WlanOpenHandle: function (version, reserved, negotiated, out)
            {
                calls.push('open');
                if (!options.openFail) { out.value = { Val: options.nullHandle ? 0 : 123 }; }
                return result(options.openFail);
            },
            WlanRegisterNotification: function (handle, flags, duplicate, callback, state)
            {
                if (flags)
                {
                    calls.push('register');
                    assert(callback === proxy.Callback && state === proxy.State, 'callback/state registration');
                    return result(options.registerFail);
                }
                calls.push('unregister');
                assert(scanner._notifyDepth === 0, 'unregister inside native callback');
                assert(scanner._NOTIFY_PROXY_OBJECT === proxy && proxy.Parent === scanner, 'proxy released before unregister');
                if (options.notifyOnUnregister) { proxy.callback.call(proxy, memory(24)); }
                return result(options.unregisterFail);
            },
            WlanCloseHandle: function ()
            {
                calls.push('close');
                assert(!proxy || proxy.Parent === null, 'close before proxy release');
                return result(options.closeFail);
            },
            WlanEnumInterfaces: function (handle, reserved, out)
            {
                calls.push('enum');
                if (options.enumFail) { return result(5); }
                if (options.nullList) { return result(); }
                var list = allocation(options.zero ? 8 : 540);
                list.toBuffer().writeUInt32LE(options.zero ? 0 : 1, 0);
                if (!options.zero) { list.toBuffer().writeUInt32LE(1, 536); }
                out.value = list;
                return result();
            },
            WlanScan: function () { calls.push('scan'); return result(options.scanFail); },
            GetBSSList: function (handle, guid, ssid, type, security, reserved, out)
            {
                calls.push('bss');
                if (options.bssFail) { return result(5); }
                if (options.nullBss) { return result(); }
                var size = options.totalSize === undefined ? 368 : options.totalSize;
                var list = allocation(Math.max(4, size));
                list.toBuffer().writeUInt32LE(size, 0);
                if (size >= 8) { list.toBuffer().writeUInt32LE(options.count === undefined ? 1 : options.count, 4); }
                if (size >= 368)
                {
                    list.toBuffer().writeUInt32LE(options.ssidLength === undefined ? 3 : options.ssidLength, 8);
                    list.toBuffer().write('abc', 12);
                    list.toBuffer().writeUInt32LE(80, 68);
                }
                out.value = list;
                return result();
            },
            WlanQueryInterface: function (handle, guid, opcode, reserved, size, out)
            {
                calls.push('query');
                if (options.queryFail) { return result(5); }
                if (options.nullQuery) { return result(); }
                var bytes = options.querySize === undefined ? 604 : options.querySize;
                var data = allocation(bytes);
                size.toBuffer().writeUInt32LE(bytes, 0);
                if (bytes >= 580)
                {
                    data.toBuffer().writeUInt32LE(options.querySsidLength === undefined ? 3 : options.querySsidLength, 520);
                    data.toBuffer().write('abc', 524);
                    data.toBuffer().writeUInt32LE(80, 576);
                }
                out.value = data;
                return result();
            },
            WlanFreeMemory: function (value)
            {
                assert(value.root.live, 'WLAN double free');
                value.root.live = false;
                calls.push('free');
            }
        };
        var gm = {
            CreateNativeProxy: function () { return native; },
            CreatePointer: function ()
            {
                var value = memory(8);
                value.value = { Val: 0 };
                value.Deref = function () { return this.value; };
                return value;
            },
            CreateCallbackProxy: function (callback)
            {
                proxy = { callback: callback, Callback: {}, State: {} };
                return proxy;
            }
        };
        var events = { inherits: function (self)
        {
            self.on = function (name, callback) { if (name === '~') { finalizer = callback; } };
            self.emit = function (name, point)
            {
                assert(allocations.every(function (value) { return !value.root.live; }), 'emit before native buffer release');
                emitted.push(point);
                if (options.shutdownOnScan) { self.shutdown(); }
                if (options.throwOnScan) { throw new Error('listener'); }
            };
            return { createEvent: function () {}, addMethod: function (name, callback) { self[name] = callback; } };
        } };
        var module = { exports: {} }, error;
        try
        {
            new Function('require', 'module', 'setImmediate', source)(function (name)
            {
                if (name === 'events') { return events; }
                if (name === '_GenericMarshal') { return gm; }
                throw new Error('Unexpected dependency: ' + name);
            }, module, function (callback) { pending.push(callback); });
            scanner = module.exports;
        }
        catch (e) { error = e; }
        return {
            scanner: scanner, error: error, calls: calls, emitted: emitted, options: options,
            notify: function ()
            {
                var data = memory(24);
                data.toBuffer().writeUInt32LE(8, 0);
                data.toBuffer().writeUInt32LE(7, 4);
                proxy.callback.call(proxy, data);
            },
            drain: function () { while (pending.length) { pending.shift()(); } },
            finalize: function () { finalizer.call(scanner); },
            balanced: function () { assert(allocations.every(function (value) { return !value.root.live; }), 'WLAN allocation leak'); }
        };
    }
    function fails(callback)
    {
        var failed = false;
        try { callback(); } catch (e) { failed = true; }
        assert(failed, 'Expected WLAN failure');
    }
    var zero = scenario({ zero: true });
    assert(zero.scanner.Scan() === false && zero.scanner.GetConnectedNetwork() === null, 'zero-interface result');
    assert(zero.calls.indexOf('scan') < 0 && zero.calls.indexOf('query') < 0, 'zero interface dereferenced');
    zero.balanced(); zero.scanner.shutdown();
    [{ openFail: 5 }, { nullHandle: true }, { registerFail: 5 }].forEach(function (options)
    {
        var test = scenario(options);
        assert(test.error, 'native initialization failure ignored');
        assert((test.calls.indexOf('close') >= 0) === !!options.registerFail, 'initialization handle ownership');
    });
    [{ enumFail: true }, { nullList: true }].forEach(function (options)
    {
        var test = scenario(options);
        assert(test.scanner.Scan() === false, 'failed enumeration scan');
        fails(function () { test.scanner.GetConnectedNetwork(); });
        test.balanced(); test.scanner.shutdown();
    });
    [{ bssFail: true }, { nullBss: true }, { totalSize: 4 }, { totalSize: 8, count: 1 },
        { count: 2 }, { ssidLength: 33 }, { count: 0 }].forEach(function (options)
    {
        var test = scenario(options);
        test.notify();
        assert(test.emitted.length === 0, 'invalid BSS emitted');
        test.balanced(); test.scanner.shutdown();
    });
    [0, 32].forEach(function (length)
    {
        var test = scenario({ ssidLength: length, querySsidLength: length });
        test.notify();
        var point = test.scanner.GetConnectedNetwork();
        assert(test.emitted.length === 1 && test.emitted[0].ssid.length === length, 'BSS SSID boundary');
        assert(point.ssid.length === length, 'query SSID boundary');
        test.balanced(); test.scanner.shutdown();
    });
    [{ queryFail: true }, { nullQuery: true }, { querySize: 8 }, { querySsidLength: 33 }].forEach(function (options)
    {
        var test = scenario(options);
        fails(function () { test.scanner.GetConnectedNetwork(); });
        test.balanced(); test.scanner.shutdown();
    });
    var scanFailure = scenario({ scanFail: 5 });
    assert(scanFailure.scanner.Scan() === false, 'WlanScan failure ignored');
    scanFailure.balanced(); scanFailure.scanner.shutdown();
    var success = scenario({ notifyOnUnregister: true });
    assert(success.scanner.Scan() === true, 'successful scan');
    var connected = success.scanner.GetConnectedNetwork();
    success.notify(); success.balanced();
    assert(connected.ssid === 'abc' && success.emitted[0].ssid === 'abc', 'copied SSIDs');
    assert(success.calls.indexOf('close') < 0, 'scanner closed after scan');
    assert(success.scanner.shutdown() && success.scanner.shutdown(), 'idempotent shutdown');
    success.finalize();
    assert(success.calls.filter(function (name) { return name === 'close'; }).length === 1, 'handle closed twice');
    assert(success.calls.indexOf('unregister') < success.calls.indexOf('close'), 'close before unregister');
    assert(success.scanner.Scan() === false, 'scan after shutdown');
    var deferred = scenario({ shutdownOnScan: true });
    deferred.notify(); deferred.balanced();
    assert(deferred.calls.indexOf('unregister') < 0 && deferred.scanner._NOTIFY_PROXY_OBJECT, 'callback shutdown not deferred');
    deferred.drain();
    assert(deferred.calls.indexOf('close') >= 0, 'deferred shutdown not completed');
    var failure = scenario({ unregisterFail: 5 });
    assert(failure.scanner.shutdown() === false && failure.scanner._NOTIFY_PROXY_OBJECT, 'failed unregister released callback');
    assert(failure.calls.indexOf('close') < 0, 'failed unregister closed handle');
    failure.options.unregisterFail = 0;
    assert(failure.scanner.shutdown(), 'unregister retry failed');
    var closeFailure = scenario({ closeFail: 5 });
    assert(closeFailure.scanner.shutdown() === false && closeFailure.scanner.Handle, 'failed close lost handle');
    closeFailure.options.closeFail = 0;
    assert(closeFailure.scanner.shutdown(), 'close retry failed');
    assert(closeFailure.calls.filter(function (name) { return name === 'unregister'; }).length === 1, 'unregister repeated after success');
    var listener = scenario({ throwOnScan: true });
    fails(function () { listener.notify(); });
    listener.balanced();
    assert(listener.scanner._notifyDepth === 0, 'callback depth retained after exception');
    listener.scanner.shutdown();
}

function uiResourceTests()
{
    var fs = require('fs');
    var directory = exports.sourceDirectory || 'modules';
    var monitorSource = fs.readFileSync(directory + '/monitor-info.js').toString();
    var imageSource = fs.readFileSync(directory + '/notifybar-desktop.js').toString();
    var monitorBody = monitorSource.substring(monitorSource.indexOf('        this.getInfo = function getInfo()'), monitorSource.indexOf("    else if (process.platform == 'linux')"));
    monitorBody = monitorBody.substring(0, monitorBody.lastIndexOf('    }'));
    var listeners = 0, active = false, callback, monitorFailure;
    function MockPromise(executor)
    {
        var self = this;
        try { executor.call(this, function (value) { self.value = value; }, function (error) { self.error = error; }); }
        catch (error) { this.error = error; }
    }
    var rect = Buffer.alloc(16);
    rect.writeInt32LE(123, 8);
    var monitor = {
        _shcore: null,
        _kernel32: { GetLastError: function () { return { Val: 5 }; } },
        _gm: {
            GetGenericGlobalCallback: function ()
            {
                if (monitorFailure === 'acquire') { throw new Error('acquire'); }
                ++listeners;
                callback = {
                    on: function (event, handler)
                    {
                        if (monitorFailure === 'register') { throw new Error('register'); }
                        this.handler = handler;
                    },
                    ObjectToPtr_Verify: function (info, pointer) { return info === pointer; },
                    close: function ()
                    {
                        assert(!active, 'monitor callback closed during EnumDisplayMonitors');
                        assert(!this.closed, 'monitor callback closed twice');
                        this.closed = true;
                        --listeners;
                    }
                };
                return callback;
            },
            ObjectToPtr: function (value)
            {
                if (monitorFailure === 'pointer') { throw new Error('pointer'); }
                return value;
            },
            CreateInteger: function () { return {}; }
        },
        _user32: {
            EnumDisplayMonitors: function (dc, clip, cb, data)
            {
                active = true;
                try
                {
                    assert(!cb.closed && cb.info === data, 'monitor callback not retained through native call');
                    if (monitorFailure === 'throw') { throw new Error('EnumDisplayMonitors'); }
                    if (monitorFailure === 'status') { return { Val: 0 }; }
                    cb.handler.call(cb, {}, {}, { Deref: function () { return { toBuffer: function () { return rect; } }; } }, data);
                    return { Val: 1 };
                }
                finally { active = false; }
            }
        }
    };
    new Function('promise', 'require', monitorBody).call(monitor, MockPromise, function (name)
    {
        if (name === 'monitor-info') { return monitor; }
        if (name === '_GenericMarshal') { return monitor._gm; }
        throw new Error('unexpected monitor dependency ' + name);
    });
    ['acquire', 'pointer', 'register', 'throw', 'status'].forEach(function (failure)
    {
        monitorFailure = failure;
        var result = monitor.getInfo();
        assert(result.error != null, 'monitor failure must reject: ' + failure);
        assert(listeners === 0 && result._monitorinfo == null, 'monitor failure retained per-call state: ' + failure);
    });
    monitorFailure = null;
    for (var cycle = 0; cycle < 100; ++cycle)
    {
        var monitors = monitor.getInfo();
        assert(monitors.error == null && monitors.value.length === 1 && monitors.value[0].right === 123, 'monitor copied result');
        assert(listeners === 0 && monitors._monitorinfo == null && callback.info == null && callback.results == null, 'monitor cycle leaked');
    }

    function imageScenario(failAt, throwFailure, cycles)
    {
        var live = [], count = 0, startup = false;
        function acquire(kind)
        {
            var resource = { Val: live.length + 1, kind: kind, live: true };
            resource.Deref = function () { assert(this.live, 'dereference released ' + kind); return this; };
            live.push(resource);
            return resource;
        }
        function release(resource, kind)
        {
            assert(resource && resource.live && resource.kind === kind, 'invalid or duplicate release: ' + kind);
            resource.live = false;
        }
        function call(name)
        {
            ++count;
            if (count !== failAt) { return false; }
            if (throwFailure) { throw new Error('injected ' + name); }
            return true;
        }
        var gm = {
            CreatePointer: function () { return { value: null, Deref: function () { assert(this.value != null, 'dereference unacquired pointer'); return this.value; } }; },
            CreateVariable: function (size) { var buffer = Buffer.alloc(size); return { toBuffer: function () { return buffer; } }; },
            MarshalFunctions: function (stream, names)
            {
                assert(stream.live && names[2] === 'Release', 'invalid IStream vtable');
                return { Release: function (value) { release(value, 'stream'); return { Val: 0 }; } };
            },
            CreateNativeProxy: function (name)
            {
                return { CreateMethod: function (method)
                {
                    this[method] = function ()
                    {
                        var args = arguments;
                        if (method === 'GdiplusShutdown')
                        {
                            assert(startup, 'shutdown without successful startup');
                            live.forEach(function (value) { assert(!value.live || value.kind === 'bitmap', 'shutdown with live ' + value.kind); });
                            startup = false;
                            return { Val: 0 };
                        }
                        if (method === 'GdipDeleteGraphics') { release(args[0], 'graphics'); return { Val: 0 }; }
                        if (method === 'GdipDisposeImage')
                        {
                            live.forEach(function (value) { assert(!value.live || value.kind !== 'graphics', 'image disposed before graphics'); });
                            release(args[0], 'image'); return { Val: 0 };
                        }
                        if (method === 'DeleteObject') { release(args[0], 'bitmap'); return { Val: 1 }; }
                        if (call(method)) { return { Val: method === 'SHCreateMemStream' ? 0 : 1 }; }
                        if (method === 'GdiplusStartup') { startup = true; args[0].value = { Val: 1 }; }
                        else
                        {
                            assert(startup, method + ' without GDI+ startup');
                            if (method === 'SHCreateMemStream') { return acquire('stream'); }
                            if (method === 'GdipCreateBitmapFromStream') { args[1].value = acquire('image'); }
                            else if (method === 'GdipCreateBitmapFromScan0') { args[5].value = acquire('image'); }
                            else if (method === 'GdipGetImageGraphicsContext') { args[1].value = acquire('graphics'); }
                            else if (method === 'GdipCreateHBITMAPFromBitmap') { args[1].value = acquire('bitmap'); }
                        }
                        return { Val: 0 };
                    };
                } };
            }
        };
        var registration = imageSource.substring(imageSource.indexOf('var SHM,'), imageSource.indexOf('const x_icon'));
        var functions = imageSource.substring(imageSource.indexOf('function RGB('), imageSource.indexOf('function windows_notifybar_check('));
        var api = new Function('GM', 'process', 'Buffer', 'SmoothingModeAntiAlias', 'InterpolationModeBicubic', registration + functions + '\nreturn { image: getScaledImage, release: windows_notifybar_releaseImages };')(gm, { platform: 'win32' }, Buffer, 5, 8);
        for (var i = 0; i < cycles; ++i)
        {
            count = 0;
            var bitmap = null, caught = false;
            try { bitmap = api.image('AA==', 16, 16, {}); }
            catch (error) { if (!throwFailure) { throw error; } caught = true; }
            assert(!startup, 'GDI+ startup token leaked');
            if (failAt)
            {
                assert(bitmap == null && caught === throwFailure, 'image failure was not propagated');
            }
            else
            {
                assert(bitmap != null && bitmap.Deref().live && bitmap._token == null, 'returned bitmap lifetime/token incorrect');
                live.forEach(function (value) { assert(!value.live || value === bitmap.Deref(), 'temporary image resource leaked'); });
                var consumer = {}, property = ['_icon', '_pin1', '_pin2'][i % 3];
                consumer[property] = bitmap;
                api.release.call(consumer);
                api.release.call(consumer);
                assert(consumer[property] == null, 'consumer retains deleted bitmap');
            }
            live.forEach(function (value) { assert(!value.live, 'image cycle leaked ' + value.kind); });
        }
        return count;
    }
    var calls = imageScenario(0, false, 100);
    for (var failure = 1; failure <= calls; ++failure)
    {
        imageScenario(failure, false, 1);
        imageScenario(failure, true, 1);
    }
    assert(imageSource.indexOf("on('exit', windows_notifybar_releaseImages)") >= 0, 'display exit must release owned bitmaps');
    assert(imageSource.indexOf("removeAllListeners('exit')") < 0, 'display close must preserve bitmap and native callback cleanup listeners');
}
exports.uiResourceTests = uiResourceTests;

exports.uiAndWifi = function () { uiResourceTests(); wifiResourceTests(); console.log("uiAndWifi PASS"); };
