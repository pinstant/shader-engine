# SPDX-License-Identifier: MIT
& (Join-Path $PSScriptRoot 'native-launcher.ps1') -Tool 'pinctl' -ToolArgs $args
exit $LASTEXITCODE
