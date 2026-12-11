# SPDX-License-Identifier: MIT
& (Join-Path $PSScriptRoot 'native-launcher.ps1') -Tool 'pin' -ToolArgs $args
exit $LASTEXITCODE
