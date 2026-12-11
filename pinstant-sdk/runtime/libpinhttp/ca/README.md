# Trusted root certificates (libpinhttp)

`cacert.pem` is curl's extract of the Mozilla root store: the certificates
Mozilla trusts for TLS server authentication, from NSS's `certdata.txt`.

- Source: <https://curl.se/ca/cacert-2026-12-03.pem> (Mozilla data of
  2026-12-03, 113 roots), sha256
  `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12`,
  checked against curl's published `.sha256`.
- Licence: **Mozilla Public License 2.0** (<https://mozilla.org/MPL/2.0/>),
  as the file's header says. This file, unmodified, is the Source Code Form.
- `../ca_bundle.c` is generated from it by `tools/mkcabundle.py` (the same
  certificates as DER) and is built into programs that link `pinhttp`. Such
  a program is a "Larger Work" (MPL-2.0 section 3.3): the program keeps its
  own licence; the roots stay MPL-2.0 and their source form is this file in
  the Pinstant SDK repository (`pinstant-sdk`,
  `runtime/libpinhttp/ca/cacert.pem`), and at the curl URL above. `pin package` copies
  this notice into the package's `licenses/ca-roots-MPL-2.0.txt`.

Update: `python tools/mkcabundle.py --fetch YYYY-MM-DD` (downloads
`cacert-YYYY-MM-DD.pem`, checks its sha256, regenerates `ca_bundle.c`), then
update the date and hash above. The SDK takes a new bundle at least every
SDK release and whenever Mozilla removes a root. On the console, the OS
update ships the same file as `sys:/system/certs/cacert.pem`; libpinhttp
prefers that copy when it is newer (docs/https.md, "Trusted roots").
