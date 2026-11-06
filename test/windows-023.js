/* Run with MeshService64.exe -exec and load this script from disk. */
var fs = require('fs');
var firewall = (function ()
{
    var module = { exports: {} };
    eval(fs.readFileSync('C:/build/ma-023/modules/win-firewall.js').toString());
    return module.exports;
})();
var name = 'MeshTestRule023';
var owned = false;
function assert(condition, message) { if (!condition) { throw new Error(message); } }
function rejects(call)
{
    var threw = false;
    try { call(); } catch (e) { threw = true; }
    assert(threw, 'Missing mutation selector did not throw');
}
function matching()
{
    var all = firewall.getFirewallRules();
    var result = [];
    try
    {
        for (var i = 0; i < all.length; ++i)
        {
            if (all[i].DisplayName == name)
            {
                result.push({ DisplayName: all[i].DisplayName, Program: all[i].Program, Enabled: all[i].Enabled, Protocol: all[i].Protocol, direction: all[i].direction, LocalPorts: all[i].LocalPorts });
            }
        }
    }
    finally
    {
        for (var j = 0; j < all.length; ++j) { all[j]._rule.funcs.Release(all[j]._rule.Deref()); }
    }
    return result;
}
function fail(e)
{
    console.log('FAIL 023: ' + e);
    if (owned)
    {
        try { assert(firewall.removeFirewallRule(name), 'Cleanup failed'); owned = false; }
        catch (cleanupError) { console.log('CLEANUP FAILED: ' + cleanupError); }
    }
    setImmediate(function () { process.exit(1); });
}
try
{
    assert(matching().length == 0, 'Fixture already exists');
    if (process.argv.indexOf('fail') >= 0) { assert(false, 'deliberate assertion failure'); }
    firewall.addFirewallRule({ DisplayName: name, direction: 'inbound', Protocol: 'TCP', LocalPort: '47321', Action: 'allow', Program: process.execPath, Profile: 'Private', Enabled: true });
    owned = true;
    console.log('ADDED MeshTestRule023');
    var count = firewall.getRulesCount();
    rejects(function () { firewall.removeFirewallRule(undefined); });
    rejects(function () { firewall.disableFirewallRules(); });
    assert(firewall.getRulesCount() == count, 'Invalid mutations changed rule count');
    assert(matching()[0].Enabled === true, 'Invalid mutations changed fixture state');
    console.log('PASS validation');
    var events = 0;
    var p = firewall.getFirewallRulesAsync({ program: process.execPath });
    p.on('rule', function (row) { if (row.DisplayName == name) { ++events; } });
    p.then(function (rows)
    {
        var found = rows.filter(function (row) { return row.DisplayName == name; });
        assert(found.length == 1 && events == 1, 'Duplicate or missing fixture');
        assert(found[0].direction == 'inbound' && found[0].Protocol == 'TCP' && found[0].LocalPorts == '47321', 'Fixture fields differ');
        console.log('ONCE MeshTestRule023');
        firewall.disableFirewallRules(name);
        assert(matching()[0].Enabled === false, 'Explicit disable failed');
        console.log('DISABLED MeshTestRule023');
        firewall.enableFirewallRules(name);
        assert(matching()[0].Enabled === true, 'Explicit enable failed');
        console.log('ENABLED MeshTestRule023');
        var next = firewall.getFirewallRulesAsync({ program: process.execPath, noResult: true });
        var seen = 0;
        next.on('rule', function (row) { if (row.DisplayName == name) { ++seen; } });
        return next.then(function (result)
        {
            assert(result === null && seen == 1, 'noResult enumeration failed');
            console.log('PASS enumeration');
            assert(firewall.removeFirewallRule(name), 'Explicit removal failed');
            owned = false;
            assert(matching().length == 0, 'Fixture remains');
            console.log('REMOVED MeshTestRule023');
            console.log('PASS 023');
            setImmediate(function () { process.exit(0); });
        });
    }).then(null, fail);
}
catch (e) { fail(e); }
