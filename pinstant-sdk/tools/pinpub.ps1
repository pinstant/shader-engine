# SPDX-License-Identifier: MIT
& (Join-Path $PSScriptRoot 'native-launcher.ps1') -Tool 'pinpub' -ToolArgs $args
exit $LASTEXITCODE
