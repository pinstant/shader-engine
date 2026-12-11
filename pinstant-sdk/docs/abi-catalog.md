# Complete ABI function table

Generated from [pin_abi.h](../include/pinstant/pin_abi.h). The header is authoritative. The table begins with four 32-bit metadata fields; AArch64 function slots are eight bytes. The full header defines the data layouts, permissions and errors. Prefer SDK wrappers and feature detection; extension tables are separately defined in their public headers.

Do not reorder the table. See [versioning](versioning.md).

| Slot | Byte offset | Declaration |
|---:|---:|---|
| 0 | 16 | `void (*sys_log)(int level, const char *msg, size_t len);` |
| 1 | 24 | `void (*sys_exit)(int code) __attribute__((noreturn));` |
| 2 | 32 | `int (*sys_info)(struct pin_sys_info *out);` |
| 3 | 40 | `void (*sys_yield)(void);` |
| 4 | 48 | `int (*mem_region)(uint32_t which, struct pin_mem_region *out);` |
| 5 | 56 | `void (*mem_cache_clean)(const void *addr, size_t len);` |
| 6 | 64 | `void (*mem_cache_invalidate)(void *addr, size_t len);` |
| 7 | 72 | `void (*mem_icache_sync)(const void *addr, size_t len);` |
| 8 | 80 | `int (*gpu_get_param)(uint32_t param, uint64_t *value);` |
| 9 | 88 | `int (*gpu_bo_create)(uint64_t size, uint32_t flags, struct pin_bo *out);` |
| 10 | 96 | `int (*gpu_bo_free)(uint32_t handle);` |
| 11 | 104 | `int (*gpu_bo_info)(uint32_t handle, struct pin_bo *out);` |
| 12 | 112 | `int64_t (*gpu_submit_cl)(const struct pin_v3d_submit_cl *s);` |
| 13 | 120 | `int64_t (*gpu_submit_tfu)(const struct pin_v3d_submit_tfu *s);` |
| 14 | 128 | `int64_t (*gpu_submit_csd)(const struct pin_v3d_submit_csd *s);` |
| 15 | 136 | `int (*gpu_wait)(int64_t fence, uint64_t timeout_us);` |
| 16 | 144 | `int (*gpu_wait_bo)(uint32_t handle, uint64_t timeout_us);` |
| 17 | 152 | `int (*display_info)(struct pin_display_info *out);` |
| 18 | 160 | `int (*display_commit)(const struct pin_plane *planes, uint32_t count, uint32_t flags);` |
| 19 | 168 | `int (*display_wait_vsync)(uint64_t *vblank_count);` |
| 20 | 176 | `int (*event_poll)(struct pin_event *out, uint32_t max);` |
| 21 | 184 | `int (*input_keys)(uint8_t state[32]);` |
| 22 | 192 | `int (*fs_open)(uint32_t root, const char *path, uint32_t flags);` |
| 23 | 200 | `int64_t (*fs_read)(int fd, void *buf, uint64_t len);` |
| 24 | 208 | `int64_t (*fs_write)(int fd, const void *buf, uint64_t len);` |
| 25 | 216 | `int64_t (*fs_seek)(int fd, int64_t off, int whence);` |
| 26 | 224 | `int (*fs_sync)(int fd);` |
| 27 | 232 | `int (*fs_close)(int fd);` |
| 28 | 240 | `int (*fs_readdir)(int fd, struct pin_dirent *out);` |
| 29 | 248 | `int (*fs_stat)(uint32_t root, const char *path, struct pin_stat *out);` |
| 30 | 256 | `int (*fs_rename)(uint32_t root, const char *from, const char *to);` |
| 31 | 264 | `int (*fs_remove)(uint32_t root, const char *path);` |
| 32 | 272 | `int (*fs_mkdir)(uint32_t root, const char *path);` |
| 33 | 280 | `int (*fs_info)(uint32_t root, struct pin_fs_info *out);` |
| 34 | 288 | `uint64_t (*time_us)(void);` |
| 35 | 296 | `int (*time_utc)(int64_t *unix_us);` |
| 36 | 304 | `void (*time_sleep_us)(uint64_t us);` |
| 37 | 312 | `int (*audio_open)(struct pin_audio_config *cfg);` |
| 38 | 320 | `int (*audio_write)(const void *frames, uint32_t count);` |
| 39 | 328 | `int (*audio_queued)(void);` |
| 40 | 336 | `int (*audio_close)(void);` |
| 41 | 344 | `uint64_t (*sys_permissions)(void);` |
| 42 | 352 | `int (*card_info)(struct pin_card_info *out);` |
| 43 | 360 | `int (*card_format)(uint32_t flags);` |
| 44 | 368 | `int (*card_adopt)(uint32_t flags);` |
| 45 | 376 | `int (*app_scan)(struct pin_app_entry *out, uint32_t max, uint32_t first);` |
| 46 | 384 | `int (*app_launch)(const char *id, const char *args, uint32_t flags);` |
| 47 | 392 | `int (*app_suspended)(char id[65]);` |
| 48 | 400 | `int (*app_resume)(void);` |
| 49 | 408 | `int (*app_quit_suspended)(uint32_t grace_ms);` |
| 50 | 416 | `int (*net_info)(struct pin_net_info *out);` |
| 51 | 424 | `int (*net_resolve_start)(const char *name);` |
| 52 | 432 | `int (*net_resolve_result)(int h, uint32_t *ip_be);` |
| 53 | 440 | `void (*net_resolve_cancel)(int h);` |
| 54 | 448 | `int (*net_tcp_connect)(uint32_t ip_be, uint16_t port);` |
| 55 | 456 | `int (*net_state)(int h);` |
| 56 | 464 | `int64_t (*net_send)(int h, const void *p, uint64_t n);` |
| 57 | 472 | `int64_t (*net_send_space)(int h);` |
| 58 | 480 | `int64_t (*net_recv)(int h, void *p, uint64_t n);` |
| 59 | 488 | `int64_t (*net_recv_avail)(int h);` |
| 60 | 496 | `int (*net_close)(int h);` |
| 61 | 504 | `int (*net_abort)(int h);` |
| 62 | 512 | `int (*net_udp_open)(uint16_t local_port);` |
| 63 | 520 | `int64_t (*net_udp_sendto)(int h, uint32_t ip_be, uint16_t port, const void *p, uint64_t n);` |
| 64 | 528 | `int64_t (*net_udp_recvfrom)(int h, void *p, uint64_t n, uint32_t *ip_be, uint16_t *port);` |
| 65 | 536 | `int (*sys_setting_get)(const char *key, char *value, uint32_t cap);` |
| 66 | 544 | `int (*sys_setting_set)(const char *key, const char *value);` |
| 67 | 552 | `void (*sys_reboot)(uint32_t how) __attribute__((noreturn));` |
| 68 | 560 | `int (*time_set_utc)(int64_t unix_us, int quality);` |
| 69 | 568 | `int (*overlay_set)(const char *title, const struct pin_overlay_item *items, uint32_t count);` |
| 70 | 576 | `int (*overlay_update)(const struct pin_overlay_item *item);` |
| 71 | 584 | `int (*overlay_slot_image)(uint32_t item_id, uint32_t slot, const void *xrgb8888, uint32_t w, uint32_t h, uint32_t stride_bytes);` |
| 72 | 592 | `int (*input_pad)(uint32_t slot, struct pin_pad_state *out);` |
| 73 | 600 | `int (*remote_status)(struct pin_remote_status *out);` |
| 74 | 608 | `int (*remote_set_enabled)(uint32_t on);` |
| 75 | 616 | `int (*remote_client)(uint32_t i, struct pin_remote_client *out);` |
| 76 | 624 | `int (*remote_revoke)(const char *id);` |
| 77 | 632 | `int (*sys_open_page)(uint32_t page);` |
| 78 | 640 | `int (*suspend_mode)(uint32_t mode, uint32_t flags);` |
| 79 | 648 | `int64_t (*suspend_write)(const void *p, uint64_t n);` |
| 80 | 656 | `int (*suspend_thumb)(const void *xrgb, uint32_t w, uint32_t h, uint32_t stride);` |
| 81 | 664 | `int (*suspend_done)(int status);` |
| 82 | 672 | `int64_t (*suspend_read)(void *p, uint64_t n, uint64_t off);` |
| 83 | 680 | `int (*suspend_info)(struct pin_suspend_info *out);` |
| 84 | 688 | `int (*app_suspend_list)(struct pin_suspend_entry *out, uint32_t max, uint32_t first);` |
| 85 | 696 | `int (*app_resume_id)(const char *id);` |
| 86 | 704 | `int (*app_suspend_delete)(const char *id);` |
| 87 | 712 | `int (*app_suspend_import)(const char *id);` |
| 88 | 720 | `int (*sys_random)(void *buf, uint32_t n);` |
| 89 | 728 | `int (*storage_device)(uint32_t i, struct pin_storage_device *out);` |
| 90 | 736 | `int (*app_usage)(const char *id, struct pin_app_usage *out);` |
| 91 | 744 | `int (*app_uninstall)(const char *id, uint32_t flags);` |
| 92 | 752 | `int (*app_move)(const char *id, uint32_t device);` |
| 93 | 760 | `int (*app_clear_saves)(const char *id);` |
| 94 | 768 | `int (*job_status)(struct pin_job_status *out);` |
| 95 | 776 | `int (*input_last_device)(int32_t *pad_kind);` |
| 96 | 784 | `int (*screensaver_run)(const char *id);` |
| 97 | 792 | `int (*screensaver_inhibit)(uint32_t on);` |
| 98 | 800 | `int (*theme_get)(struct pin_theme *t);` |
| 99 | 808 | `int (*micro_badge)(uint32_t count, const char *text);` |
| 100 | 816 | `int (*micro_notify_at)(uint64_t when_us, const char *text);` |
| 101 | 824 | `int (*micro_background)(int (*tick)(uint32_t budget_us));` |
| 102 | 832 | `int (*toast)(const struct pin_toast *t);` |
| 103 | 840 | `int (*route_take)(char *route, uint32_t route_n, char *arg, uint32_t arg_n);` |
| 104 | 848 | `int (*vinput_create)(const struct pin_vdev_desc *d);` |
| 105 | 856 | `int (*vinput_push)(int h, const struct pin_vev *ev, uint32_t n);` |
| 106 | 864 | `int (*vinput_release)(int h);` |
| 107 | 872 | `int (*vinput_destroy)(int h);` |
| 108 | 880 | `int (*sys_request_quit)(uint32_t flags);` |
| 109 | 888 | `int (*sys_request_suspend)(uint32_t flags);` |
| 110 | 896 | `int (*sys_loading)(uint32_t ms);` |
| 111 | 904 | `int (*app_suspend_to_card)(void);` |
| 112 | 912 | `int (*pointer_show)(uint32_t on);` |
| 113 | 920 | `int (*pointer_set_pos)(int32_t x, int32_t y);` |
| 114 | 928 | `int (*pointer_get)(struct pin_pointer_state *out);` |
| 115 | 936 | `int (*pointer_config)(const struct pin_pointer_config *c);` |
| 116 | 944 | `int (*vdec_open)(uint32_t codec, uint32_t max_w, uint32_t max_h);` |
| 117 | 952 | `int (*vdec_close)(void);` |
| 118 | 960 | `int (*vdec_submit)(const struct pin_vdec_job *job);` |
| 119 | 968 | `int (*vdec_poll)(uint32_t *p1_us, uint32_t *p2_us);` |
| 120 | 976 | `int64_t (*net_udp_set_queue)(int h, uint32_t datagrams);` |
| 121 | 984 | `int64_t (*net_udp_recv_batch)(int h, struct pin_udp_msg *m, uint32_t n);` |
| 122 | 992 | `int (*net_udp_stats)(int h, struct pin_udp_stats *out);` |
| 123 | 1000 | `int (*aac_open)(const void *asc, uint32_t asc_len, uint32_t flags, struct pin_aac_info *info);` |
| 124 | 1008 | `int64_t (*aac_decode)(int h, const void *pkt, uint32_t len, void *pcm, uint32_t pcm_cap, struct pin_aac_frame *out);` |
| 125 | 1016 | `int (*aac_reset)(int h);` |
| 126 | 1024 | `int (*aac_close)(int h);` |
| 127 | 1032 | `pin_sound_t (*audio_sound_load)(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f);` |
| 128 | 1040 | `pin_sound_t (*audio_sound_load_file)(const char *path, uint32_t flags);` |
| 129 | 1048 | `int (*audio_sound_free)(pin_sound_t s);` |
| 130 | 1056 | `pin_voice_t (*audio_play)(pin_sound_t s, const struct pin_voice_cfg *c);` |
| 131 | 1064 | `pin_voice_t (*audio_stream_create)(const struct pin_stream_cfg *c);` |
| 132 | 1072 | `int64_t (*audio_stream_write)(pin_voice_t v, const void *data, uint32_t bytes);` |
| 133 | 1080 | `int64_t (*audio_stream_queued)(pin_voice_t v);` |
| 134 | 1088 | `int (*audio_stream_end)(pin_voice_t v);` |
| 135 | 1096 | `int (*audio_stream_flush)(pin_voice_t v);` |
| 136 | 1104 | `pin_voice_t (*audio_stream_play_buffer)(const void *data, uint32_t bytes, const struct pin_audio_fmt *f, const struct pin_voice_cfg *c);` |
| 137 | 1112 | `int (*audio_voice_ctl)(pin_voice_t v, uint32_t op, int32_t value, uint32_t ramp_ms);` |
| 138 | 1120 | `int (*audio_voice_state)(pin_voice_t v, struct pin_voice_state *out);` |
| 139 | 1128 | `int (*audio_voice_destroy)(pin_voice_t v);` |
| 140 | 1136 | `int (*audio_stream_mark)(pin_voice_t v, uint32_t kind, uint32_t id);` |
| 141 | 1144 | `int (*media_session_update)(const struct pin_media_info *info);` |
| 142 | 1152 | `int (*media_session_end)(void);` |
| 143 | 1160 | `int (*media_session_get)(uint32_t which, struct pin_media_status *out);` |
| 144 | 1168 | `int (*media_command)(uint32_t cmd, int64_t arg, const void *data, uint32_t len);` |
| 145 | 1176 | `int (*media_command_take)(struct pin_media_cmd *out, void *data, uint32_t cap);` |
| 146 | 1184 | `int (*storage_migration_plan)(uint32_t options, struct pin_storage_migration *out);` |
| 147 | 1192 | `int (*storage_migration_start)(uint64_t confirm_token, uint32_t selected_flags);` |
| 148 | 1200 | `int (*storage_migration_status)(struct pin_storage_migration *out);` |
| 149 | 1208 | `int (*audio_group_set)(uint32_t group, uint32_t op, int32_t value, uint32_t ramp_ms);` |
| 150 | 1216 | `int (*input_player)(uint32_t player, struct pin_player_state *out);` |
