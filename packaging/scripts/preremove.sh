#!/bin/sh
# deb: "upgrade" · rpm: 1 = atualização · arch: pre_remove só roda na remoção
case "$1" in
    upgrade|1|2) exit 0 ;;
esac
if [ -d /run/systemd/system ]; then
    systemctl disable --now hidaccel.service 2>/dev/null || true
fi
exit 0
