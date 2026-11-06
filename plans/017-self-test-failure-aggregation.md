# Plan 017: Make JavaScript self-test failures fail CI

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless a reviewer dispatched you and told you they maintain the index. The index is administrative scope only.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- test/self-test.js modules/agent-selftest.js test/selftest-results.js test/selftest-results.test.js docs/testing/UnitTests.md`
> If any in-scope file changed since this plan was written, compare the "Current state" excerpts against the live code before proceeding; on a mismatch, stop and report. Also inspect uncommitted changes and preserve other people's work.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: LOW
- **Depends on**: none
- **Category**: tests
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

The JavaScript self-tests can print failures and still terminate successfully. WebRTC timeouts and invalid digest responses can even be treated as successful tests. A structured result collector, real assertions, and explicit exit codes make these tests usable as CI gates without changing their interactive workflows.

## Current state

These scripts execute inside the agent's Duktape runtime, not Node. `docs/testing/UnitTests.md:10-16` says:

```text
which then runs it, in a Duktape JavaScript environment.

By itself, the Mesh Agent provides a Node like environment for the JavaScript Mesh Core to run.
It doesn't actually utilize node, such that the Mesh Agent can be as compact as possible to be able to run
in a diverse set of environments as possible, from computers, to routers, etc.
```

- `test/self-test.js` is the simulated-server harness. `docs/testing/UnitTests.md:30` documents running the agent with the script path. Lines 34-37 require `AgentsFolder` and explain that the default run installs an agent service.
- `modules/agent-selftest.js` is the stand-alone/IPC self-test module. `readme.md:138-151` documents copying this module beside an agent that previously connected to a server, then running:

```text
./MeshAgent --selfTest=1
```

Do not confuse these entry points. Neither script is a Node test. Live runs can install/uninstall a test service, restart a core, and require GUI interaction.

### False success and discarded failures

`test/self-test.js:947-953` sends both outcomes through the same cleanup:

```javascript
            process.stdout.write('\nTesting Complete\n\n');
            endTest();
        }).catch(function (e)
        {
            process.stdout.write('\nTesting Failed (' + e + ')\n\n');
            endTest();
        });
```

`test/self-test.js:1865-1875` defines `endTest()`; it removes the client's `end` listeners, calls `require('agent-installer').fullUninstall(paramsString)`, and restores stdout. Preserve cleanup before exiting. Selected-test branches at `test/self-test.js:772-821` also use argument-free cleanup, for example:

```javascript
            WebRTC_Test().finally(function () { endTest(); });
```

`test/self-test.js:1560`, `:1577`, and `:1595` accept any digest response:

```javascript
    sendEval("req.on('response', function (imsg) { selfTestResponse('digest', true); });");
        sendEval("req.on('response', function (imsg) { selfTestResponse('digest_auth', true); });");
        sendEval("req.on('response', function (imsg) { selfTestResponse('digest_authint', true); });");
```

The actual expected response is defined at `test/self-test.js:380-384`:

```javascript
                if (imsg.Digest_ValidatePassword(digest_password))
                {
                    rsp.statusCode = 200;
                    rsp.setHeader('Content-Type', 'text/html');
                    rsp.end('<html>Success!</html>');
```

`test/self-test.js:1614-1618` resolves a WebRTC timeout:

```javascript
    promises.webrtc_test.timeout = setTimeout(function ()
    {
        process.stdout.write('\n *TIMEOUT*\n');
        promises.webrtc_test.resolve();
    }, testTimeout * 1000);
```

`test/self-test.js:1693-1696` prints a failed clipboard write and returns. The later mismatch at `:1703-1712` also does not reject:

```javascript
        if (v.data == global._cliptest)
        {
            process.stdout.write('\r   Clipboard Test..........................................[OK]      \n');
        }
        else
        {
            process.stdout.write('\r   Clipboard Test..........................................[FAILED]  \n');
            process.stdout.write('      => Expected: ' + global._cliptest + '\n');
            process.stdout.write('      => Received: ' + v.data + '\n');
        }
```

`test/self-test.js:1993-1999` does not aggregate local assertions:

```javascript
if (localOnly)
{
    console.log('Running Local Tests');
    eventtests();
    promisetest();

    process.exit();
```

The four assertions at `test/self-test.js:2046-2064` only print their result. Their exact predicates are:

```javascript
    res = (global.evresults.A==3 && global.evresults.B==1) ? 'OK' : 'FAILED'
    res = (global.evresults.B_Trig == 1) ? 'OK' : 'FAILED';
    res = (global.evresults.A_Rem == 2 && global.evresults.B_Rem == 1) ? 'OK' : 'FAILED';
    res = (global.evresults.A_Res == 'A12122') ? 'OK' : 'FAILED';
```

`test/self-test.js:2077-2105` prints promise observations without assertions:

```javascript
    ret.then(function () { res += '1'; }).
    then(function () { res += '2'; }).
    then(function () { res += '3'; });

    ret.resolve();
    console.log(res);
```

The second case prints before and after resolving `ret2` (`:2091-2094`). The last case reuses that already-settled `ret2` (`:2099-2105`):

```javascript
    ret.then(function () { res += '1'; }).
    then(function () { return (ret2); }).
    then(function () { res += '3'; }).catch(function (){ res += 'E'; });

    ret.resolve();
    ret2.reject('nope');
    console.log('X: ' + res);
```

`modules/agent-selftest.js:319-327` exits identically after success and rejection:

```javascript
            .then(function ()
            {
                console.log('End of Self Test');
                process._exit();
            })
            .catch(function (v)
            {
                console.log(v);
                process._exit();
```

The dump-only branch repeats this at `modules/agent-selftest.js:290-300`. Setup failures also call `_exit()` at `:208`, `:215`, `:232`, and `:262`. Cleanup is not optional: `modules/agent-selftest.js:436-440` explains and performs IPC core restoration:

```javascript
    if (!localmode)
    {
        // We're restarting the core, to undo the changes that were made to the core, to run the self-test.
        this.consoleCommand("eval require('MeshAgent').restartCore();");
    }
```

### Conventions and compatibility constraints

Use the existing `require('promise')` implementation, not native promises, async functions, or Node libraries. `test/self-test.js:286-288` shows the timeout convention:

```javascript
function addTimeout(prom)
{
    prom.timeout = setTimeout(function (p) { p.reject('Timeout'); }, testTimeout * 1000, prom);
```

The result dispatcher at `test/self-test.js:702-715` clears timers and resolves/rejects named promises according to `j.result === true`. Keep that protocol.

`modules/agent-selftest.js:49-55` parses `name=value`, not two-token arguments:

```javascript
            for (i = 0; i < this.length; ++i)
            {
                if (this[i].startsWith(name + '='))
                {
                    ret = this[i].substring(name.length + 1);
                    if (ret.startsWith('"')) { ret = ret.substring(1, ret.length - 1); }
                    return (ret);
```

Therefore `--json <path>` requires explicit parsing; calling `getParameter('json')` alone is insufficient.

`test/self-test.js:727-765` branches early for PrivacyBar and console, and waits for stdin in Delay mode. `:114` currently recognizes lowercase `console`; preserve existing spelling and behavior, including the user-facing Console mode. Do not change option case handling in this plan.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent` unless a command explicitly says otherwise.

| Purpose | Command | Expected on success |
|---|---|---|
| Drift | `git diff --stat 0e6b4f7..HEAD -- test/self-test.js modules/agent-selftest.js test/selftest-results.js test/selftest-results.test.js docs/testing/UnitTests.md` | No unexplained drift |
| Working tree | `git status --short` | Existing changes identified and preserved |
| Script syntax | `node -c test/self-test.js && node -c modules/agent-selftest.js` | Exit 0; syntax only, no agent code execution |
| Pure helper syntax | `node -c test/selftest-results.js` | Exit 0 |
| New isolated unit tests | `node --test test/selftest-results.test.js` | All tests pass; neither agent entry point imported |
| Documentation gate | `grep -nE -- '--json|exit code|not run|selftest-results' docs/testing/UnitTests.md` | Documents JSON, exit codes, companion helper, and live-run limits |
| Patch hygiene | `git diff --check` | Exit 0 |

No install, dependency addition, C build, or package-manager command is required. The Node test command is for a new pure helper test, not an existing repository suite. Do not report it as already exercised.

Documented live invocations are `./MeshAgent --selfTest=1` beside a prepared binary and `MeshAgent test/self-test.js --AgentsFolder=<MeshCentral-agents-path>` with an actual executable path substituted. They are not automatic verification commands: report installed-agent execution as **not run** for this handoff. Never run either entry point with Node.

## Scope

**In scope** (implementation files only):
- `test/self-test.js`
- `modules/agent-selftest.js`
- `test/selftest-results.js` (create; pure ES5 CommonJS collector)
- `test/selftest-results.test.js` (create; Node test runner, pure helper only)
- `docs/testing/UnitTests.md`

**Out of scope**:
- C harness work; plan 001 excludes these JavaScript tests and is not a dependency.
- Native runtime, promise implementation, installer, protocol, and production agent modules other than the named self-test module.
- CI pipeline changes, dependency additions, new test frameworks, real service installation, or live-server setup.
- Changes to `--Console`/existing `--console`, `--PrivacyBar`, or `--Delay` interaction, timing, and cleanup behavior.
- Editing `readme.md`; its invocation is context, while new operational documentation belongs in UnitTests.md.

## Git workflow

- Create branch `advisor/017-self-test-failure-aggregation` after inspecting the working tree. Do not overwrite unrelated changes.
- Commit logical units: collector/tests, runner integration, documentation.
- Match observed short subsystem-prefixed subjects, for example existing `dgram: bind to all interfaces when no address is given (#450)`. Suggested subject: `tests: aggregate JavaScript self-test failures`.
- Do not push or open a PR unless the operator instructs it.

## Steps

### Step 1: Add the pure result collector and isolated tests

Create `test/selftest-results.js` using only ES5 syntax and plain CommonJS exports. It must not access Duktape natives, filesystem, process, timers, or either self-test entry point. Export a factory returning a `results` array, a `record(name, ok, detail)` method, and a `summary()` method. Each row is exactly `{name, ok, detail}`; use a Boolean outcome and a string detail, including an empty string for an ordinary pass. Summary is `{results, total, passed, failures, exitCode}` with `exitCode` equal to `failures ? 1 : 0`. Return a snapshot so later records cannot change an already-serialized report.

Record each named assertion once at its owning boundary. Do not count both a failing leaf assertion and its enclosing suite rejection as two failures; record an enclosing failure only when no child already represents that failure. Do not insert successful rows for tests never executed after a prerequisite failure. Existing platform-not-supported paths remain non-failing, with an explicit `not supported: ...` detail; explain that compatibility convention in the docs rather than claiming the capability passed.

Create `test/selftest-results.test.js` using Node's built-in `node:test` and `node:assert/strict`. There is no supplied existing pure-helper test exemplar: keep the new harness small, and do not import the Duktape entry points as a substitute for integration tests. Cover empty, one pass, one failure, mixed outcomes, failure followed by pass, independent collectors, snapshot isolation, detail serialization, and exact exit-code mapping. The empty collector maps to 0, but runner startup failures must explicitly record a failed row.

**Verify**: `node -c test/selftest-results.js && node --test test/selftest-results.test.js` → exit 0; all listed collector cases pass without agent dependencies.

### Step 2: Wire results, JSON output, and finalization into both runners

Load the same helper from both runners, not two drifting copies. Keep it at `test/selftest-results.js` in the repository. The script runner loads its sibling helper. The self-test module loads the companion `selftest-results` module through the agent's existing module loader. For copied stand-alone deployment, document copying the helper beside `agent-selftest.js` and the executable; do not require the entire repository on deployed machines. Inspect the existing loader's lookup conventions before choosing the exact require spelling. Do not change native loader code or introduce bundling. If existing lookup cannot support the companion module, stop and report that concrete incompatibility.

Initialize collection before automated argument/setup checks. Parse `--json <path>` explicitly in both runners; accept a nonempty following path and reject missing values as a failed argument result. Optionally accept existing-style `--json=<path>` using the same implementation, but do not require it instead of the specified two-token syntax. Keep human output. Add help text where the script already lists options.

Introduce one idempotent automated finalizer per entry point. It must preserve cleanup, print totals, synchronously write JSON when requested, then call `process.exit(failures ? 1 : 0)`. Check the agent's existing `exit`/`_exit` bindings before replacing exits; never bypass necessary IPC/core cleanup or terminate the target service instead of the runner. Keep interactive `endTest()` callers on their existing behavior; route automated callers through a separate finalizer or an explicit automated flag. Do not make Console or PrivacyBar terminate as an empty test suite. Delay must still wait for stdin before the ordinary suite starts.

Use the existing Duktape filesystem API for the report, not Node-only options. The JSON document is the collector summary, UTF-8, with deterministic result order. Write it after cleanup completes and before exit. On report-write or cleanup failure, add a named failed result, print the updated summary/error to stderr/stdout as supported, and exit 1; never silently succeed. Do not repeatedly attempt to write an unwritable path. Ensure the summary is visible even where the suite temporarily disables console output.

Inventory all automated completion and rejection paths in both files, including individual selectors, full suites, local tests, dump-only tests, and startup failures. Record pass/fail for each executed test boundary and each explicit assertion. Propagate failure through existing chains instead of swallowing it. Keep dependency order and fail-fast behavior where later tests require earlier state; aggregation does not mean attempting unsafe dependent operations after failure. Preserve cleanup on both success and rejection, including module IPC restoration in `completed()`.

**Verify**: `node -c test/self-test.js && node -c modules/agent-selftest.js && node --test test/selftest-results.test.js` → exit 0. `git diff --check` → exit 0. These gates do not prove Duktape loading or runtime exit behavior; report those live checks as not run.

### Step 3: Make false-success assertions real failures

In `WebRTC_Test()`, reject on timeout with a diagnostic naming WebRTC and timeout duration. Keep clearing the timeout on terminal success and failure. Prevent late callbacks from recording a second outcome after settlement.

For all three digest cases, collect response chunks and wait for `end`. Only send `selfTestResponse(id, true)` when `imsg.statusCode === 200` and the full body is exactly `<html>Success!</html>`. A wrong status, wrong body, request/response error, or timeout must reject with useful sanitized detail. Never include randomized credentials or full authentication headers in result details. Keep the server-side QOP checks. Link the basic, auth, and auth-int operations through returned promises or explicit rejection propagation so failure in the first two cannot leave the returned auth-int promise waiting forever. Preserve bounded timeout behavior using the existing promise/timer conventions.

In `Clipboard_Test()`, reject a failed set operation immediately; do not fall through with undefined `v`. Reject readback mismatches instead of merely printing them. Preserve the existing unsupported-X11 path and label its result as not supported.

For `eventtests()`, retain the four existing predicates and add named result rows for each. For `promisetest()`, assert the ordinary chain yields `123`, the pending nested promise yields `1` before resolution and `13` afterward, and a fresh rejected nested promise yields `1E`. Create a fresh `ret2` for the rejection case; the current reused fulfilled promise cannot test rejection. Return/await completion using the agent promise implementation before local finalization; do not use Node scheduling assumptions. Record unexpected rejections as failures. Convert other printed automated assertion failures, such as invalid service JSON, into failed results rather than successful continuation.

**Verify**: `node -c test/self-test.js && node -c modules/agent-selftest.js && node --test test/selftest-results.test.js` → exit 0. `git diff --check` → exit 0. Inspect the changed timeout, response, clipboard, and local assertion branches in the diff; each must reject or record failure rather than only printing. Runtime fault injection is not established by syntax checks and must be reported as not run.

### Step 4: Document the CI contract and hand off evidence

Update `docs/testing/UnitTests.md` with both invocation families from Current state. Explain that the standalone module needs the companion `selftest-results.js` copied from `test/` beside the deployed module/binary. Show `--json <path>` examples for both entry points, with placeholders rather than real local credentials or paths.

Document: automated pass exits 0; any recorded test, setup, cleanup, or report-write failure exits 1; JSON is written before exit when possible; aborted dependent tests are not fabricated as passes; existing unsupported-platform results are explicitly labeled. Describe the summary schema and one pass/fail example. State that Console and PrivacyBar remain interactive and Delay retains its prompt. Distinguish syntax checking, pure-helper unit tests, and agent-runtime integration. Explicitly record the live installed-agent run as not run in the execution report.

Run the final gates once after all edits. Update only this plan's index row unless the dispatcher maintains the index. Report changed files, command outcomes, and the runtime limitations without claiming the native tests ran.

**Verify**: `grep -nE -- '--json|exit code|not run|selftest-results' docs/testing/UnitTests.md` → matches all four topics. `node -c test/self-test.js && node -c modules/agent-selftest.js && node --test test/selftest-results.test.js && git diff --check` → exit 0. `git status --short` → only scoped implementation changes and the authorized index update, apart from preserved pre-existing work.

## Test plan

- `test/selftest-results.test.js`: pure collector cases listed in Step 1, including JSON round-trip of failure detail and failure permanence after a later pass.
- Never load `test/self-test.js` or `modules/agent-selftest.js` in a Node test. Their `promise`, `MeshAgent`, service, GUI, and WebRTC facilities are agent runtime APIs.
- Syntax gate: `node -c test/self-test.js && node -c modules/agent-selftest.js`.
- Unit gate: `node --test test/selftest-results.test.js`.
- Runtime cases for a separately authorized prepared agent: clean automated run returns 0; forced WebRTC timeout returns 1; digest 401/wrong-body/response error returns 1; clipboard mismatch returns 1; forced local predicate failure returns 1; module rejection returns 1; JSON agrees with printed totals and status; unwritable JSON destination returns 1; Console/PrivacyBar/Delay retain their interactions.
- Those agent cases are a handoff matrix, not a request to install/start an agent here. Report them as not run. Missing live infrastructure is not a STOP condition.

## Done criteria

- [ ] Both `node -c` commands exit 0.
- [ ] `node --test test/selftest-results.test.js` exits 0 and covers every Step 1 case.
- [ ] Both automated entry points use `{name, ok, detail}` rows and the same summary/exit-code contract.
- [ ] Every executed automated assertion has a recorded outcome; skipped dependent work is not reported as passing.
- [ ] Digest responses require status 200 and exact completed body; earlier digest failures reach finalization.
- [ ] WebRTC timeout and clipboard mismatch reject; local assertions influence final status.
- [ ] JSON output, startup failures, cleanup failures, and report-write failures reach explicit final exit status.
- [ ] Cleanup precedes final exit and runs at most once; interactive behavior is unchanged.
- [ ] Documentation gate and `git diff --check` pass.
- [ ] No out-of-scope implementation files changed; index row updated or dispatcher ownership recorded.
- [ ] Execution report explicitly labels agent-runtime verification as not run, rather than treating Node syntax or helper tests as runtime proof.

## STOP conditions

Stop and report, rather than improvising, if:

- Current-state excerpts no longer match the in-scope files after drift review.
- The existing agent module loader cannot load the documented companion collector without changing native code or deployment machinery outside scope.
- `process.exit(code)` cannot preserve the runner's existing shutdown behavior, or the runtime discards the requested exit code and fixing it requires native changes.
- Installer cleanup or module IPC restoration requires an out-of-scope API change to finish before exit.
- A verification gate fails twice after a reasonable fix attempt.
- Correct aggregation requires changing the native promise implementation, production protocol, or another out-of-scope file.

An absent installed agent, GUI session, or MeshCentral server is not a STOP condition. Finish the reachable static/unit work and report live checks as not run.

## Maintenance notes

New automated tests must register outcomes instead of printing success/failure alone. Keep the helper ES5-only so Node tests and Duktape use the same collector. Review promise-return paths carefully: recording a failure is insufficient if a pending chain prevents finalization. Any change to digest server response content must update its client expectation together. Review cleanup ordering, copied-module deployment, and interactive early-return branches particularly closely. Native harness work and live integration infrastructure remain outside this plan.
