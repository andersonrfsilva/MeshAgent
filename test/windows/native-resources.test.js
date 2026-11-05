'use strict';

var fs = require('fs');
function assert(value, message)
{
    if (!value) { throw new Error(message); }
}
function loadModule(name, dependencies)
{
    var module = { exports: {} };
    var source = fs.readFileSync('modules/' + name + '.js').toString();
    var localRequire = function (key)
    {
        if (Object.prototype.hasOwnProperty.call(dependencies, key)) { return dependencies[key]; }
        return require(key);
    };
    new Function('require', 'module', 'exports', 'console', source)(localRequire, module, module.exports,
        { info1: function () {} });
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
