<div align="center">

<img src="packaging/icone/hidaccel.svg" width="96" alt="ícone do hidaccel">

# hidaccel

**Aceleração de mouse estilo RawAccel para Linux, aplicada direto no kernel.**
Funciona em qualquer ambiente (KDE, GNOME, Hyprland, X11, Wayland) e **dentro dos jogos**, inclusive pelo Proton.

[English](README.md) · **Português (Brasil)**

[Baixar](https://github.com/Marcio2AA/hidaccel/releases/latest) · [Como funciona](#como-funciona) · [Opções](#opções) · [Jogos e anti-cheat](#jogos-e-anti-cheat)

<img src="docs/captura.png" width="820" alt="interface do hidaccel">

</div>

---

## Por que existe

No Windows, o [RawAccel](https://github.com/RawAccelOfficial/rawaccel) deixa você desenhar a curva de aceleração do mouse e ela vale até nos jogos. No Linux, as opções esbarram em algum limite:

| Caminho | Problema |
|---|---|
| Perfil *custom* do libinput | KWin (KDE) e Mutter (GNOME) não o expõem. E os jogos leem o mouse em **raw input**, que chega **sem** a aceleração do libinput |
| Módulos do kernel (maccel, leetmouse…) | São módulos sem assinatura: não carregam com **Secure Boot / lockdown**, exigido por anti-cheats como o EAC |
| Mouse virtual (uinput) | Cria um segundo dispositivo e acrescenta uma etapa de latência no espaço de usuário |

O **hidaccel** usa o **HID-BPF**, um recurso que já vem no kernel. Um programa pequeno e verificado pelo kernel altera o relatório do mouse **assim que ele chega pelo USB**, antes de qualquer outra coisa. Por isso a curva vale para o desktop, para o XWayland, para o Wine/Proton e para os jogos. Ele carrega normalmente com o lockdown `integrity` e não precisa de módulo nenhum.

## Como funciona

```
 mouse ──USB──▶ [ HID-BPF: aplica a curva ] ──▶ evdev ──▶ libinput / compositor ──▶ apps e jogos
                         ▲                                           (raw input incluído)
                         │ tabela de ganho (mapa BPF, atualizada ao vivo)
               hidaccel daemon (root) ◀── lê ── /etc/hidaccel.conf ─▶ ~/.config/hidaccel/hidaccel.conf
                         │                                                     ▲
                         └── escreve ── /run/hidaccel/estado ── lê ──▶ hidaccel-gui (você)
```

1. **Programa BPF** (`daemon/hidaccel.bpf.c`): a cada relatório do mouse (até 8000 por segundo), ele:
   - mede a velocidade: a distância exata (hipotenusa refinada por Newton, sem desvios, como o verificador do kernel exige) dividida pelo tempo desde o relatório anterior;
   - suaviza essa velocidade com uma média exponencial;
   - busca o multiplicador numa tabela de 1024 posições (0,25 contagem/ms cada, com interpolação linear);
   - multiplica X e Y e guarda o resto fracionário de cada eixo, para que movimentos lentos não percam precisão.
2. **Daemon** (`hidaccel daemon`, serviço `hidaccel.service`):
   - lê o *report descriptor* de cada dispositivo HID e descobre sozinho onde ficam X e Y;
   - anexa um programa por interface de mouse, e faz o mesmo ao conectar um mouse novo;
   - monta a tabela a partir da sua curva;
   - relê a config **assim que você salva**, mesmo com um jogo aberto.
3. **Interface** (`hidaccel-gui`):
   - grava `~/.config/hidaccel/hidaccel.conf` e mostra a curva, o estado do serviço e quais mouses estão recebendo a curva;
   - é feita em [Slint](https://slint.dev) com renderização por software: ocupa uns 26 MB de memória e não depende de Qt nem de GTK.

Se algo der errado (programa recusado pelo kernel, config inválida, serviço parado), o mouse simplesmente fica **1:1**, exatamente como sem o hidaccel.

## Requisitos

- Linux **x86_64** com **kernel 6.11 ou mais novo** e `CONFIG_HID_BPF=y`. Já vem assim no Arch, CachyOS, Fedora 41+ e Debian 13. No Ubuntu, a partir do 24.10 (ou do kernel HWE do 24.04.2). Para conferir:
  ```bash
  uname -r; zgrep -h CONFIG_HID_BPF /proc/config.gz /boot/config-$(uname -r) 2>/dev/null
  ```
- systemd e polkit (`pkexec`), presentes em qualquer desktop comum.
- Um mouse com eixos de 8 ou 16 bits. É o caso da grande maioria; veja [Limitações](#limitações).

## Instalação

Baixe o arquivo da sua distro na [página de releases](https://github.com/Marcio2AA/hidaccel/releases/latest):

| Sistema | Arquivo | Comando |
|---|---|---|
| Arch, CachyOS, Manjaro, EndeavourOS | `hidaccel-…-x86_64.pkg.tar.zst` | `sudo pacman -U ./hidaccel-*.pkg.tar.zst` |
| Fedora, openSUSE, Nobara | `hidaccel-….x86_64.rpm` | `sudo dnf install ./hidaccel-*.rpm` |
| Debian, Ubuntu, Mint, Pop!_OS | `hidaccel_…_amd64.deb` | `sudo apt install ./hidaccel_*_amd64.deb` |
| Qualquer outra | `hidaccel-…-x86_64.AppImage` | `chmod +x hidaccel-*.AppImage` e abra |

**Primeiro uso:**
1. Abra **hidaccel** no menu de aplicativos.
2. Clique em **Conectar**. O app pede a senha uma vez para ligar a sua config ao serviço e iniciá-lo. No AppImage, o botão se chama **Instalar serviço** e copia o serviço para `/usr/local`.
3. Ligue a chave **Aceleração** e escolha uma predefinição. Pronto: as mudanças valem na hora.

### Compilar do código

```bash
# Arch (PKGBUILD incluso)
cd packaging/arch && makepkg -si

# Manual: precisa de clang, libbpf, libelf e Rust
make -C daemon PREFIX=/usr && sudo make -C daemon install PREFIX=/usr
cd gui && cargo build --release && sudo install -Dm755 target/release/hidaccel-gui /usr/bin/hidaccel-gui
sudo install -Dm644 ../packaging/hidaccel.service /usr/lib/systemd/system/hidaccel.service
```

## Opções

Tudo pode ser ajustado pela interface ou à mão em `~/.config/hidaccel/hidaccel.conf` (há um exemplo comentado em [`packaging/hidaccel.conf.exemplo`](packaging/hidaccel.conf.exemplo)).

| Opção | O que faz |
|---|---|
| `ligado` | `sim` aplica a curva; `nao` solta o programa de todos os mouses |
| `dispositivos` | `*` para todos os mouses, ou uma lista de `vendor:product` em hex (`373b:11fe`), ou o fabricante inteiro (`373b:*`) |
| `modo` | `linear`, `classic`, `natural`, `power`, `pontos` ou `desligado` |
| `estilo` | `ganho`, como o padrão do RawAccel: a curva descreve o **ganho**, e a velocidade de saída é a integral dele. `legado`: a curva é o **multiplicador** direto |
| `sensibilidade` | multiplicador geral, aplicado em cima da curva |
| `aceleracao` | linear/classic: quanto o ganho sobe por contagem/ms · natural: rapidez até o limite · power: escala |
| `expoente` | classic: curvatura (2 = linear) · power: expoente |
| `offset` | velocidade (contagens/ms) abaixo da qual não há aceleração: a mira fina fica 1:1 |
| `cap` | linear/classic: ganho máximo · natural: limite · power: piso · `0` = sem cap |
| `suavizacao_ms` | janela da média da velocidade (0 = sem). 1–3 ms costuma ser o ideal a 1000–8000 Hz |
| `dpi` | DPI do mouse: converte a curva quando `unidade = pols` e dá a escala em m/s na interface |
| `pontos` | modo pontos: lista `velocidade:multiplicador` (até 64), ex. `0:1 6:1 20:1.4 45:1.7` |
| `pontos_v` | curva própria do eixo vertical no modo pontos; `igual` = usa a horizontal |
| `cauda` | depois do último ponto: `limite` (reta), `alinhar` (segue a inclinação da spline) ou um número (inclinação fixa) |
| `unidade` | velocidade da curva em `cms` (contagens/ms) ou `pols` (polegadas/s, independe do DPI) |
| `metrica` | `euclidiana`: a velocidade do vetor alimenta as curvas · `independente`: \|x\| vai na curva horizontal e \|y\| na vertical |
| `sensibilidade_v` | sensibilidade vertical relativa à horizontal (1 = igual) |
| `inverter_x`, `inverter_y` | `sim` inverte o eixo |
| `rotacao` | gira o movimento em graus (−180 a 180), para corrigir pegada torta |
| `snapping` | angle snapping em graus (0 = desligado): movimentos mais perto de um eixo que isso viram retos |
| `snapping_modo` | `corte` (zera o eixo menor) ou `suave` (comprime o ângulo perto do eixo, sem perder resolução) |
| `suavizacao_modo` | `tempo` (os ms são constante de tempo) ou `meia_vida` |
| `suavizacao_saida_ms` | suaviza o multiplicador aplicado (0 = sem): a sensibilidade muda aos poucos, sem atrasar o movimento |
| `polling_hz` | `0` mede o tempo real entre relatórios; um valor fixo (ex. `1000`) ignora o jitter do receptor |
| `bias` | `0` = componente (curva H no x, V no y) · `1` = uma sensibilidade só, misturada pelo ângulo (preserva a direção) |
| `dim_direita`, `dim_cima`, `dim_esquerda`, `dim_baixo`, `dim_diagonal` | Dimension: ganho por direção do movimento (1 = sem efeito) |
| `dim_alvo` | `sensibilidade` (multiplica a saída) ou `velocidade` (multiplica a velocidade antes da curva) |
| `mao_escala` | modulação pela aceleração da mão, por (unidade)/ms; positivo aumenta, negativo corta, `0` desliga |
| `mao_limite` | fator máximo (e 1/limite como mínimo) |
| `mao_sobre` | `ambos`, `aceleracao` (só quando a mão acelera) ou `desaceleracao` (só quando freia) |
| `mao_alvo` | `sensibilidade` ou `velocidade` |
| `mao_suavizacao` | `baixa`, `normal` ou `alta` (2, 5 ou 12 ms na detecção) |

### Unidades

A velocidade é medida em **contagens por milissegundo** (c/ms), como no RawAccel:

```
c/ms = DPI × velocidade da mão (m/s) ÷ 25,4
```

A 800 DPI, mover o mouse a 1 m/s dá ~31 c/ms. A 1600 DPI, a mesma mão dá ~63 c/ms. Por isso as predefinições da interface se ajustam ao DPI escolhido.

### Fórmulas (x = max(0, v − offset))

| Modo | Ganho (ou multiplicador, no legado) |
|---|---|
| linear | `1 + aceleracao·x`, limitado ao `cap` |
| classic | `1 + (aceleracao·x)^(expoente−1)`, limitado ao `cap` |
| natural | `limite − (limite−1)·e^(−aceleracao·x)` |
| power | `(aceleracao·v)^expoente`, nunca abaixo do piso |
| pontos | spline cúbica monotônica (Fritsch–Carlson) pelos pontos: passa por todos sem ultrapassá-los; antes do 1º ponto vale o valor dele (offset) |

O resultado final é multiplicado pela `sensibilidade` (e, no eixo Y, também pela `sensibilidade_v`).

### Recursos inspirados no Custom Curve

O modo `pontos` e as opções de eixo seguem as funções principais do Custom Curve (Grady Interface Solutions, Windows): curva livre por pontos de controle com spline, cauda reta ou alinhada, curvas horizontal e vertical separadas, métrica euclidiana ou independente, velocidade em pol/s, inverter eixos, rotação e angle snapping. Também entraram a modulação pela aceleração da mão, o Dimension (ganho por direção), o Bias, o snapping suave, a suavização da saída, a taxa de polling fixa e o **histórico**: o serviço grava a velocidade em janelas de 100 ms em `/run/hidaccel/historico`, e a interface mostra as barras no gráfico, com pico, RMS, taxa do mouse e jitter. As fórmulas do Custom Curve para a mão, o Dimension e o Bias não são publicadas; as do hidaccel estão no código (`daemon/hidaccel.c`). Ficaram de fora os perfis por aplicativo.

## Jogos e anti-cheat

- O hidaccel foi testado com o **Fortnite** (Easy Anti-Cheat para Linux) pelo Heroic + GE-Proton, num kernel com Secure Boot e lockdown `integrity`. O jogo rodou normalmente e a curva valeu dentro da partida.
- Ele **não injeta** movimento, não cria dispositivo falso e não toca no processo do jogo: só transforma o movimento do seu mouse real, como o RawAccel faz no Windows.
- **Mesmo assim, não há nenhuma garantia oficial** de anti-cheat algum. Use por sua conta e risco. Se quiser zerar qualquer dúvida antes de uma partida ranqueada, desligue a chave **Aceleração**: o programa é desanexado do mouse por completo.
- Em geral, deixe o perfil do compositor em **flat** (sem aceleração). Assim só a curva do hidaccel atua.

## Linha de comando

```bash
hidaccel curva        # mostra a curva da config atual (tabela + gráfico em texto)
hidaccel mouses       # lista os mouses e o formato detectado
journalctl -u hidaccel -f   # log do serviço
cat /run/hidaccel/estado    # o que está anexado agora
```

## Desinstalar

Remova o pacote pelo gerenciador da distro (`sudo pacman -R hidaccel`, `sudo dnf remove hidaccel` ou `sudo apt remove hidaccel`). O serviço é parado e o mouse volta ao normal na hora. A sua config em `~/.config/hidaccel` fica guardada.

Se você usou o AppImage, rode:
```bash
sudo systemctl disable --now hidaccel
sudo rm /etc/systemd/system/hidaccel.service /usr/local/bin/hidaccel /etc/hidaccel.conf
sudo rm -r /usr/local/lib/hidaccel
```

## Limitações

- Mouses com eixos de **12 bits compactados** (comum em receptores Logitech) ainda não são suportados. Aparecem como ignorados em `hidaccel mouses`.
- Uma curva só, aplicada a todos os mouses escolhidos. Curvas por dispositivo, anisotropia (X ≠ Y) e rotação, como no RawAccel, ficam para versões futuras.
- O serviço lê a config de **um** usuário: a do último que clicou em **Conectar**.
- Pacotes apenas para x86_64.

## Testes

`tests/teste-uhid.py` cria um mouse virtual (uhid) com velocidades exatas e confere a saída no evdev contra a curva. Os casos cobertos são: linear, cap, direções, diagonal, métrica independente, pontos (com cauda e pol/s), sensibilidade e curva vertical, inverter, rotação, snapping (corte e suave), polling fixo, suavização da saída, histórico, bias, Dimension, aceleração da mão, troca de config ao vivo, desligar e ficar sem config. Precisa de root:

```bash
make -C daemon && sudo python3 -I tests/teste-uhid.py daemon/hidaccel daemon/hidaccel.bpf.o
```

## Licença

[GPL-3.0-or-later](LICENSE). O programa BPF e o daemon são GPL-2.0-or-later, compatíveis com ela. A interface usa o [Slint](https://slint.dev) sob a licença GPLv3.
