# WallThickness backend mock plan (test-only)

Purpose: prove the private loader rejects bad backends and falls back to the CPU path without starting a GUI.

## Mock DLLs (all under `test/WallThickness/Mock`, never linked into product)

One source `WallThicknessCudaBackendMock.cpp`, compiled as three test DLL targets:

1. `WallThicknessCudaBackendMockAbiMismatch.dll`
   - exports `WallCudaAbiVersion` returning `2` (loader expects `1`);
   - exports `WallCudaCreate/Measure/Destroy` stubs;
   - expected: loader rejects before `Create`, reports ABI mismatch, CPU path used.
2. `WallThicknessCudaBackendMockMissingSymbol.dll`
   - exports ABI `1`, `Create`, `Destroy`, but omits `WallCudaMeasure`;
   - expected: loader `GetProcAddress` fails, CPU path used.
3. `WallThicknessCudaBackendMockInitFailure.dll`
   - exports ABI `1` and all four symbols; `WallCudaCreate` returns `WallCudaUnavailable`
     with a fixed error string;
   - expected: loader treats initialization as failed, CPU path used.

Output names are distinct (`...AbiMismatch`, `...MissingSymbol`, `...InitFailure`), so the product DLL is never overwritten. The fallback script copies the selected mock to a temp directory as `WallThicknessCudaBackend.dll` and runs the existing `WallThicknessTests.exe algorithm` from that directory.

## CMake

- Add the mock targets only if `TARGET wall_thickness_cuda_backend`;
- keep them in `test/WallThickness` and do not install/export;
- no new ctest entries, so the suite count remains 154;
- no product `target_link_libraries` or public header changes.

## Commands (after the build window)

```powershell
# Build product backend + test exe + mock DLLs
cmake --build out/build/vs2026-x64-cuda --config Release --target wall_thickness_cuda_backend wall_thickness_tests

# Run fallback matrix; CPU-only and no-device are covered by the script already
pwsh -File test/WallThickness/Test-WallThicknessFallback.ps1 `
  -BuildDir out/build/vs2026-x64-cuda `
  -MockAbiMismatchDll out/build/vs2026-x64-cuda/bin/Release/WallThicknessCudaBackendMockAbiMismatch.dll `
  -MockMissingSymbolDll out/build/vs2026-x64-cuda/bin/Release/WallThicknessCudaBackendMockMissingSymbol.dll `
  -MockInitFailureDll out/build/vs2026-x64-cuda/bin/Release/WallThicknessCudaBackendMockInitFailure.dll
```

Expected: each case `cpu-ready`, exit 0, normalized `algorithm` output identical to CPU-only; no `cuda-ready`/`WallCuda` line for fallback cases.

## No-device / driver failure

- `CUDA_VISIBLE_DEVICES=-1` with the real backend: `cudaGetDeviceCount` returns 0,
  backend create throws, loader returns null, CPU path must produce the baseline output.
- Driver-too-old / cuInit failure at the real driver boundary is simulated by the
  init-failure mock; a real old driver is not safely reproducible without changing the host GPU.
- Both cases are asserted by `Test-WallThicknessFallback.ps1` (real backend no-device plus init-failure mock).

## Acceptance

- ABI mismatch, missing symbol, init failure, missing DLL, no-device:
  all exit 0, `cpu-ready`, normalized output identical to CPU-only.
- Real backend with a device may use `cuda-ready`; that is not part of the fallback matrix.
- No GUI, no product install/export changes.
