@echo off
rem SPDX-License-Identifier: MIT
setlocal
set "PIN_REFERENCE="
if "%PIN_LAUNCH_TOOL%"=="pin" set "PIN_REFERENCE=pin.py"
if "%PIN_LAUNCH_TOOL%"=="pinctl" set "PIN_REFERENCE=pinctl\pinctl.py"
if "%PIN_LAUNCH_TOOL%"=="pinpub" set "PIN_REFERENCE=pinpub\pinpub.py"
if not defined PIN_REFERENCE exit /b 2
if not defined PINSTANT_SDK for %%I in ("%~dp0..") do set "PINSTANT_SDK=%%~fI"
if "%PIN_PY%"=="1" goto python
set "PIN_HOST_ARCH=%PROCESSOR_ARCHITECTURE%"
if defined PROCESSOR_ARCHITEW6432 set "PIN_HOST_ARCH=%PROCESSOR_ARCHITEW6432%"
if /i not "%PIN_HOST_ARCH%"=="AMD64" goto unsupported
set "PIN_BINARY=%~dp0native\windows-x86_64\%PIN_LAUNCH_TOOL%.exe"
if not exist "%PIN_BINARY%" goto missing
"%PIN_BINARY%" %*
exit /b %errorlevel%
:python
if "%PIN_REQUIRE_NATIVE%"=="1" goto conflict
if not defined PIN_PYTHON set "PIN_PYTHON=python"
"%PIN_PYTHON%" "%~dp0%PIN_REFERENCE%" %*
exit /b %errorlevel%
:conflict
echo PIN_PY=1 conflicts with PIN_REQUIRE_NATIVE=1 1>&2
exit /b 2
:unsupported
echo Unsupported native Windows architecture %PIN_HOST_ARCH%. Use PIN_PY=1 for the Python reference. 1>&2
exit /b 2
:missing
echo Missing executable: "%PIN_BINARY%" 1>&2
echo Install the verified release using tools\install-native-tools.ps1; see docs/native-launchers.md. PIN_PY=1 selects the Python reference. 1>&2
exit /b 2
