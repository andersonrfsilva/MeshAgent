'use strict';

var fs = require('fs');
var config = JSON.parse(fs.readFileSync('C:/build/ma-031-case.json').toString().replace(/^\uFEFF/, ''));
function assert(value, message) { if (!value) { throw new Error(message); } }
function done(error)
{
    console.log(error ? 'FAIL: ' + error : 'PASS: ' + config.action);
    process._exit(error ? 1 : 0);
}
function unit()
{
    var updater = require('windows-service-update');
    var GM = require('_GenericMarshal');
    var shell = GM.CreateNativeProxy('shell32.dll'); shell.CreateMethod('CommandLineToArgvW');
    var kernel = GM.CreateNativeProxy('kernel32.dll'); kernel.CreateMethod('LocalFree');
    var args = ['program.exe', '', 'a b', '&', '%', '!', '\u00e7\u4e2d', 'a"b', 'a b\\', '\\"'];
    var count = GM.CreateVariable(4);
    var argv = shell.CommandLineToArgvW(GM.CreateVariable(args.map(updater.quote).join(' '), { wide: true }), count);
    assert(argv.Val != 0, 'CommandLineToArgvW');
    try
    {
        assert(count.toBuffer().readUInt32LE(0) == args.length, 'argv count');
        for (var i = 0; i < args.length; ++i)
        {
            assert(argv.Deref(i * GM.PointerSize, GM.PointerSize).Deref().Wide2UTF8 == args[i], 'argv round trip ' + i);
        }
    }
    finally { kernel.LocalFree(argv); }
    var rejected = false;
    try { updater.quote('a\0b'); } catch (e) { rejected = true; }
    assert(rejected, 'NUL rejected');
    console.log('PASS: argv round trips and NUL rejection');
    done();
}
try
{
    var manager = require('service-manager').manager, service;
    switch (config.action)
    {
        case 'Unit': unit(); break;
        case 'Install':
            manager.installService({ name: 'ma-031-MeshTest', displayName: 'ma-031-MeshTest', target: 'MeshService64',
                servicePath: process.execPath, installPath: config.directory, startType: 'DEMAND_START', failureRestart: 0,
                parameters: ['--meshServiceName="ma-031-MeshTest"'] });
            service = manager.getService('ma-031-MeshTest');
            try { service.start(); } finally { service.close(); }
            done(); break;
        case 'Update':
            require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target);
            done(); break;
        case 'Reject':
            var rejected = false;
            try { require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target); }
            catch (e) { console.log('EXPECTED: ' + e); rejected = true; }
            assert(rejected, 'launcher must reject'); done(); break;
        case 'Unreadable':
            var unreadable = false;
            try { fs.readFileSync(config.candidate); } catch (e) { unreadable = true; }
            assert(unreadable, 'ACL must deny actual updater token');
            var denied = false;
            try { require('windows-service-update').start('ma-031-MeshTest', config.candidate, config.target); }
            catch (e) { denied = true; }
            assert(denied, 'unreadable candidate rejected'); done(); break;
        case 'Uninstall':
            service = manager.getService('ma-031-MeshTest');
            function uninstall(error)
            {
                service.close();
                if (error) { done(error); return; }
                try { manager.uninstallService('ma-031-MeshTest'); done(); } catch (e) { done(e); }
            }
            if (service.status.state == 'STOPPED') { uninstall(); }
            else { service.stop().then(function () { uninstall(); }, uninstall); }
            break;
        default: throw new Error('Unknown test action');
    }
}
catch (error) { done(error); }
