#!/bin/sh
for i in $(seq 1 30); do
    [ -e /dev/snd/controlC0 ] && break
    sleep 1
done
amixer -c 0 cset name="QUIN_MI2S_RX Audio Mixer MultiMedia1" 1 >/dev/null 2>&1
amixer -c 0 cset name="Speaker Amp Gain Volume" 14 >/dev/null 2>&1
amixer -c 0 cset name="Speaker ASI Channel" "Left+Right" >/dev/null 2>&1
amixer -c 0 cset name="Speaker Amp High-pass" "Off" >/dev/null 2>&1
amixer -c 0 cset name="Speaker Amp Switch" 1 >/dev/null 2>&1
amixer -c 0 cset name="Earpiece Amp Gain Volume" 9 >/dev/null 2>&1
amixer -c 0 cset name="Earpiece ASI Channel" "Left+Right" >/dev/null 2>&1
amixer -c 0 cset name="Earpiece Amp High-pass" "1 kHz" >/dev/null 2>&1
amixer -c 0 cset name="Earpiece Amp Switch" 1 >/dev/null 2>&1
