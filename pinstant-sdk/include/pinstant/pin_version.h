/* pin_version.h - SDK version (SemVer). Must equal the VERSION file, which
 * is the one source of truth (abi-check fails if they differ; see
 * docs/versioning.md). While ABI v1 is a draft the SDK is 1.0.0-rcN, N =
 * the ABI rc. SPDX-License-Identifier: MIT */
#ifndef PINSTANT_PIN_VERSION_H
#define PINSTANT_PIN_VERSION_H
#define PIN_SDK_VERSION_MAJOR 1
#define PIN_SDK_VERSION_MINOR 0
#define PIN_SDK_VERSION_PATCH 0
#define PIN_SDK_VERSION_RC    17   /* 0 = a release */
#define PIN_SDK_VERSION "1.0.0-rc17"   /* at most 15 characters: the ELF note's sdk_version[16] */
#endif
