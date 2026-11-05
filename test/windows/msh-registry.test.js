function lockTests(source)
{
    var text = source || getJSModule('win-authenticode-opus');
    // Instrument the real module closure so the signature reader can be restored after each test.
    addModule('msh-registry-lock-under-test', text + '\nmodule.exports.runLockCase = function(signature, msh) { var original = module.exports; var originalMSH = global._MSH; try { module.exports = function() { return signature; }; module.exports.locked = original.locked; global._MSH = function() { return msh; }; original.checkMSH(); } finally { module.exports = original; global._MSH = originalMSH; } };');
    var target = require('msh-registry-lock-under-test');
    var signature = { url: 'https://example.test/?serverid=AbCd' };
    function check(msh, reject, signed)
    {
        var failed = false;
        try { target.runLockCase(arguments.length > 2 ? signed : signature, msh); }
        catch (e) { failed = true; }
        if (failed != reject) { throw new Error('Signed configuration assertion failed'); }
    }
    check(null, true);
    var invalid = [undefined, '', '   ', 0, true, {}, []];
    for (var i = 0; i < invalid.length; ++i)
    {
        check({ MeshServer: invalid[i], ServerID: 'abcd' }, true);
        check({ MeshServer: 'https://example.test/', ServerID: invalid[i] }, true);
    }
    check({ MeshServer: 'https://', ServerID: 'abcd' }, true);
    check({ MeshServer: 'https://wrong.test/', ServerID: 'abcd' }, true);
    check({ MeshServer: 'https://example.test/', ServerID: 'wrong' }, true);
    check({ MeshServer: 'https://EXAMPLE.test/', ServerID: 'aBcD' }, false);
    check(null, false, null);
    check(null, false, { url: 'https://example.test/' });
    check(null, true, { url: 'https://example.test/?serverid=' });
    console.log('lockTests PASS');
}
module.exports = { lockTests: lockTests };
