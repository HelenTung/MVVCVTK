# SEC-215 observer-rework tools (V6 core/stub package)

**范围限定（重要）**：本包是 V6 的**可测试核心/stub 包**，不是 V6 整组实现。真实 `inner/outer/gate/controller` 消费链与 27 个真实业务动作**尚未接入**；不能替换真实 observer，也不得据此进入 04/真实 GUI。真实接入前必须按 V6 计划整组补齐并重新审查。默认 action gate 在缺少 `hard-evidence.json` 或字段不可解析时 **fail-closed**（写全局 STOP），stub caller 必须传 hard evidence；不允许无证据 allow。

Scope: tool-only implementation on branch `tools/observer-rework-20261113` (base `1ca33690`). No product, public SDK, CMake, third-party, deployment, GUI, or build changes. The caller files here are **stubs** that exercise the gate/timeline contract; they do not drive a real GUI.

## Core behavior

- `event-worker.ps1`: startup identity + `event-worker-go.json` barrier. It creates no query child and calls no `Get-WinEvent` before go. After Job/identity confirmation it runs 30s start-to-start incremental query children, publishes status/NDJSON, handles final requests, and stops only after cleaning its active child.
- `Sec215.Native.cs`: real `CreateJobObject` + `KILL_ON_JOB_CLOSE`, `AssignProcessToJobObject`, `IsProcessInJob`, `CreateProcessW(CREATE_SUSPENDED)` and `ResumeThread`. The suspended path is a real suspended process, not a post-start `Start-Process` imitation.
- `Start-Sec215WorkerSession.ps1`: observer-side Job creation, Assign + `IsProcessInJob` confirmation, go release, ready wait, and bounded child/worker cleanup. Assign failure aborts without a child/Qt by default; `-AllowIdentityFallback` demonstrates the suspended child identity handshake.
- `query-increment.ps1`: one bounded child reads each log's latest `EventRecordID` H, then runs the frozen XPath on `L < EventRecordID <= H` only. Empty results still advance to H; publish failure is handled by the worker before advancing committed L.
- `Finalize-Sec215State.ps1`: writes immutable `FINAL_EVENT_QUERY.json` first, runs cleanup, then writes `FINAL_EVENT_STATE.json` last with actual acceptance/residual/completion.
- `Test-Sec215ActionGate.ps1`, `caller.template.ps1`, `New-Sec215Callers.ps1`, `callers/`: hard/soft classification (hard OR, unknown fail-closed), no unprotected `Get-Content`, soft event infrastructure does not write global STOP, and 27 stub callers are generated from the frozen template.

## Tests (tool-only; no GUI/build)

```powershell
pwsh -NoProfile -File tools/sec215-observer/tests/Test-Sec215.ps1 -EvidenceDir <temp-evidence-dir>
```

The test covers native suspended create/identity/resume, Job barrier before child, suspended identity fallback, real empty-range incremental query, two-stage final freeze success/failure, and hard/soft gate plus caller behavior.

## Runtime boundary

The real observer/inner/outer/gate integration and any GUI/04 run require a separate user GO. This package does not claim product, build, or 04 acceptance.
