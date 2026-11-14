# Unattended task execution

This is the current CLI contract, including its remaining ownership limits.
It retains sync-over-async execution; it does not establish upstream acceptance.

## Interaction policy

Task carries one flag, set with `setUnattended(true)` before execution. A running
task rejects a policy change. An attended default means no opinion when joining
shared work; it does not downgrade an unattended task. Callers check adoption.
ConcurrentTask propagates true to queued, newly added and late-started children,
including nested composites. An incompatible running child is recorded as failed
without being cancelled; PolicyConflict is reported after owned active work stops.
A rejected policy change can leave inactive children configured: do not start it.

NetJob suppresses its prompt hook when unattended, even after `setAskRetry(true)`
or adoption of an existing job. Bounded automatic retries remain. Unrelated GUI
jobs retain their flags/preferences. There is no global default, Application
bracket or headless fallback. The startup translations-index job independently
suppresses interactive retry. CLI roots/metadata helpers use `runUnattendedTask`;
profile resolution, model scans, parsers, import phases and dependencies carry it.

## Failure values

Task stores FailureCode plus message. Base failure/abort set Failed/Cancelled;
success clears the code. Producers also report UnsupportedUnattended. Composite
policy errors use PolicyConflict. A lone structured child failure keeps its code
without virtual retry hooks; multiple failures aggregate as Failed through the
ordinary virtual hook. Legacy uncoded failures are treated as Failed.
The CLI adds Timeout, InvalidTask, NotFound (HTTP 404) and Incomplete, returning
`Result<void, TaskError>`. No command classifies translated text or sentinel strings.

Incomplete maps to `operation_did_not_finish`/exit 1, PolicyConflict to
`task_policy_conflict`/1, UnsupportedUnattended to `unsupported_unattended`/1.
Ordinary mod-install downloads keep `download_failed`/7. Other command-specific
mappings remain, except the documented partial-update correction below.

## Cancellation acknowledgements

Terminal notifications are idempotent after success/failure/abortion: warn,
preserve the result and emit nothing twice. Finishing an inactive Task remains
a bug: assert in Debug, log/reject in Release. Restart resets code/message.
ConcurrentTask abort clears queued work and snapshots active children; queued
starts stop advancing. Shared running children are observed, not restarted.
Inactive/terminal composite abort is a successful no-op preserving state/queue.
A running composite waits for its active set to empty. A refusal records failure
and retains the child; synchronous callbacks cannot finish before abort returns.
MultipleOptionsTask suppresses queued advancement. SequentialTask records its
single child's completion before failure and needs no separate drain API.
NetJob inherits cancellation directly, disconnects child aborted handlers and
observes finished; abort failures bypass retry hooks. Idle running jobs finish.

A true abort return accepts a request; a terminal signal acknowledges completion.
These are notification paths, not proof that every delegated producer quiesced.

| Producers | Acknowledgement |
| --- | --- |
| Task, ConcurrentTask, NetJob | Direct emitter or drained active set; inactive composites preserve state/queue. |
| AssetUpdateTask, LibrariesTask, LegacyFMLLibrariesTask, Java::ArchiveDownloadTask | Running wrapper without a download child acknowledges idle cancellation. |
| ComponentUpdateTask | Snapshot pending loads; after they finish report Aborted, or Failed if any refused. |
| EnsureMetadataTask, ModrinthCheckUpdate | Preserve completion connections; replace advancement with cancellation; acknowledge idle cancellation. |
| Technic::SingleZipPackInstallTask | Forward download aborted. |
| LaunchController, LaunchCommand, LauncherPartLaunch | Refuse running preparation without a launch task/process that accepts cancellation. |
| AutoInstallJava | Preserve child refusal; acknowledge accepted requests. |
| TaskStepWrapper | Cancel while waiting for proceed without starting its child; ignore later proceed. |
| ResourceFolderLoadTask | Worker completion uses emitAborted, not bare finished. |
| FlamePackExportTask, ModrinthPackExportTask | Return delegated acceptance. |
| Net::Request | Reply completion or immediate aborted/finished; legacy paths may manipulate state directly. |
| BaseEntityLoadTask | Base emitter plus delegated network cancellation. |
| InstanceCopyTask, ExtractZipTask, ExportToZipTask, Hashing::Hasher | Future watcher callbacks. |
| LocalModParseTask, LocalShaderPackParseTask, LocalTexturePackParseTask, LocalWorldSaveParseTask | Abort checked at worker completion; invalid inputs also fail. |
| LocalResourceUpdateTask, AuthFlow, TextPrint, LookupServerAddress, Java::ManifestDownloadTask | Direct emitter; manifest downloads also delegate cancellation. |
| InstanceTask, InstanceImportTask, InstanceStaging | Delegate current work/terminal callbacks; unsupported cancellation refuses; staging retries use timers. |
| MinecraftLoadAndCheck, LaunchTask | Delegate current work/step completion; preserve refusal where supported. |
| FlameCheckUpdate, Flame::FileResolvingTask | Finished-driven terminal path, or delegated cancellation followed by base emitter. |
| FlameCreationTask, ModrinthCreationTask, FTB/legacy FTB PackInstallTask | Delegated phases and InstanceTask/base reporting. |
| ATLPackInstallTask, Technic::SolderPackInstallTask | Network callbacks; non-abortable phases refuse. |

## Deadlines and ownership

`runTaskSync` runs a nested Qt loop. At timeout it requests abort, then waits a
grace period. Completion during grace returns Timeout regardless of terminal
reason. Still running returns Incomplete and retains the root in unfinishedTasks;
finished releases it through the deferred QObject deleter. The reaper captures
raw identity, not another owning reference. Never-finishing roots stay until exit.
A synchronous executeTask/filesystem call can delay the timer itself: no hard
preemptive deadline is promised. These families can remain active beyond it:

| Work | References and effects that can remain live |
| --- | --- |
| Composites/NetJob | Refusing or delayed children, network requests and file writes. |
| Asset/libraries/legacy FML update | Raw MinecraftInstance, paths, assets/libraries and completion callbacks. |
| ComponentUpdateTask | Raw PackProfile/components; metadata and dependency changes. |
| ResourceDownloadTask, GetModDependenciesTask | Raw instance/resource models; downloads, replacements and metadata/model updates. |
| EnsureMetadataTask, ModrinthCheckUpdate, FlameCheckUpdate | Raw Resource pointers; provider callbacks and index writes. |
| ResourceFolderLoadTask/local parsers | Folder factory captures the model; workers retain paths/results and read files until completion. |
| InstanceCopyTask | Raw source BaseInstance; future copies/reads and linked-instance bookkeeping. |
| Imports/staging, extraction/hashing workers | Staging paths/intermediate data; delegated writes/extraction and completion reaching InstanceList/global services. |

The reaper owns tasks, not instances/models. Legacy wrappers can finish before
all delegated work drains. InstanceList owns unique_ptr instances; models have
separate QObject lifetimes. QPointer detects deletion rather than holding it.
A safe hold requires shared ownership plus deletion/mutation coordination, or
isolated execution: a larger change than task cleanup. No such hold is claimed.
Ordinary GUI windows are disabled during dispatch. Mutations refuse a running
instance, open editor, scoped editor construction/deletion or missing directory,
even with force. This is no general lease for inline edits, queued/programmatic
callbacks, new windows, external writers or GUI after Incomplete. Ownership and
broader GUI isolation remain partial. No rollback/atomic install is promised;
a late download can write a plain mod after disabled-state restoration already ran.

## Commands and deterministic choices

All task-running groups use the flag: mod, resource/shader/texture packs,
instance, version, server ping, log upload and screenshot upload. World, settings,
notes and status launch no tasks; existing value/file errors remain. Notes stdin
is intentional input. Optional author enrichment and server ping remain best
effort; a failed ping keeps a successful list envelope with null ping data.
Mod toggles refuse running instances and preserve unselected dependents.

Import optional files default disabled; name/save prompts choose keep; untrusted
files warn. After task execution, success and task/download errors include
`warnings: [string, ...]` (empty when none), merged through staging and IPC.
Warning text is for display; machine failures stay in error.code. Manual blocked
files, recommended loaders without a loaded list, automatic latest selection,
and ChangeVersion/LatestRecommendedCompatible/ImportantChanged actions return
unsupported_unattended/1 before hidden waits/dialogs. GUI paths remain. Selection
may precede rejection; the instance smoke verifies persisted change-mc selection.
New explicit components need not create such actions. Supporting linked updates
requires owned asynchronous steps; a disk cache is not a loaded loader list.

Mod update restores completed files to disabled after sibling failure or a
cooperative timeout. Completed downloads plus failure mean partial=true/exit 1;
an entirely failed batch keeps download_failed/7. Missing provider metadata
without completed downloads gives check_failed/7. Restore errors carry per-file
io details and exit 1. Dependency installed means its own task succeeded, not
that siblings succeeded; failed/cancelled/dry-run tasks stay false. The same
dependencies array appears on success and download failure.

## IPC, files and verification

Requests from current clients carry absolute cwd, scoped to dispatch without
changing the GUI cwd, including legacy imports. Old messages keep their fallback.
Import/icon/world-import/screenshot-destination/notes-file/explicit-log paths use
client cwd; URLs stay intact. Default latest.log and logical world/screenshot
selectors remain instance-relative. Legacy alive already absolutizes in the parser.
Malformed field types and incomplete frames are dropped; frames are capped at
8 MiB before allocation and on send, with a total read deadline and matching
reply ID. The 1 MiB raw capture cuts encoded UTF-8 at complete character boundaries.
Log reads/uploads propagate read/seek errors and decompress gzip uploads. Server
entries preserve unknown nested NBT; pending GUI saves block CLI server writes.

Offline tests exercise actual task failures, one envelope/code/exit, real sockets,
policy/prompt decisions, terminal signals, cancellation, shared loaders, late
children, reaping, mixed mod batches/timeouts and I/O errors. Local imports cover
Modrinth optional/download failure and MultiMC/Technic download choices. Real
Flame download-phase failure/abort is covered; full Flame blocked/optional CLI
fixtures need a provider-response seam before hardcoded HTTPS resolution.
Network mod/pack/instance and domain/IPC smokes cover command paths, real dependency
installs and disabled updates. Verification uses container wrappers, Debug only;
no separate Release run is claimed. The recursive source check skips comments
and rejects bypasses, but is a guardrail rather than an AST proof.
Global/thread-local retry scopes leak across reentrant work; deleting a running
task is unsafe. Renaming the retained local loop would not fix sync-over-async.
