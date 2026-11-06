/* Run with MeshService64.exe -exec and load this file from the isolated worktree. */
(function () {
    var fs = require('fs');
    var root = process.execPath.replace(/[\\\/]Release[\\\/][^\\\/]+$/i, '');
    var source = fs.readFileSync(root + '/modules/proxy-helper.js').toString();
    var stage = typeof MA025_STAGE === 'string' ? MA025_STAGE : 'all';
    for (var argument = 0; argument < process.argv.length; ++argument) {
        if (process.argv[argument].indexOf('--stage=') === 0) { stage = process.argv[argument].substring(8); }
    }
    var count = 0;
    function assert(value, label) { if (!value) { throw new Error('025 assertion: ' + label); } ++count; }
    function load(options) {
        options = options || {};
        var dependencies = options.dependencies || {};
        var localProcess = { platform: 'win32', pid: process.pid, argv: options.argv || [] };
        return new Function('require', 'process', '_MSH', 'resolve', 'module', source +
            '\nreturn { exports: module.exports, identity: windows_getProcessIdentity, winhttp: windows_getWinHttpProxy, source: windows_getProxySource,' +
            'setIdentity: function(value) { windows_getProcessIdentity = function() { return value; }; },' +
            'setWinhttp: function(value) { windows_getWinHttpProxy = function() { return value; }; } };')(
                function (name) { return Object.prototype.hasOwnProperty.call(dependencies, name) ? dependencies[name] : require(name); },
                localProcess, function () { return { autoproxy: options.optin }; }, options.resolve || function () { throw new Error('Unexpected DNS'); }, { exports: {} });
    }
    function registry(policy, enabled, proxy, bypass) {
        return { HKEY: { LocalMachine: 1, CurrentUser: 2, Users: 3 }, QueryKey: function (hive, key, name) {
            assert(hive !== 3, 'never HKU');
            if (name === 'ProxySettingsPerUser') { if (policy === null) { throw new Error('Missing policy'); } return policy; }
            assert(hive === (policy === 0 ? 1 : 2), 'selected hive');
            if (name === 'ProxyEnable') { return enabled; }
            if (name === 'ProxyServer') { return proxy; }
            if (name === 'ProxyOverride') { return bypass; }
            throw new Error('Unexpected registry query');
        } };
    }
    function selected(identity, policy, service) {
        var fixture = load({dependencies: {
            'win-registry': registry(policy, 1, 'http=proxy.invalid:8080;https=secure.invalid:8443', '*.machine.invalid;<local>'),
            'util-service-check': function () { return service; }
        }});
        fixture.setIdentity(identity);
        fixture.setWinhttp({proxy: 'winhttp.invalid:3128', bypass: '*.machine.invalid;<local>'});
        return fixture;
    }
    function identityTests() {
        var system = {sid: 'S-1-5-18', tsid: 0};
        assert(selected(system, null, 'Custom Agent').source().proxy === 'winhttp.invalid:3128', 'SYSTEM custom service');
        assert(selected(system, null, null).source().proxy === 'winhttp.invalid:3128', 'SYSTEM no service');
        assert(selected({sid: 'S-1-5-21-1', tsid: 0}, null, null).source().proxy === 'winhttp.invalid:3128', 'other service');
        assert(selected({sid: 'S-1-5-21-1', tsid: 1}, null, null).source().proxy.indexOf('proxy.invalid') >= 0, 'interactive own HKCU');
        console.log('PASS identity');
    }
    function sourceTests() {
        var fixture = selected({sid: 'S-1-5-18', tsid: 0}, 0, null);
        assert(fixture.exports.getProxy().indexOf('http=proxy.invalid:8080') >= 0, 'machine protocol entries');
        assert(fixture.exports.ignoreProxy(null, 'host.machine.invalid'), 'machine bypass');
        assert(!fixture.exports.ignoreProxy(null, 'outside.invalid'), 'outside bypass');
        var direct = selected({sid: 'S-1-5-18', tsid: 0}, null, null);
        direct.setWinhttp({proxy: null, bypass: ''});
        var result = null;
        try { result = direct.exports.getProxy(); } catch (e) { }
        assert(!result, 'DIRECT has no proxy URL');
        winhttpTests();
        console.log('PASS sources');
    }
    function winhttpTests() {
        function run(pointerSize, access, success, conversionFailure) {
            var freed = [];
            var pointers = [{}, {}];
            Object.defineProperty(pointers[0], 'Wide2UTF8', {get: function () {
                if (conversionFailure) { throw new Error('Injected conversion failure'); }
                return 'proxy.invalid:8080';
            }});
            Object.defineProperty(pointers[1], 'Wide2UTF8', {get: function () { return '*.machine.invalid'; }});
            var marshal = {PointerSize: pointerSize, CreateVariable: function (size) {
                assert(size === (pointerSize === 8 ? 24 : 12), 'WINHTTP_PROXY_INFO size');
                var buffer = Buffer.alloc(size);
                return {toBuffer: function () { return buffer; }, Deref: function (offset, width) {
                    assert(width === pointerSize, 'native pointer width');
                    assert(offset === pointerSize || offset === pointerSize * 2, 'native pointer offset');
                    return {Deref: function () { return pointers[offset / pointerSize - 1]; }};
                }};
            }, CreateNativeProxy: function (name) {
                if (name === 'kernel32.dll') { return {CreateMethod: function () {}, GlobalFree: function (pointer) { freed.push(pointer); }}; }
                assert(name === 'winhttp.dll', 'native library');
                return {CreateMethod: function () {}, WinHttpGetDefaultProxyConfiguration: function (info) {
                    info.toBuffer().writeUInt32LE(access, 0);
                    info.toBuffer().writeUInt32LE(1, pointerSize + (pointerSize === 8 ? 4 : 0));
                    info.toBuffer().writeUInt32LE(2, pointerSize * 2 + (pointerSize === 8 ? 4 : 0));
                    return {Val: success};
                }};
            }};
            var result = null;
            var threw = false;
            try { result = load({dependencies: {'_GenericMarshal': marshal}}).winhttp(); } catch (e) { threw = true; }
            assert(freed.length === 2 && freed[0] === pointers[0] && freed[1] === pointers[1], 'both native allocations freed');
            if (conversionFailure) { assert(threw, 'conversion failure propagates after cleanup'); }
            else {
                assert(!threw, 'native return handled');
                assert(result.proxy === (access === 3 && success ? 'proxy.invalid:8080' : null), 'native proxy result');
                assert(result.bypass === (access === 3 && success ? '*.machine.invalid' : ''), 'native bypass result');
            }
        }
        for (var size = 4; size <= 8; size += 4) {
            run(size, 3, 1, false);
            run(size, 1, 1, false);
            run(size, 3, 0, false);
            run(size, 99, 1, false);
            run(size, 3, 1, true);
        }
    }
    function pacTests() {
        var values = [undefined, null, 0, false, '0', 'false', ''];
        var calls = {dns: 0, http: 0, end: 0};
        function Promise(init) { this.resolve = function (value) { this.value = value; }; }
        Promise.defaultInit = function () {};
        var dependencies = {'promise': Promise, 'global-tunnel': {end: function () { ++calls.end; }}, 'http': {get: function () { ++calls.http; throw new Error('Unexpected HTTP'); }}};
        for (var i = 0; i < values.length; ++i) {
            var fixture = load({optin: values[i], dependencies: dependencies, resolve: function () { ++calls.dns; return []; }});
            assert(!fixture.exports.enabled, 'disabled opt-in');
            fixture.exports.autoHelper('https://example.invalid');
            assert(!fixture.exports.auto, 'disabled auto getter');
        }
        assert(calls.dns === 0 && calls.http === 0 && calls.end === 0, 'disabled discovery preserves tunnel');
        values = [1, true, '1', 'true', 'example.invalid'];
        for (i = 0; i < values.length; ++i) { assert(load({optin: values[i]}).exports.enabled, 'accepted opt-in'); }
        assert(load({optin: 'example.invalid'}).exports.domain === '.example.invalid', 'domain suffix');
        var pac = require('PAC');
        var quoted = pac.Create('function FindProxyForURL(url, host) { return url.indexOf("\u0027") >= 0 ? "PROXY quoted.invalid:81" : "DIRECT"; }');
        assert(quoted("http://example.invalid/a'b") === 'quoted.invalid:81', 'URL apostrophe is data');
        var error = '';
        try { pac.Create('function FindProxyForURL(url, host) { throw new Error("%s %n %08x"); }')('http://example.invalid'); } catch (e) { error = String(e); }
        assert(error.indexOf('%s %n %08x') >= 0, 'literal PAC error');
        var address = pac.Create('function FindProxyForURL(url, host) { return "PROXY " + myIpAddress(); }');
        address.fqdn = "quote'backslash\\newline\n.invalid:82";
        assert(address('http://example.invalid') === address.fqdn, 'myIpAddress is data');
        var headers = ['content-type', 'Content-Type', 'CoNtEnT-TyPe'];
        for (i = 0; i < headers.length; ++i) {
            var request = {events: {}, on: function (name, callback) { this.events[name] = callback; return this; }};
            dependencies.http = {get: function () { ++calls.http; return request; }};
            var enabled = load({optin: true, dependencies: dependencies, resolve: function () { ++calls.dns; return ['127.0.0.1']; }});
            var discovery = enabled.exports.autoHelper('http://example.invalid');
            var response = {statusCode: 200, headers: {}, events: {}, on: request.on};
            response.headers[headers[i]] = ' Application/X-NS-Proxy-Autoconfig ; charset=UTF-8 ';
            request.events.response.call(request, response);
            assert(typeof response.events.data === 'function', 'PAC content type accepted');
            response.events.data.call(response, 'function FindProxyForURL(url, host) { return "PROXY mime.invalid:83"; }');
            response.events.end.call(response);
            assert(discovery.value === 'mime.invalid:83', 'PAC response parsed');
        }
        assert(calls.http === 3 && calls.dns === 3 && calls.end === 3, 'enabled request counters');
        var nativeSource = fs.readFileSync(root + '/meshcore/agentcore.c').toString();
        var callbackStart = nativeSource.indexOf('duk_ret_t MeshServer_ConnectEx_AutoProxy');
        var callback = nativeSource.substring(callbackStart, nativeSource.indexOf('void MeshServer_ConnectEx(MeshAgentHostContainer *agent)', callbackStart));
        assert(callback.indexOf('"WebProxy", NULL, 0) != 0') >= 0, 'in-flight explicit configuration guard');
        assert(callback.indexOf('"ignoreProxyFile", 15, NULL, 0) != 0') >= 0, 'in-flight ignoreProxyFile guard');
        assert(callback.indexOf('ILibSimpleDataStore_Cached') < 0, 'discovery never becomes explicit datastore value');
        assert(nativeSource.indexOf('"WebProxy", NULL, 0) == 0') >= 0, 'explicit configuration skips discovery');
        console.log('PASS pac');
    }
    function systemTest() {
        var fixture = load();
        assert(fixture.identity().sid === 'S-1-5-18', 'real SYSTEM token');
        var proxy = null;
        try { proxy = fixture.exports.getProxy(); } catch (e) { }
        assert(!proxy || proxy.indexOf('127.0.0.1:9') < 0, 'SYSTEM excludes user proxy');
        assert(!fixture.exports.ignoreProxy(null, 'ma-025-user-only.invalid'), 'SYSTEM excludes user bypass');
        fs.writeFileSync(root + '/test/ma-025-result.txt', 'PASS SYSTEM_SOURCE');
        console.log('PASS SYSTEM_SOURCE');
    }
    function interactiveTest() {
        var fixture = load();
        assert(fixture.identity().sid !== 'S-1-5-18', 'interactive token');
        assert(fixture.exports.getProxy() === '127.0.0.1:9', 'interactive own user proxy');
        assert(fixture.exports.ignoreProxy(null, 'ma-025-user-only.invalid'), 'interactive own user bypass');
        console.log('PASS interactive');
    }
    function localPacTest() {
        var requests = 0;
        var server = require('http').createServer();
        var timer = setTimeout(function () { console.log('FAIL local PAC timeout'); process._exit(1); }, 10000);
        server.on('request', function (request, response) {
            ++requests;
            var body = 'function FindProxyForURL(url, host) { return "PROXY local.invalid:84"; }';
            response.writeHead(200, {'cOnTeNt-TyPe': 'Application/X-NS-Proxy-Autoconfig; charset=UTF-8', 'Content-Length': body.length});
            response.end(body);
        });
        server.listen(47325, '127.0.0.1');
        var fixture = load({optin: true, dependencies: {'global-tunnel': {end: function () {}}},
            resolve: function () { return ['127.0.0.1:' + server.address().port]; }});
        fixture.exports.autoHelper('http://example.invalid').then(function (value) {
            try {
                assert(value === 'local.invalid:84' && requests === 1, 'local HTTP PAC request');
                clearTimeout(timer);
                console.log('PASS local PAC');
                if (stage === 'all') { console.log('PASS 025'); }
                process._exit(0);
            } catch (e) { console.log(String(e)); process._exit(1); }
        }, function () { console.log('FAIL local PAC discovery'); process._exit(1); });
    }
    try {
        if (stage === 'system') { systemTest(); }
        else if (stage === 'interactive') { interactiveTest(); }
        else if (stage === 'fail') { assert(false, 'intentional failure'); }
        else {
            if (stage === 'all' || stage === 'identity') { identityTests(); }
            if (stage === 'all' || stage === 'sources') { sourceTests(); }
            if (stage === 'all' || stage === 'pac') { pacTests(); localPacTest(); return; }
        }
        process._exit(0);
    } catch (e) {
        if (stage === 'system') { fs.writeFileSync(root + '/test/ma-025-result.txt', 'FAIL SYSTEM_SOURCE'); }
        console.log(String(e));
        process._exit(1);
    }
}());
