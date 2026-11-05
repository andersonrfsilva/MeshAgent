/*
Copyright 2026 Intel Corporation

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

// Pure ES5 result collector shared by test/self-test.js and modules/agent-selftest.js.
// No natives, filesystem, process or timer access, so it also runs under Node for unit tests.

function createResults()
{
    var results = [];
    return ({
        results: results,
        record: function record(name, ok, detail)
        {
            var row = { name: String(name), ok: ok === true, detail: (detail == null) ? '' : String(detail) };
            results.push(row);
            return (row);
        },
        summary: function summary()
        {
            var snap = [], i, failures = 0;
            for (i = 0; i < results.length; ++i)
            {
                snap.push({ name: results[i].name, ok: results[i].ok, detail: results[i].detail });
                if (!results[i].ok) { ++failures; }
            }
            return ({ results: snap, total: snap.length, passed: snap.length - failures, failures: failures, exitCode: failures ? 1 : 0 });
        }
    });
}

module.exports = createResults;
module.exports.createResults = createResults;
