# Per-program audio groups (rc14)

`pin_audio_group_set(group, op, value, ramp_ms)` controls only the calling
program's voices. Group IDs are SFX0 (default), MUSIC1, VOICE2 and UI3;
set the corresponding `PIN_VOICE_GROUP_*` bits when creating voices.

VOLUME and DUCK accept gain0..65536. Both multiply the individual voice
volume. PAUSE accepts0/1: fade, then freeze group timelines, preserving
individually paused voices. Zero ramp selects a click-free5ms ramp;
other ramps are1..60000ms. Settings affect future voices, survive suspend
and reset on program exit. Invalid arguments return PIN_E_INVAL; failure
to allocate group-owner state returns PIN_E_NOMEM. No additional permission.

The guarded wrapper returns PIN_E_NOSYS on kernels before entry149, or
when that entry is absent. This SDK declaration does not claim hardware
validation of the mixer implementation. Test with clang against
`tests/host/test_audio_groups.c` for old-table guards and argument forwarding.
