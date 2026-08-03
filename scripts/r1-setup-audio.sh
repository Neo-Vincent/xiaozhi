#!/system/bin/sh
# Configure the Phicomm R1 AK7755 audio codec (ALSA card 2) for full-duplex
# capture + playback so xiaozhi-cli can record from the mic array and play
# TTS on the speaker.
#
# BOOL controls use numeric values (0/1); ENUM controls use strings.
set -x

# --- Playback path: unmute DAC, set volume ---
tinymix -D 2 "DAC Mute" 0
tinymix -D 2 "DAC Digital Volume L" 231
tinymix -D 2 "DAC Digital Volume R" 231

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
