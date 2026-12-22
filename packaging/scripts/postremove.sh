#!/bin/sh
case "$1" in
    upgrade|1|2) exit 0 ;;
esac
# o link criado pela interface aponta para a config do usuário, que fica intacta
[ -L /etc/hidaccel.conf ] && rm -f /etc/hidaccel.conf
[ -d /run/systemd/system ] && systemctl daemon-reload || true
exit 0
