# Account Remote control links

libpinshell reports `viewer_origin` through the authenticated console hello,
using the existing remote-status ABI. It advertises the local IPv4 HTTP port
7800 only while remote tools are enabled and listening. Every five seconds
while the shell runs, an address or setting change triggers a new hello.
There are no credentials in the URL. The store validates the origin before
using it for the account-owned Remote control link.

Production regression: `python tests/viewer_presence_test.py` covers the hello
encoder, IP changes, disabled listener/service and installed-game metadata.
Standalone dashboard v24 is built on c437a51, preserving display-sized artwork
and the large-library work. This SDK change is based on modular-sdk 3a54850.
