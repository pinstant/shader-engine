# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$Archive,
    [Parameter(Mandatory=$true)][ValidateSet('windows-x86_64','linux-x86_64-musl')][string]$Platform
)
$ErrorActionPreference = 'Stop'
# A caller launched from PowerShell 7 through Python can inherit PS7 module
# paths even when running Windows PowerShell 5.1. Select this engine's modules.
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Management') -ErrorAction Stop
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Utility') -ErrorAction Stop
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Archive') -ErrorAction Stop
$expected = @{
    'windows-x86_64' = '33a29486d2e0b88852e24e871b83c169670566d6e19e55b74dbbb83cc680e4e1'
    'linux-x86_64-musl' = '957cb5b98e67fe11d2cb0d8c76de84dbdeb161ab8ec37c5e55a9e93fbe62e33b'
}
# Native tar.exe cannot consume PowerShell provider-qualified UNC paths.
$archivePath = (Get-Item -LiteralPath $Archive).FullName
if ((Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected[$Platform]) { throw 'Archive SHA256 mismatch; nothing installed.' }
$nativeRoot = Join-Path $PSScriptRoot 'native'
$destination = Join-Path $nativeRoot $Platform
if (Test-Path -LiteralPath $destination) { throw "Destination exists: $destination. Move it aside explicitly before replacing it." }
$null = New-Item -ItemType Directory -Force -Path $nativeRoot
$stage = Join-Path $nativeRoot ('.stage-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $stage
try {
    if ($Platform -eq 'windows-x86_64') { Expand-Archive -LiteralPath $archivePath -DestinationPath $stage }
    else { & tar -xzf $archivePath -C $stage; if ($LASTEXITCODE -ne 0) { throw 'tar extraction failed' } }
    foreach ($line in Get-Content -LiteralPath (Join-Path $stage 'SHA256SUMS')) {
        if ($line -notmatch '^([a-f0-9]{64})  ([A-Za-z0-9_.-]+)$') { throw 'Invalid checksum manifest' }
        $digest = $Matches[1]; $file = $Matches[2]
        if ((Get-FileHash -LiteralPath (Join-Path $stage $file) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $digest) { throw "File SHA256 mismatch: $file" }
    }
    $metadata = Get-Content -Raw -LiteralPath (Join-Path $stage 'manifest.json') | ConvertFrom-Json
    if ($metadata.source_commit -ne 'd1c40f1') { throw 'Unexpected release source commit' }
    $suffix = ''; if ($Platform -eq 'windows-x86_64') { $suffix = '.exe' }
    foreach ($tool in 'pin','pinctl','pinpub') {
        $name = $tool + $suffix
        $entry = @($metadata.binaries | Where-Object { $_.platform -eq $Platform -and $_.file -eq $name })
        if ($entry.Count -ne 1 -or (Get-FileHash -LiteralPath (Join-Path $stage $name) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $entry[0].sha256) { throw "Invalid binary: $name" }
    }
    Move-Item -LiteralPath $stage -Destination $destination
    Write-Output "Installed verified d1c40f1 tools: $destination"
} finally {
    # Only the freshly generated private staging directory may be removed.
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}
