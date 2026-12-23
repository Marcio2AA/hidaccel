Aceleração de mouse estilo RawAccel para Linux, aplicada no kernel via HID-BPF — funciona no desktop e dentro dos jogos (inclusive pelo Proton).

### Novidades da 1.2.0 — mais recursos do Custom Curve

- **Histórico:** o serviço grava a velocidade em janelas de 100 ms e a interface mostra barras no gráfico, com pico, RMS, taxa real do mouse e jitter. Ajuda a decidir onde a curva deve parar de subir.
- **Aceleração da mão:** um fator extra quando a mão acelera ou freia (escala, limite, modo, alvo e suavização da detecção).
- **Dimension:** ganho por direção (direita, cima, esquerda, baixo e diagonais) sem entortar o ângulo.
- **Bias:** mistura as sensibilidades horizontal e vertical pelo ângulo, para a diagonal manter a direção.
- **Snapping suave:** comprime o ângulo perto dos eixos em vez de cortar.
- **Suavização da saída**, **suavização por meia-vida**, **taxa do mouse fixa**, **cauda com inclinação fixa** e **DPI efetivo** na dica do gráfico.

Atualize o serviço e a interface juntos: a interface 1.2.0 grava opções que o serviço 1.1.0 não conhece.

### Novidades da 1.1.0 — recursos do Custom Curve

- **Modo Pontos:** desenhe a curva no gráfico com até 64 pontos de controle, ligados por uma spline suave que não passa dos pontos. Arrastar move, duplo clique cria, botão direito apaga. Depois do último ponto, a curva fica reta ou segue a inclinação.
- **Curva vertical separada** e **sensibilidade vertical**.
- **Métrica euclidiana ou independente** (cada eixo com a sua velocidade e a sua curva).
- **Velocidade em pol/s**, para a curva valer igual em qualquer DPI.
- **Inverter X/Y, rotação e angle snapping**, aplicados no kernel junto com a curva.

Atualize o serviço e a interface juntos: a interface 1.1.0 grava opções que o serviço 1.0.0 não conhece.

### Qual arquivo baixar

| Sistema | Arquivo | Instalar |
|---|---|---|
| Arch, CachyOS, Manjaro | `hidaccel-*-x86_64.pkg.tar.zst` | `sudo pacman -U ./hidaccel-*.pkg.tar.zst` |
| Fedora, openSUSE | `hidaccel-*.x86_64.rpm` | `sudo dnf install ./hidaccel-*.rpm` |
| Debian, Ubuntu, Mint, Pop!_OS | `hidaccel_*_amd64.deb` | `sudo apt install ./hidaccel_*_amd64.deb` |
| Qualquer distro | `hidaccel-*-x86_64.AppImage` | `chmod +x` e abrir; o app oferece instalar o serviço |

Depois de instalar, abra **hidaccel** no menu e clique em **Conectar** (pede a senha uma vez).

Requer kernel **6.11 ou mais novo** com `CONFIG_HID_BPF` (padrão em Arch, Fedora, CachyOS e Debian 13). Veja o [README](https://github.com/Marcio2AA/hidaccel#readme) para detalhes.
