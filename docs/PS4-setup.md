# PS4Rec setup on PS4

**Yes, connect a USB storage device.** PS4Rec writes to the console's `/mnt/usb0` mount. Use a regular writable USB flash drive or external drive formatted as exFAT. The required mount is the removable USB volume used for file transfers. A drive configured as PS4 Extended Storage for games serves a different purpose. With multiple USB drives connected, check that the intended drive appears as `/mnt/usb0`. [PlayStation Extended Storage documentation](https://www.playstation.com/en-us/support/hardware/ps4-external-hdd-support/)

These are first-run test steps for the PS4 Slim CUH-2016A on firmware 13.52 with GoldHEN v2.4b18.10. The two-plugin setup and gameplay capture still need physical-console validation. Start with the software H.264 and LPCM settings.

1. **Prepare the USB drive.** Connect it before launching the game. If you need to format it, back it up first. Use the GoldHEN FTP server or your PS4 file manager to confirm that `/mnt/usb0` is accessible.
2. **Copy the two PRX files.** Put [usb_recorder_daemon.prx](../bin/usb_recorder_daemon.prx) and [usb_recorder_hook.prx](../bin/usb_recorder_hook.prx) in `/data/GoldHEN/plugins/`. Copy the [supplied ps4rec.ini](../ps4rec.ini) to `/data/ps4rec.ini`. It selects `codec=LPCM` and `encoder=SOFTWARE`.
3. **Register the plugins for one test game.** In GoldHEN, enable the plugin loader in Plugin Settings. Edit `/data/GoldHEN/plugins.ini` and add the following entries under your game's title ID. Replace `CUSA00001` with your actual ID. If that section already exists, add the entries there.

   ```ini
   [CUSA00001]
   /data/GoldHEN/plugins/usb_recorder_daemon.prx
   /data/GoldHEN/plugins/usb_recorder_hook.prx
   ```

   [GoldHEN plugin configuration example](https://github.com/GoldHEN/GoldHEN_Plugins_Repository/blob/main/examples/plugins.ini)

4. **Start the game and capture a short clip.** Close any running instance first, then launch it. The daemon starts recording when it opens the MKV. Play for 15–30 seconds. Check `/mnt/usb0/daemon.log` for a recording message and, after a few seconds, increasing `vid` and `aud` counts. The hook writes its own diagnostics to `/data/recorder.log`.
5. **End the session and check finalization.** Close the game and look for a new `closed` line in the daemon log before disconnecting USB. PS4Rec has no manual stop button. Graceful finalization depends on the daemon receiving its unload callback, and that behavior still needs testing on the console. If the line is absent, leave the drive connected and copy the recording and logs over FTP for inspection. [Daemon shutdown code](../daemon_elf/source/main.c)
6. **Find and play the file.** The first recording is `/mnt/usb0/capture.mkv`. Later sessions use `capture_0001.mkv`, `capture_0002.mkv`, and so on. These files appear in the root of the USB drive on a PC. Open the MKV and check both video and game audio.

If USB mounting or opening the output fails, check `/data/ps4rec_daemon.log` on the PS4. That internal path is for diagnostics. The recording itself requires writable USB storage.
