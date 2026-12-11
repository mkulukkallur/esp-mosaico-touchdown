# main: device composition root

Starts ESP-Iris and Recovery support first, so Vibe Mode stays reachable, then:

1. `app_ui_start()`: display, fonts and the scoreboard screen.
2. `app_sound_init()`: speaker and motor. Failure is logged and the UI carries on.
3. `app_config_load_wifi()`: the Wi-Fi saved in Vibe Mode. If none is saved, the UI
   says so and nothing else starts.
4. `app_net_start()`: Wi-Fi and SNTP. The credential snapshot is cleared right after.
5. `feed_service_start()`: the polling task. Its callbacks route plays to the
   ticker, touchdowns to the celebration plus the sound, and snapshots and status to
   the UI.

The long-press preview handler (`on_demo`) runs in the LVGL task. The display
lock is recursive, so it can call the locking `app_ui_*` functions.
No headers are exported.
