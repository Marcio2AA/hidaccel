Aceleração de mouse estilo RawAccel para Linux, aplicada no kernel via HID-BPF — funciona no desktop e dentro dos jogos (inclusive pelo Proton).

### Qual arquivo baixar

| Sistema | Arquivo | Instalar |
|---|---|---|
| Arch, CachyOS, Manjaro | `hidaccel-*-x86_64.pkg.tar.zst` | `sudo pacman -U ./hidaccel-*.pkg.tar.zst` |
| Fedora, openSUSE | `hidaccel-*.x86_64.rpm` | `sudo dnf install ./hidaccel-*.rpm` |
| Debian, Ubuntu, Mint, Pop!_OS | `hidaccel_*_amd64.deb` | `sudo apt install ./hidaccel_*_amd64.deb` |
| Qualquer distro | `hidaccel-*-x86_64.AppImage` | `chmod +x` e abrir; o app oferece instalar o serviço |

Depois de instalar, abra **hidaccel** no menu e clique em **Conectar** (pede a senha uma vez).

Requer kernel **6.11 ou mais novo** com `CONFIG_HID_BPF` (padrão em Arch, Fedora, CachyOS e Debian 13). Veja o [README](https://github.com/Marcio2AA/hidaccel#readme) para detalhes.
