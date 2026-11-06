# Plan 009: Launch desktop notifications without a root shell

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update this plan's status row in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/toaster.js modules/toaster-notify-args.js test/toaster-notify-args.test.js microscript/ILibDuktape_Polyfills.c plans/README.md`
> If an in-scope file changed, compare the Current state excerpts with live code. Stop on an unexplained mismatch; generated embedding/index changes from another plan require comparison, not blind replacement.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: MED
- **Depends on**: none
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

The root notification fallback interpolates session-controlled strings into a shell command. Quoting title and caption with single quotes inside a double-quoted `su -c` command does not prevent shell expansion. Launching the executable with argument and environment arrays removes that command-injection boundary without changing notification behavior.

## Current state

`modules/toaster.js` selects the logged-in session, then launches a notification. These are the actual vulnerable lines:

```javascript
// modules/toaster.js:179-181
var xdg = require('user-sessions').findEnv(retVal.consoleUid, 'XDG_RUNTIME_DIR'); if (xdg == null) { xdg = ''; }
retVal.child = require('child_process').execFile('/bin/sh', ['sh']);
retVal.child.stdin.write('su - ' + retVal.username + ' -c "export DISPLAY=' + retVal.xinfo.display + '; export XDG_RUNTIME_DIR=' + xdg + '; notify-send \'' + retVal.title + '\' \'' + retVal.caption + '\'"\nexit\n');
```

The non-root branch already uses a direct executable and explicit argv[0]:

```javascript
// modules/toaster.js:186
retVal.child = require('child_process').execFile(require('message-box').notifysend.path, ['notify-send', retVal.title, retVal.caption]);
// modules/message-box.js:404
ret.child = require('child_process').execFile(this.zenity.path, parms, { uid: uid, env: { XAUTHORITY: xinfo.xauthority ? xinfo.xauthority : "", DISPLAY: xinfo.display } });
// modules/clipboard.js:316
ret.child = require('child_process').execFile(wl.paste, ['wl-paste', '--no-newline'], { uid: id, env: lin_wayland_env(id) });
```

Important runtime difference: this is Duktape, not Node. `execFile` takes argv including argv[0]. It supports `uid` and `env`, but does not parse a `gid` option:

```c
// microscript/ILibDuktape_ChildProcess.c:543
uid = Duktape_GetIntPropertyValue(ctx, i, "uid", -1);
// microscript/ILibDuktape_ChildProcess.c:548-551
if (duk_has_prop_string(ctx, i, "env"))
{
	int ecount = 0;
	duk_get_prop_string(ctx, i, "env");
// microstack/ILibProcessPipe.c:1012
ignore_result(setuid((uid_t)UID));
```

Consequently, do not paste Node's `[title, caption]` argv or pretend `{ gid: ... }` drops groups. Reuse the existing session-user idiom for this shell-removal fix. The current process launcher does not establish supplementary-group isolation or check `setuid` success; that limitation remains and must be reported, not silently described as complete privilege isolation.

JavaScript modules use plain ES5, the repository's `promise`, and flat embedded module names such as `require('toaster-notify-args')`. Do not add Node-only runtime APIs. `readme.md:147-151` documents GUI-capable console testing with `./MeshAgent --selfTest=1`. `.github/PULL_REQUEST_TEMPLATE.md:25-26` requires re-embedding changed modules in `microscript/ILibDuktape_Polyfills.c`.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Syntax | `node -c modules/toaster.js && node -c modules/toaster-notify-args.js` | exit 0 |
| Pure helper regression | `node --test test/toaster-notify-args.test.js` | all cases pass |
| Build embedded code | `make linux ARCHID=6` | exit 0 |
| Optional clean rebuild | `make clean && make linux ARCHID=6` | exit 0 |
| Existing functional smoke | `./MeshAgent --selfTest=1` | self-test completes on configured test installation |

The Linux target is defined at `makefile:857-858`; `make clean` at `makefile:762`. No dependency installation is needed for the JavaScript helper test.

## Scope

**In scope**:
- `modules/toaster.js`.
- `modules/toaster-notify-args.js` (create pure ES5 argv helper).
- `test/toaster-notify-args.test.js` (create Node test).
- `microscript/ILibDuktape_Polyfills.c` (generated embedding only).
- `plans/README.md` (status only, if delegated).

**Out of scope**:
- Windows toast handling, macOS notifications, Zenity fallback behavior.
- `ILibDuktape_ChildProcess.c` and `ILibProcessPipe.c`: adding gid support or changing global spawn semantics.
- `message-box.js` and `clipboard.js`: references, not edit targets.
- Installing desktop packages or changing production session settings.

## Git workflow

Use branch `advisor/009-toaster-shell-injection`. Commit one logical fix with tests and embedding, for example `toaster: avoid shell interpolation in notifications (#009)`. Preserve existing user changes. Do not push or open a PR unless instructed.

## Steps

### Step 1: Add a literal argv helper and regression cases

Create a flat, pure ES5 `modules/toaster-notify-args.js` exporting `buildNotifyArgs(title, caption)`. Return `['notify-send', '--', title, caption]`: argv[0] is required here; `--` prevents a leading dash in the title becoming an option. Do not escape, evaluate, trim, or join title/caption. The test imports this helper directly by relative path from Node, not the Duktape toaster module. Assert exact array equality for normal strings, empty strings, Unicode, apostrophes, double quotes, semicolons, newlines, dollar expansions, backticks, and a title beginning `--`.

**Verify**: `node -c modules/toaster-notify-args.js && node --test test/toaster-notify-args.test.js` → exit 0 and all literal arguments preserved.

### Step 2: Replace the root shell fallback with a direct launch

In the notify-send branch only, replace `/bin/sh` and the `stdin.write` command with direct `execFile`. Use `require('message-box').notifysend.path` rather than assuming `/usr/bin/notify-send`; this preserves the existing executable discovery. Use the helper in both root and non-root notify-send branches. For root, pass `{ uid: retVal.consoleUid, env: env }`. Populate `env.DISPLAY` from `retVal.xinfo.display`, `env.XDG_RUNTIME_DIR` from `findEnv(consoleUid, 'XDG_RUNTIME_DIR')`, and `env.DBUS_SESSION_BUS_ADDRESS` from that same user's environment when present. Include XAUTHORITY from xinfo when present, matching the sibling idiom. Omit absent optional environment keys instead of emitting the string `undefined`; do not inherit root's session bus address. Preserve the existing child object, descriptor metadata, exit handlers, promise settlement, and error path. Do not pass an unsupported gid option. Keep username discovery if other toaster branches still use it; remove it only if truly dead across this file.

**Verify**: `node -c modules/toaster.js && node --test test/toaster-notify-args.test.js` → exit 0. `rg -n "su - |export DISPLAY=" modules/toaster.js` → no matches in the notify-send branch.

### Step 3: Re-embed and exercise a Linux desktop

Embedding procedure: in a disposable Duktape console rooted at this repository, use the existing `code-utils` module. `modules/code-utils.js:173` defaults to `microscript/ILibDuktape_Polyfills.c`; `:231` calls `writeExpandedModules(options)`; `:332-333` calls `readExpandedModules(options); insertCompressed(options);`. Set `options = { filePath: 'microscript/ILibDuktape_Polyfills.c', expandedPath: '/tmp/meshagent-009-embed', modulesPath: '/tmp/meshagent-009-embed' }` with a fresh temporary directory. Call `require('code-utils').expand(options)`, overwrite only the expanded `toaster.js` with the edited module, add `toaster-notify-args.js`, then call `require('code-utils').shrink(options)`. Expansion preserves every existing embedded module; never shrink a directory containing only the two changed modules. `modules/code-utils.js:366` writes `options.modulesPath + '/embedded.info'`, which stays temporary with these options. Remove the temporary directory after reviewing the generated change. If no Duktape execution environment is available, report embedding/build behavior as unverified and do not claim the embedded deliverable complete.

Use the repository's module embedding workflow; include the new flat helper alongside toaster. Do not hand-edit encoded payloads. For a disposable Linux desktop, log in as a normal user, confirm notify-send exists and a notification service runs, and use a test agent running as root. Select the existing broken/old-Zenity notify-send branch using a disposable console session's module state, not permanent source changes. Invoke `require('toaster').Toast(title, caption)` after confirming the exported spelling in live source. Send a normal notification, then strings containing literal quotes, `$HOME`, backticks, semicolons, newlines, and a leading dash. Observe literal text and the usual completion behavior. Compare the child process UID to the console UID with `ps -o pid,uid,gid,args -p <child-pid>` while the child is alive, or trace exec credentials on the disposable agent. Repeat without root. Do not use destructive injection payloads. Restore temporary module state.

**Verify**: `make linux ARCHID=6` → exit 0. Run `./MeshAgent --selfTest=1` on the configured disposable installation → completes. Record the manual notification results separately; the generic self-test is not proof of this specific branch. No desktop/server available means **report as unverified**, not STOP.

## Test plan

The new Node `node:test` file tests only the pure helper and uses built-in `assert`; no Duktape emulation is required. Cover exact argv[0], option delimiter, and every hostile-text case above. The desktop check must verify the root fallback, non-root behavior, literal rendering, no shell child, and promise completion. A syntax check alone cannot prove command safety or UID transition.

## Done criteria

- [ ] Both JavaScript syntax commands exit 0.
- [ ] The helper tests pass without installed dependencies.
- [ ] No notify-send path builds a shell command or writes to shell stdin.
- [ ] argv[0], `--`, session UID, and session environment are present in the direct-launch path.
- [ ] Embedding includes both changed/new modules and the Linux build exits 0.
- [ ] Desktop verification result or explicit unverified reason is recorded.
- [ ] Only scoped files changed; index status updated if assigned.

## STOP conditions

Stop and report if the direct `execFile` API or session lookup no longer matches the excerpts; if notification completion requires a shell-specific feature that cannot be preserved by the existing child events; if the task requires a true gid/group privilege-drop guarantee; if an out-of-scope source edit becomes necessary; or if a verification command fails twice after a reasonable fix. Missing docs, unavailable Windows/macOS builders, or no live desktop/server are **report as unverified**, not STOP conditions.

## Maintenance notes

The PR template requires module re-embedding, including new flat-basename helpers. Keep hostile strings as arguments, never shell-escaped strings. Reviewers must distinguish shell-injection removal from the existing unchecked uid-only process transition. Do not claim gid isolation or cross-platform runtime coverage from this Linux change. If `execFile` later adopts Node argv semantics, update this helper and its tests together.
