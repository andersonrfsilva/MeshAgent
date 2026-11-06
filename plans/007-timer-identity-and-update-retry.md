# Plan 007: Separate GC timers from connection retries and cancel stale pong timers

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm its expected result. Stop and report when a STOP condition occurs; do not improvise. Update the status row in `plans/README.md` unless a reviewer maintains that index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/agentcore.c test/native/test_timer_identity.c test/native/test_parsers.c makefile plans/007-timer-identity-and-update-retry.md plans/README.md`
> Compare changed code with the excerpts. Additive harness changes from plan 001 are expected. Earlier plans may edit adjacent authentication code; do not overwrite them.

## Status

- **Priority**: P2
- **Effort**: S
- **Risk**: LOW
- **Depends on**: plans/001-*.md (native timer regression test)
- **Category**: bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

The lifetime scheduler identifies timers by their data pointer, not their callback. Reconnect scheduling currently removes the periodic heap-GC timer because both use the agent pointer. An outstanding pong timeout can also survive a disconnect and affect the next connection. Separately, POSIX update retries wait 100 seconds where Windows waits 100 milliseconds.

## Current state

`microstack/ILibParsers.c:7836-7848` implements the scheduler and removes an existing identity before adding:

```c
ILibLifeTime_Remove(LifetimeMonitorObject, data);
```

Removal is thread-sensitive: `microstack/ILibParsers.c:8038-8065` checks `ILibIsRunningOnChainThread(...)` and enqueues off-thread deletion. Native tests must perform replacement assertions on the running chain thread, not immediately after off-thread additions. `microstack/ILibParsers.h:1452,1459` exports `ILibLifeTime_GetExpiration` and `ILibLifeTime_Count`; `:1187-1190` provides `ILibChain_RunOnMicrostackThreadEx`.

`meshcore/agentcore.c:127-128` already uses byte-offset timer identities:

```c
#define Agent2PingData(ptr) ((void*)((char*)(ptr)+1))
#define PingData2Agent(data) ((MeshAgentHostContainer*)((char*)(data)-1))
```

The GC callback casts timer data straight to an agent at `meshcore/agentcore.c:6353` and schedules itself at `:6375`:

```c
ILibLifeTime_AddEx(ILibGetBaseTimer(agent->chain), agent, 2000, MeshAgent_HeapGcTimerSink, NULL);
```

Initial GC scheduling uses `agentHost` identically at `:6481`. Reconnect at `:4597` uses the same identity:

```c
ILibLifeTime_AddEx(ILibGetBaseTimer(agent->chain), agent, delay, (ILibLifeTime_OnCallback)MeshServer_ConnectEx, NULL);
```

Network-change handling at `:4907-4910` removes `agentHost`, then adds another reconnect timer. Windows lockout retry sites at `:4257` and `:4335` also use `agent`. These retries represent one pending connection attempt and should remain mutually replacing.

Update retry delay (`meshcore/agentcore.c:3614-3620`):

```c
while (util_appendfile(updateFilePath, cmd + 4, cmdLen - 4) == 0 && ++retryCount < 4)
{
#ifdef WIN32
	Sleep(100);
#else
	sleep(100);
#endif
```

Pong scheduling and existing cancellation (`meshcore/agentcore.c:3666,3678`):

```c
ILibLifeTime_Add(ILibGetBaseTimer(agent->chain), Agent2PingData(agent), 5, MeshServer_ControlChannel_IdleTimeout_PongTimeout, NULL);
```
```c
ILibLifeTime_Remove(ILibGetBaseTimer(agent->chain), Agent2PingData(agent));
```

The timeout callback disconnects `agent->controlChannel` at `:3653-3654`. The disconnection case at `:3896-3944` resets connection state but never removes the pong identity. Destruction at `meshcore/agentcore.c:6649` destroys the chain before freeing the agent at `:6662`:

```c
if (agent->chain != NULL) { ILibChain_DestroyEx(agent->chain); agent->chain = NULL; }
```

Use gnu99 (`makefile:240`), tabs, and the existing Allman-brace style. Do not change scheduler semantics. Plan 001 supplies `t.h` assertions (`CHECK`, `CHECK_INT`), `TEST(name)`, `TEST_SOURCES`, and a single `main` in `test/native/test_parsers.c`.

## Commands you will need

Run from repository root. These checks were not executed by the advisor.

| Purpose | Command | Expected on success |
|---|---|---|
| Prerequisite | `make -n test` | Native harness recipe exists |
| Timer regression | `make test` | All tests pass with ASan/UBSan |
| Linux compile | `make linux ARCHID=6` | Exit 0 |
| Clean if needed | `make clean` | Exit 0 |
| Old delay | `grep -n 'sleep(100);' meshcore/agentcore.c` | No matches, exit 1 |
| Scope/hygiene | `git diff --check && git diff --name-only` | Clean patch, allowed files only |

## Scope

**In scope**:
- `meshcore/agentcore.c`
- `test/native/test_timer_identity.c` (create)
- `test/native/test_parsers.c`, `makefile` (test registration only)
- `plans/007-timer-identity-and-update-retry.md` (implementation evidence)
- `plans/README.md` (status if present)

**Out of scope**: changes to `ILibLifeTime` itself, retry backoff policy, asynchronous update redesign, GC thresholds, public agent structure layout, JavaScript, other watchdogs, and generic timer abstractions.

## Git workflow

- Branch: `advisor/007-timer-identity-and-update-retry`.
- Preserve user changes; commit logical units using `agentcore: isolate GC and connection timer identities (#007)` or the assigned issue number.
- Do not push or open a PR unless instructed.

## Steps

### Step 1: Document replacement-by-data with a native timer regression

Create `test/native/test_timer_identity.c` using `t.h`. Export `test_timer_identity()` and register it in the single runner and `TEST_SOURCES`. Create a chain, queue a setup function with `ILibChain_RunOnMicrostackThreadEx`, then run `ILibStartChain`. Within that callback use a fresh lifetime monitor from `ILibCreateLifeTime(chain)` so infrastructure timers do not affect counts.

Use a stable local byte array owned by the test until `ILibStartChain` returns. Schedule a long-delay callback with data `keys`, then replace it with a different callback and the same data: count must remain one. Add `keys + 1` and `keys + 2`: count must become three. Replace the base key again: count must stay three and the two other expirations must remain registered. Remove base key: count becomes two; remove each other key: count becomes zero. Use no-op callbacks and NULL destroy handlers; do not free interior pointers. Call `ILibStopChain(chain)` from the setup callback. Do not destroy the same chain again after `ILibStartChain` has torn it down.

This test characterizes the existing scheduler contract; it must pass without changing `microstack/ILibParsers.c`.

**Verify**: `make test` → all assertions pass, no hang and no sanitizer error.

### Step 2: Assign a distinct identity to periodic GC

Beside the existing ping macros add `Agent2GcData(ptr)` and `GcData2Agent(data)` using byte offset `+2` and `-2`, matching the existing `+1` ping idiom. These are opaque identity tokens inside the live agent allocation; never dereference or free them as standalone allocations.

Use `Agent2GcData(agent)` for GC rescheduling at `MeshAgent_HeapGcTimerSink`, and `Agent2GcData(agentHost)` for initial scheduling in `MeshAgent_Start`. Recover the real agent at callback entry with `GcData2Agent(object)`. Keep reconnect and lockout retry on the base agent identity so they still replace one another. Keep ping on offset 1. Do not convert `MeshServer_ConnectEx` itself to accept an offset pointer; it has direct callers.

**Verify**: `make linux ARCHID=6 && make test` → exit 0. `grep -n 'Agent2GcData\|GcData2Agent\|MeshAgent_HeapGcTimerSink' meshcore/agentcore.c` → macros, callback conversion, and exactly two GC schedule sites use the new identity.

### Step 3: Cancel pong on disconnection and explicitly remove identities before destruction

At the start of the `ILibWebClient_ReceiveStatus_Complete` disconnection case, before JavaScript notifications or resetting `controlChannel`, remove `Agent2PingData(agent)` from the base timer. Retain the existing cancellation on pong receipt. Guard the pong timeout's `ILibWebClient_Disconnect` call against an already NULL `controlChannel`.

In `MeshAgent_Destroy`, inside the existing non-NULL `agent->chain` block and before `ILibChain_DestroyEx`, explicitly remove base `agent`, `Agent2PingData(agent)`, and `Agent2GcData(agent)`. Do not add removals in `MeshAgent_ChainEnd`: chain destruction may already have freed the timer module when destroy events execute. Normal running-chain shutdown already destroys the scheduler and its remaining events; preserve that lifecycle. Keep all cancellation before freeing the agent.

**Verify**: `make linux ARCHID=6 && make test` → exit 0. `grep -n 'ILibLifeTime_Remove' meshcore/agentcore.c` → original pong receipt cancellation, new disconnect cancellation, and all three teardown identities are present.

### Step 4: Correct the POSIX update retry unit

Replace only `sleep(100)` in the update-block retry loop with `usleep(100000)`. Keep Windows `Sleep(100)`, the retry count, ACK behavior, and failure reporting unchanged. This is still a short blocking retry, not an asynchronous redesign.

**Verify**: `make linux ARCHID=6` → exit 0. `grep -n 'sleep(100);' meshcore/agentcore.c` → no matches; `grep -n 'usleep(100000)' meshcore/agentcore.c` → the update-block retry site is present.

### Step 5: Record timer and platform evidence

Update this plan and the index, if present. Record native scheduler coverage separately from live GC, reconnect, and update behavior. Missing live server or Windows/macOS build environment means report as unverified.

**Verify**: `git diff --check && git diff --name-only` → clean patch and no unexplained changes outside scope.

## Test plan

- `make test`: same key replaces; distinct keys coexist; removing one leaves the others; explicit removal empties the monitor. Execute assertions on the chain thread because off-thread removal is deferred.
- `make linux ARCHID=6`: compile actual Duktape-dependent `agentcore.c`; do not add it to the harness.
- With a disposable live agent/server, trigger a reconnect while GC is scheduled; confirm both GC and reconnect continue. Disconnect between ping and pong; wait over five seconds and ensure the stale timeout does not disconnect the replacement connection.
- In a disposable update test, cause three retryable append failures and observe about 100 ms per delay, not 100 seconds. Do not simulate write failures against a production agent executable.
- Record unavailable live and Windows/macOS cases as unverified. No tests or builds were run during plan writing.

## Done criteria

- [ ] Native replacement-by-data regression passes under sanitizers.
- [ ] GC uses offset 2 at both scheduling sites and converts it back at callback entry.
- [ ] Reconnect/lockout remain one base identity; pong remains offset 1.
- [ ] Disconnect removes pong; explicit teardown removes all three identities before destroying the chain.
- [ ] POSIX retry uses `usleep(100000)`; Windows remains `Sleep(100)`.
- [ ] `make linux ARCHID=6`, `make test`, and `git diff --check` exit 0.
- [ ] Outcome/index notes and unverified platform/integration cases are recorded.

## STOP conditions

Stop if plan 001's `make test` is missing, offset 2 is already used for another agent timer, or the allocation no longer permits the existing interior-pointer identity idiom. Stop if the scheduler no longer replaces by equal data or chain-thread assertions fail. Stop before changing chain destruction ownership or modifying `microstack/ILibParsers.c`. Stop after two failed verifications with a reasonable correction between attempts. Missing index documentation, absent live agent/server, or unavailable Windows/macOS builds on Linux are not STOP conditions: report as unverified.

## Maintenance notes

Reserve base/offset 1/offset 2 for connection retry/pong/GC respectively. Every future timer must choose an independent identity unless replacement is intentional. Never pass the opaque GC token to code expecting an agent without conversion. `.github/PULL_REQUEST_TEMPLATE.md:23-26` requires platform evidence and re-embedding changed `modules/` into `microscript/ILibDuktape_Polyfills.c`; this C-only change requires no embedding update.
