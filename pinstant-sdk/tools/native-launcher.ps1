# SPDX-License-Identifier: MIT
# A native PowerShell entrypoint never invokes cmd.exe or changes cwd.
param(
    [ValidateSet('pin','pinctl','pinpub')][string]$Tool,
    [string[]]$ToolArgs = @()
)
$nativeExitCode = 2
$savedSdk = [Environment]::GetEnvironmentVariable('PINSTANT_SDK', 'Process')
# Script-local preference only: preserve the actual child exit code on PS7.
$PSNativeCommandUseErrorActionPreference = $false
try {
    if ([string]::IsNullOrEmpty($env:PINSTANT_SDK)) {
        $env:PINSTANT_SDK = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '..')).FullName
    }
    if ($env:PIN_PY -eq '1') {
        if ($env:PIN_REQUIRE_NATIVE -eq '1') { throw 'PIN_PY=1 conflicts with PIN_REQUIRE_NATIVE=1' }
        $references = @{ pin='pin.py'; pinctl='pinctl/pinctl.py'; pinpub='pinpub/pinpub.py' }
        $interpreter = $env:PIN_PYTHON
        if ([string]::IsNullOrEmpty($interpreter)) { $interpreter = 'python' }
        & $interpreter (Join-Path $PSScriptRoot $references[$Tool]) @ToolArgs
        $nativeExitCode = $LASTEXITCODE
    } else {
        $hostArch = $env:PROCESSOR_ARCHITECTURE
        if ($env:PROCESSOR_ARCHITEW6432) { $hostArch = $env:PROCESSOR_ARCHITEW6432 }
        if ($hostArch -ne 'AMD64') { throw "Unsupported native Windows architecture $hostArch. Use PIN_PY=1." }
        $binary = Join-Path $PSScriptRoot ('native/windows-x86_64/' + $Tool + '.exe')
        if (-not (Test-Path -LiteralPath $binary -PathType Leaf)) {
            throw "Missing executable: $binary. Install verified tools or set PIN_PY=1."
        }
        & $binary @ToolArgs
        $nativeExitCode = $LASTEXITCODE
    }
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    $nativeExitCode = 2
} finally {
    if ($null -eq $savedSdk) {
        Remove-Item Env:PINSTANT_SDK -ErrorAction SilentlyContinue
    } else {
        $env:PINSTANT_SDK = $savedSdk
    }
}
exit $nativeExitCode
