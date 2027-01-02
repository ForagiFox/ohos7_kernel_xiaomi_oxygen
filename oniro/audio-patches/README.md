# Oniro / OpenHarmony 7.0 Audio Patches (Xiaomi Mi Max 2 / `oxygen`)

Reproducible userspace vendor patches required for working loudspeaker output and volume control on Oniro `v7.0.7` / OpenHarmony 7.0 with dual TI TAS2560 amplifiers on Quinary MI2S (`xiaomioxygen`).

## What was broken & why

1. **Missing I2S Word Select pin (`gpio92` / `pri_mi2s_ws`) in DTS** — fixed in kernel commit `171dbf6d1` (`&tlmm_pri_ws_default` added to `&sound_card`). Without it, `hw_ptr` advanced and TAS2560 powered up (`0x2a = 0xfc`), but output was completely silent.
2. **Wrong ALSA mixer routes in `/vendor/etc/hdfconfig/alsa_paths.json`** — stock config targeted the internal WCD speaker (`PRI_MI2S_RX` / `SPK DAC Switch`). Mi Max 2 routes loudspeaker & earpiece through the two TAS2560 amps on `QUIN_MI2S_RX`.
3. **Sample rate mismatch in `/vendor/etc/audio/audio_policy_config.xml`** — `primary_output` defaulted to `44100 Hz` / `bufferSize="1024"`. Updated to `48000 Hz` / `bufferSize="4096"` to match QDSP6 and Chromium (`OHOSAudioOutputStream`).
4. **Hardcoded desktop ALSA control names in `/vendor/lib64/libaudio_render_adapter.z.so`**:
   - `RenderInitImpl()` fails with `write render volume fail!` when none of `PCM Playback Switch`, `PCM Switch`, `PCM Volume`, or `Master Playback Volume` exist — **and leaks `/dev/snd/pcmC0D0p`**, causing every subsequent `CreateRender` to fail with `EBUSY` (`Resource busy!!`).
   - `RenderStartImpl()` writes `Master Playback Switch` = `'on'` and returns `-1` (`write render fail!`) when missing, leaving `pcm0p` stuck in `PREPARED` (`appl_ptr: 0`).

## How to apply

1. Patch `/vendor/lib64/libaudio_render_adapter.z.so` (back up the original first!):
   ```sh
   python3 patch_audio_render_adapter.py \
     libaudio_render_adapter.z.so.orig \
     libaudio_render_adapter.z.so
   ```
   Copy the patched file to `/vendor/lib64/libaudio_render_adapter.z.so` (`chmod 644`).

2. Copy the two config files into `/vendor/`:
   - `alsa_paths.json` → `/vendor/etc/hdfconfig/alsa_paths.json` (`chmod 644`)
   - `audio_policy_config.xml` → `/vendor/etc/audio/audio_policy_config.xml` (`chmod 644`)

3. Make sure `/vendor/bin/hexagonrpcd` is auto-started from `oxygen_preinit.c` when `/dev/fastrpc-adsp` appears.

4. Restart audio services (or reboot):
   ```sh
   kill -9 $(pidof audio_host) $(pidof audio_server)
   ```

## Notes

- Verified working with YouTube (*Bad Apple!!*) in Oniro Browser and hardware/UI volume controls, **even without `tas2560_aac.bin`**.
- `RX1 Digital Volume` is used as a harmless placeholder for `Master Playback Volume` because OHOS `audio_server` handles software volume scaling cleanly (`HpaeGainNode`).
- `Speaker Amp Switch` replaces both `PCM Playback Switch` and `Master Playback Switch` so `RenderInitImpl()` and `RenderStartImpl()` succeed and enable the loudspeaker amp.
