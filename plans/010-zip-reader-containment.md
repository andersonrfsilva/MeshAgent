# Plan 010: Contain ZIP extraction and reject truncated archive metadata

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving on. Stop and report on the STOP conditions; do not improvise. Update this plan's row in `plans/README.md` unless the dispatching reviewer owns the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/zip-reader.js modules/zip-reader-validate.js test/zip-reader-validate.test.js microscript/ILibDuktape_Polyfills.c plans/README.md`
> Compare changed files with the excerpts. An unexplained source mismatch is a STOP condition. Preserve unrelated generated embedding and index changes.

## Status

- **Priority**: P1
- **Effort**: M
- **Risk**: MED
- **Depends on**: none
- **Category**: security + bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

ZIP entry names can escape the extraction destination before files or parent directories are created. Malformed metadata also causes out-of-range reads, archive-controlled allocations, unresolved promises, and leaked descriptors. Validate paths and byte ranges before side effects while retaining the Duktape streaming API.

## Current state

`modules/zip-reader.js` implements filesystem and buffer-backed ZIP reading, extraction, and stream access. Its directory creation and destination concatenation do not validate entry names:

```javascript
// modules/zip-reader.js:38-41
base += ((process.platform == 'win32' ? '\\' : '/') + tokens.shift());
if(!require('fs').existsSync(base))
{
    require('fs').mkdirSync(base);
// modules/zip-reader.js:48-49
var next = p.pending.pop();
var dest = p.baseFolder + (process.platform == 'win32' ? '\\' : '/') + next;
// modules/zip-reader.js:56
 dest = dest.split('\\').join('/');
// modules/zip-reader.js:250
if (!destFolder.startsWith('/')) { destFolder = process.cwd() + destFolder; }
```

The parser opens a descriptor before scheduling unchecked asynchronous parsing:

```javascript
// modules/zip-reader.js:362-363
ret._len = require('fs').statSync(path).size;
ret._fd = require('fs').openSync(path, require('fs').constants.O_RDONLY);
// modules/zip-reader.js:375-379
if (buffer.readUInt32LE() != CDR) { _cdr.self._rej('Parse Error'); return; }
var nameLength = buffer.readUInt16LE(28);
var efLength = buffer.readUInt16LE(30);
var comLength = buffer.readUInt16LE(32);
var name = buffer.slice(46, 46 + nameLength).toString();
// modules/zip-reader.js:411
buffer = buffer.slice(46 + nameLength + efLength + comLength);
// modules/zip-reader.js:421-423
for (i = 20; i < buffer.length; ++i)
{
    if ((record = buffer.slice(buffer.length - i)).readUInt32LE() == EOCDR)
// modules/zip-reader.js:433
require('fs').read(_eocdr.self._fd, { buffer: Buffer.alloc(record.readUInt32LE(12)), position: record.readUInt32LE(16) }, _eocdr.self._cdr);
// modules/zip-reader.js:441
require('fs').read(ret._fd, { buffer: Buffer.alloc(100), position: ret._len - 100 }, ret._eocdr);
```

No EOCD match falls through without rejection. `_cdr` ignores `err` and `bytesRead`. `zippedObject` discovers its descriptor from the first table entry (`modules/zip-reader.js:90-93`), so an empty table cannot retain ownership correctly. Local-header parsing needs the same size discipline:

```javascript
// modules/zip-reader.js:215
console.info1(buffer.readUInt32LE(0) == LFR);
// modules/zip-reader.js:228
position: _localHeaderSink.self._info.offset + 30 + buffer.readUInt16LE(26) + buffer.readUInt16LE(28)
// modules/zip-reader.js:312
var filenameLength = buffer.readUInt32LE(26);
```

The last line reads the two-byte filename-length field as four bytes in the diagnostic `readLocalHeader` path.

Exposure: `modules/update-helper.js:22-23` calls `isZip(updatePath)` and `read(updatePath)` for self-update archives supplied through the server update flow. Its `:36-47` streams one archive entry into the fixed `updatePath + '_unzipped'` path, so metadata parsing affects updates but ZIP entry traversal is not exercised by that fixed-output path. Extraction exposure is explicit in the neighboring server repository:

```javascript
// ../meshcentral/agents/meshcore.js:4340,4346
this.unzip = require('zip-reader').read(cmd.input);
zipped.extractAll(this._dest).then(function () { // finished extracting
// ../meshcentral/agents/meshcore.js:5413,5419
var prom = require('zip-reader').read(p[0].trim());
zipped.extractAll(this._dest).then(function () { sendConsoleText('finished unzipping', this.sessionid); }, function (e) { sendConsoleText('Error unzipping: ' + e, this.sessionid); }).parentPromise.sessionid = this.sessionid;
```

Use ES5 and the existing `require('promise')`/`require('stream').Duplex` conventions (`modules/zip-reader.js:20-21`). Modules are embedded by flat basename; do not use subdirectory requires. Node is only the test host for pure validation helpers, not this runtime module. `.github/PULL_REQUEST_TEMPLATE.md:25-26` requires regenerated embedding.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Syntax | `node -c modules/zip-reader.js && node -c modules/zip-reader-validate.js` | exit 0 |
| Validation regressions | `node --test test/zip-reader-validate.test.js` | all pass |
| Embedded Linux build | `make linux ARCHID=6` | exit 0 |
| Caller inventory | `rg -n "require\(['\"]zip-reader['\"]\)" modules ../meshcentral/agents` | update-helper and meshcore call sites accounted for |

The build target is `makefile:857-858`. No install step. The Node test command is for the new file, not a claim that the Duktape module runs under Node.

## Scope

**In scope**:
- `modules/zip-reader.js`.
- `modules/zip-reader-validate.js` (new flat pure ES5 helper).
- `test/zip-reader-validate.test.js` (new built-in Node tests and fixture builders).
- `microscript/ILibDuktape_Polyfills.c` (generated embedding only).
- `plans/README.md` (status if assigned).

**Out of scope**: server changes, update protocol/authentication, new ZIP64/multi-disk support, compression algorithms, archive writer, global filesystem APIs, adding dependencies, changing update-helper output naming.

## Git workflow

Use `advisor/010-zip-reader-containment`. Commit by logical unit with style `zip-reader: validate extraction paths and archive spans (#010)`. Do not push or open a PR without instruction. Preserve unrelated working-tree changes.

## Steps

### Step 1: Validate every entry name before extraction

Add pure ES5 helpers in `modules/zip-reader-validate.js`, exported through a flat require. Validate names before adding any extraction work and again at the destination join boundary. Reject NUL, absolute paths, drive-qualified/drive-relative paths, UNC paths, and any `..` segment. On POSIX reject backslashes instead of converting them into separators. On Windows recognize both separators before segment checks; reject colon-containing components to avoid drive/alternate-stream interpretation. Allow ordinary nested paths and directory markers with a trailing separator; never treat the trailing empty segment as a file. Reject an empty effective filename. Resolve the trusted base directory once with a separator-aware join; fix the missing separator in the relative-base path. Ensure every destination remains a child of that base using segment boundaries, not a raw string-prefix test. Validate the full pending list before making directories, so a late malicious entry cannot produce partial extraction before rejection.

This is lexical containment. It does not make extraction into an attacker-writable tree race-proof against symlinks. Use a fresh trusted destination for testing and document this limitation; do not claim symlink-safe extraction.

**Verify**: `node -c modules/zip-reader.js && node -c modules/zip-reader-validate.js && node --test test/zip-reader-validate.test.js` → exit 0. Tests reject `../x`, `a/../../x`, `/x`, `C:/x`, `C:x`, UNC, NUL, POSIX backslashes, and sibling-prefix tricks; accept `a/b.txt` and a safe directory marker.

### Step 2: Validate EOCD and central-directory metadata before allocation

Read exactly `Math.min(fileSize, 65535 + 22)` tail bytes from `fileSize - tailLength`. Reject files shorter than 22. Search backward only where a complete 22-byte EOCD fits. Accept a candidate only when `candidateOffset + 22 + commentLength` equals the end of the archive. Validate disk/count fields and reject unsupported multi-disk and ZIP64 sentinel values with a settled parse error. An absent valid candidate must reject, never hang.

Before allocating central-directory storage, validate `offset <= fileSize` and `size <= fileSize - offset`; additionally require the directory to end no later than the EOCD. Check read errors and exact returned byte counts. For each record require at least 46 remaining bytes and the correct signature; validate combined filename/extra/comment lengths against remaining bytes before reading or slicing. Verify advertised entry count against consumed records. Validate each local-header offset against the archive size. Use actual bytesRead, not allocation length, for parsing.

Pass archive size to `zippedObject`. In `getStream` and `readLocalHeader`, require a full 30-byte local header and LFR signature, use `readUInt16LE(26)` for filename length, and validate header/name/extra/data spans against file size before reads. Keep existing compression support; do not add formats. Store the parsed compressed size separately from local-header offsets.

**Verify**: `node --test test/zip-reader-validate.test.js && node -c modules/zip-reader.js` → all pass. Fixtures cover 0–21-byte files, valid tiny archive, 65535-byte comment, fake EOCD in a comment, no EOCD, truncated directory/header, oversized declared directory, crossing local spans, wrong count, ZIP64 sentinel, and multi-disk rejection.

### Step 3: Make descriptor ownership and failure settlement explicit

Create one idempotent parse-failure path that closes an owned real descriptor once and rejects once. Catch synchronous open/stat/allocation/read-dispatch exceptions as well as callback errors. Preserve buffer-backed descriptors: never send their object value to an OS close operation. Transfer ownership explicitly into `zippedObject(table, fd, fileSize, ownership)` on success, including an empty table; clear the reader's ownership then. `close()` remains idempotent.

Route invalid names, mkdir/createWriteStream exceptions, source/output stream errors, short local/data reads, and CRC failures through one extraction failure path. Destroy/stop active streams as appropriate, close the source, reject once, and do not start another entry after failure. Do not remove existing unrelated destination files as cleanup. Preserve the public promise and streaming interfaces used by update-helper and meshcore.

Add fault-injection coverage around the actual reader using a minimal test-only Duktape-compatible fs/promise adapter if needed. Count opens/closes and settled outcomes; do not rewrite the runtime into Node. Include empty archive success, parse failure after open, read exception, asynchronous read error/short read, CRC failure, and repeated cleanup. Keep these cases in the scoped test file; clearly distinguish pure helper tests from adapter coverage.

**Verify**: `node --test test/zip-reader-validate.test.js && node -c modules/zip-reader.js` → pass, exactly one close per owned descriptor, no close of buffer descriptors, no pending promise on malformed input.

### Step 4: Re-embed and check real consumers

Use `modules/code-utils.js`, whose `:231` calls `writeExpandedModules(options)` and `:332-333` calls `readExpandedModules(options); insertCompressed(options);`. In a disposable Duktape console rooted at the repository, set `options = { filePath: 'microscript/ILibDuktape_Polyfills.c', expandedPath: '/tmp/meshagent-010-embed', modulesPath: '/tmp/meshagent-010-embed' }` using a fresh temporary directory. Call `require('code-utils').expand(options)`, overwrite the expanded `zip-reader.js` with the edited module, add `zip-reader-validate.js`, then call `require('code-utils').shrink(options)`. Preserve all other expanded modules: shrink replaces the entire generated body (`modules/code-utils.js:349-354`). The generated `embedded.info` goes to the temporary modulesPath (`:366`), not the source tree. Remove the temporary directory after reviewing the generated change. No available Duktape runtime means embedding/runtime behavior is unverified, not proof of a complete embedded deliverable.

Regenerate embedding for both modules using the repository workflow. On a disposable connected agent, use the file-manager unzip operation or console `unzip input,destination` into a fresh temporary directory. Test one normal archive, one traversal archive, one long-comment archive, and one truncated archive. Confirm only the normal and long-comment archives extract, errors arrive promptly, and no sibling file is created. Exercise update-helper with a valid single-entry archive in a disposable copy of an update file; confirm the fixed-output behavior stays unchanged. Do not update a production executable for this check.

**Verify**: `make linux ARCHID=6` → exit 0. Record each live consumer result; missing agent/server is **report as unverified**, not STOP.

## Test plan

Use built-in `node:test` and `assert` with in-memory byte fixtures; no dependencies. Keep pure range/path/EOCD tests independent of Duktape natives. Add adapter-level ownership/error cases as described, and label them as adapter tests rather than full-runtime proof. Verify byte ranges with subtraction (`length <= size - offset`) after nonnegative checks. The live check covers the actual promise/fs implementation and extraction event ordering.

## Done criteria

- [ ] Syntax and Node regression commands exit 0.
- [ ] Every extraction name is validated before filesystem side effects.
- [ ] EOCD search covers the maximum legal comment and rejects absence.
- [ ] Directory and local-header ranges are checked before allocation/read/indexing.
- [ ] Every failure settles once and releases owned descriptors, including empty archives.
- [ ] Existing public read/getStream/extractAll interfaces remain compatible.
- [ ] Re-embedding and Linux build complete; live checks recorded or marked unverified.
- [ ] Only scoped files changed; index status updated if delegated.

## STOP conditions

Stop if live APIs differ from the excerpts; if supported production archives require ZIP64/multi-disk support rather than explicit rejection; if complete protection against concurrent symlink replacement is demanded; if a fix requires changing callers or shared filesystem semantics outside scope; or if a verification command fails twice after a reasonable fix. No Windows/macOS build host, missing documentation, and no live agent/server are **report as unverified**, not STOP.

## Maintenance notes

Re-embed every changed/new module as required by the PR template. Never convert unsafe separators after validation. Review promise settlement and descriptor transfer independently of parser bounds. Lexical containment assumes a trusted destination tree and does not prevent a pre-existing symlink or concurrent filesystem race; document this remaining risk. Resource limits for otherwise valid huge archives and compression bombs are not established by merely bounding metadata to file size and remain outside this plan.
