#!/bin/sh
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
    # numa atualização, reinicia o serviço se ele estiver rodando
    systemctl try-restart hidaccel.service || true
fi
exit 0
