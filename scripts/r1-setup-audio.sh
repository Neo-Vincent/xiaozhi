#!/system/bin/sh
# Configure the Phicomm R1 AK7755 audio codec (ALSA card 2) for playback on the
# TPA3118D2 speaker amp.
#
# Verified working path (2026-08, on real R1): the DAC is fed DIRECTLY from the
# serial input SDIN1 (DAC MUX=SDIN1), NOT through the internal DSP. The DSP path
# (DAC MUX=DSP) is what the stock Xiaoai uses, but it needs its firmware and is
# easy to get wrong. For music/TTS playback use the direct path.
#
# Two things are critical:
#   1. CLKO must be enabled and set to 256fs (auto-follows the sample rate).
#      With "CLKO=L" (default) there is no codec master clock and playback is
#      dead silent; with a FIXED rate (e.g. 12.288MHz) 44.1kHz material is
#      pitched/distorted.
#   2. LineOut Amp1/2 must be On (drives the TPA3118D2 input).
#
# BOOL controls use numeric values (0/1); ENUM controls use strings.
set -x

# --- Clock: enable CLKO output, auto-match sample rate ---
tinymix -D 2 "CLKO pin" "CLKO Out Enable"
tinymix -D 2 "CLKO Output Clock" 256fs

# --- Playback path: direct SDIN1 -> DAC, unmute, max volume ---
tinymix -D 2 "DAC MUX" SDIN1
tinymix -D 2 "DAC Mute" 0
tinymix -D 2 "DAC Digital Volume L" 255
tinymix -D 2 "DAC Digital Volume R" 255

# --- Analog line-out to the TPA3118D2 speaker amp ---
tinymix -D 2 "Line Out Volume 1" 15
tinymix -D 2 "Line Out Volume 2" 15
tinymix -D 2 "LineOut Amp1" On
tinymix -D 2 "LineOut Amp2" On

# --- Capture path: enable digital mic outputs to the DSP ---
tinymix -D 2 "SDOUT1 MUX" "DSP"
tinymix -D 2 "SDOUT2 MUX" "DSP"
tinymix -D 2 "SDOUT1 Enable Switch" 1
tinymix -D 2 "SDOUT2 Enable Switch" 1
tinymix -D 2 "ADC Mute" 0
tinymix -D 2 "ADC2 Mute" 0

# Mic input gains
tinymix -D 2 "MIC Input Volume L" 0
tinymix -D 2 "MIC Input Volume R" 0
tinymix -D 2 "ADC Digital Volume L" 207
tinymix -D 2 "ADC Digital Volume R" 207

exit 0
