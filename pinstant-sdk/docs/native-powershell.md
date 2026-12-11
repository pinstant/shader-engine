# Native tools from a Windows UNC working directory

Use tools/pin.ps1, tools/pinctl.ps1 and tools/pinpub.ps1 from PowerShell when
working in a NAS/UNC project. These call the verified SDK-relative executable
directly without cmd.exe, drive mapping, Set-Location or PATH/profile changes.
The .cmd wrappers inherit CMD's existing inability to keep a UNC cwd.

For example, from the project's PowerShell location:

    & '\\store.local\Projects\PinstantSDK\tools\pin.ps1' doctor
    & '\\store.local\Projects\PinstantSDK\tools\pin.ps1' build

PIN_PY=1 explicitly selects the Python reference, with optional PIN_PYTHON.
PIN_REQUIRE_NATIVE=1 conflicts with that fallback. The script supplies
PINSTANT_SDK only when unset/empty and restores the caller's environment
before returning. Arguments and child exit status are preserved. Missing
binaries/unsupported architectures fail with guidance, never implicit fallback.
No global execution policy is changed. If required, invoke a separate process
with a process-only policy, e.g. powershell -NoProfile -ExecutionPolicy Bypass
-File /path/to/tools/pin.ps1 doctor. Direct native exe invocation also preserves
UNC cwd, but supply PINSTANT_SDK explicitly when discovery is ambiguous.
