#!/system/bin/sh
# The xiaozhi APK runs as untrusted_app, which SELinux (Enforcing) blocks from
# opening /dev/snd (kernel log: 'avc: denied { search } ... name="snd"
# tclass=dir'). Make SELinux permissive so the app can reach the ALSA devices.
# The R1 is rooted (Magisk), so setenforce must run via su.
su -c 'setenforce 0'
echo "SELinux: $(getenforce)"
