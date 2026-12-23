#!/usr/bin/env python3
# Teste automático: cria um mouse virtual (uhid) com o descritor do Compx,
# manda movimentos com velocidade conhecida e confere a saída no evdev.
# Rodar como root:  python3 -I teste-uhid.py <hidaccel> <bpf.o>
import glob, os, select, struct, subprocess, sys, threading, time

HIDACCEL, BPF = sys.argv[1], sys.argv[2]
DIR = os.path.dirname(os.path.abspath(__file__))
CONF = '/tmp/hidaccel-teste.conf'
open(CONF, 'w').write('''dispositivos = 1234:abcd
modo = linear
estilo = legado
sensibilidade = 1.0
aceleracao = 0.1
offset = 0
cap = 4
suavizacao_ms = 1
''')
RDESC = bytes.fromhex('05010902a1010901a1000509190129051500250195057501810295017503810105010930093116008026ff7f751095028106c0a100050109381581257f750895018106c0a100050c0a3802950175081581257f8106c0c0')
TAM = 4376

def ev(tipo, corpo):
    b = struct.pack('<I', tipo) + corpo
    return b + b'\0' * (TAM - len(b))

uhid = os.open('/dev/uhid', os.O_RDWR)
cria = (b'hidaccel teste'.ljust(128, b'\0') + b''.ljust(64, b'\0') + b''.ljust(64, b'\0') +
        struct.pack('<HHIIII', len(RDESC), 3, 0x1234, 0xabcd, 1, 0) + RDESC.ljust(4096, b'\0'))
os.write(uhid, ev(11, cria))
time.sleep(0.5)

d = subprocess.Popen([HIDACCEL, 'daemon', '-c', CONF, '--bpf', BPF], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
log = []
threading.Thread(target=lambda: [log.append(l.rstrip()) for l in d.stdout], daemon=True).start()
time.sleep(2.0)

nos = glob.glob('/sys/bus/hid/devices/*:1234:ABCD.*/input/input*/event*')
fd = os.open('/dev/input/' + os.path.basename(nos[0]), os.O_RDONLY | os.O_NONBLOCK)
# leitor em processo separado (a espera ativa do envio não pode atrasá-lo)
import signal
le, es = os.pipe()
import warnings; warnings.simplefilter('ignore')
leitor = os.fork()
if leitor == 0:
    os.close(le)
    acc = [0, 0]
    pedido = [False]
    signal.signal(signal.SIGUSR1, lambda *a: pedido.__setitem__(0, True))
    while True:
        try:
            r, _, _ = select.select([fd], [], [], 0.02)
        except InterruptedError:
            r = []
        if r:
            dados = os.read(fd, 24 * 4096)
            for i in range(0, len(dados) - 23, 24):
                _, _, t, c, v = struct.unpack('qqHHi', dados[i:i + 24])
                if t == 2 and c in (0, 1): acc[c] += v
                if t == 0 and c == 3: os.write(2, b'SYN_DROPPED!\n')
        if pedido[0]:
            pedido[0] = False
            os.write(es, struct.pack('qq', acc[0], acc[1]))
            acc[0] = acc[1] = 0
os.close(es)
time.sleep(0.3)
soma = {'x': 0, 'y': 0}
def coletar():
    os.kill(leitor, signal.SIGUSR1)
    x, y = struct.unpack('qq', os.read(le, 16))
    soma['x'], soma['y'] = x, y

def rel(dx, dy):
    corpo = struct.pack('<H', 7) + struct.pack('<Bhhbb', 0, dx, dy, 0, 0).ljust(4096, b'\0')
    os.write(uhid, ev(12, corpo))

def fase(nome, dx, dy, intervalo_us, n, esperado):
    coletar()
    t = time.perf_counter_ns()
    for _ in range(n):
        rel(dx, dy)
        t += intervalo_us * 1000
        while time.perf_counter_ns() < t: pass
    time.sleep(0.15)
    coletar()
    entrada = abs(dx) * n + abs(dy) * n
    saida = abs(soma['x']) + abs(soma['y'])
    m = saida / entrada
    ok = abs(m - esperado) / esperado < 0.02
    print(f"{'OK ' if ok else 'ERRO'} {nome:34s} entrada {entrada:6d}  saída {saida:7d}  ×{m:.3f} (esperado ×{esperado:.3f})", flush=True)
    time.sleep(0.05)
    return ok

res = [
    fase('lento: 1 c/ms (dx=1 a cada 1 ms)', 1, 0, 1000, 400, 1.1),
    fase('médio: 8 c/ms (dx=2 a cada 250 µs)', 2, 0, 250, 3000, 1.8),
    fase('rápido: 64 c/ms, cap ×4', 8, 0, 125, 4000, 4.0),
    fase('esquerda: 8 c/ms (dx=-2)', -2, 0, 250, 3000, 1.8),
    fase('vertical: 8 c/ms (dy=2)', 0, 2, 250, 3000, 1.8),
    fase('diagonal: 8,49 c/ms (dx=dy=1,5 média)', 2, 2, 333, 3000, 1.849),
]

def fase_vet(nome, dx, dy, intervalo_us, n, ex, ey):
    """confere o vetor de saída (com sinal) contra ex, ey por relatório"""
    coletar()
    t = time.perf_counter_ns()
    for _ in range(n):
        rel(dx, dy)
        t += intervalo_us * 1000
        while time.perf_counter_ns() < t: pass
    time.sleep(0.15)
    coletar()
    ox, oy = soma['x'] / n, soma['y'] / n
    ok = abs(ox - ex) <= 0.03 * max(abs(ex), 1) and abs(oy - ey) <= 0.03 * max(abs(ey), 1)
    print(f"{'OK ' if ok else 'ERRO'} {nome:34s} saída/relatório ({ox:7.3f}, {oy:7.3f}) esperado ({ex:.3f}, {ey:.3f})", flush=True)
    time.sleep(0.05)
    return ok

def conf(txt):
    open(CONF, 'w').write('dispositivos = 1234:abcd\nestilo = legado\nsuavizacao_ms = 1\n' + txt)
    time.sleep(0.8)

# recursos estilo Custom Curve
conf('modo = linear\naceleracao = 0.1\ncap = 4\nmetrica = independente\n')
res.append(fase('independente: diagonal 6+6 c/ms', 2, 2, 333, 3000, 1.6))
conf('modo = pontos\npontos = 0:1 4:1 8:3\n')
res.append(fase('pontos: 1 c/ms no trecho plano', 1, 0, 1000, 400, 1.0))
res.append(fase('pontos: 8 c/ms no último ponto', 2, 0, 250, 3000, 3.0))
conf('modo = pontos\npontos = 0:1 4:1 8:3\ncauda = alinhar\n')
res.append(fase('pontos: cauda alinhada a 16 c/ms', 4, 0, 250, 3000, 7.0))
conf('modo = pontos\nunidade = pols\ndpi = 500\npontos = 0:1 8:1 16:3\n')
res.append(fase('pol/s: 8 c/ms = 16 pol/s a 500 DPI', 2, 0, 250, 3000, 3.0))
conf('modo = pontos\npontos = 0:2 100:2\nsensibilidade_v = 0.5\n')
res.append(fase_vet('sensibilidade_v 0.5: vertical', 0, 2, 250, 2000, 0, 2.0))
res.append(fase_vet('sensibilidade_v 0.5: horizontal', 2, 0, 250, 2000, 4.0, 0))
conf('modo = pontos\npontos = 0:2\npontos_v = 0:3\n')
res.append(fase_vet('pontos_v: curva vertical própria', 1, 1, 500, 2000, 2.0, 3.0))
conf('modo = pontos\npontos = 0:1\ninverter_x = sim\n')
res.append(fase_vet('inverter_x', 2, 1, 500, 2000, -2.0, 1.0))
conf('modo = pontos\npontos = 0:1\nrotacao = 90\n')
res.append(fase_vet('rotação 90°', 2, 0, 500, 2000, 0, 2.0))
conf('modo = pontos\npontos = 0:1\nrotacao = 30\n')
res.append(fase_vet('rotação 30°', 4, 0, 500, 2000, 3.464, 2.0))
conf('modo = pontos\npontos = 0:1\nsnapping = 10\n')
res.append(fase_vet('snapping 10°: 7° vira horizontal', 8, 1, 500, 2000, 8.0, 0))
res.append(fase_vet('snapping 10°: 27° passa', 2, 1, 500, 2000, 2.0, 1.0))

# itens rápidos
conf('modo = linear\naceleracao = 0.1\ncap = 4\npolling_hz = 1000\n')
res.append(fase('polling fixo 1000 Hz: 8 c/ms vira 2', 2, 0, 250, 3000, 1.2))
conf('modo = linear\naceleracao = 0.1\ncap = 4\nsuavizacao_saida_ms = 5\n')
res.append(fase('suavização da saída 5 ms: 8 c/ms', 2, 0, 250, 3000, 1.8))
conf('modo = pontos\npontos = 0:1 4:1 8:3\ncauda = 0.25\n')
res.append(fase('cauda com inclinação 0,25 a 16 c/ms', 4, 0, 250, 3000, 5.0))

# histórico gravado pelo daemon
conf('modo = pontos\npontos = 0:1\n')
fase('(histórico) 8 c/ms a 4000 Hz', 2, 0, 250, 4000, 1.0)
time.sleep(0.7)
hl = dict(l.split(' ', 1) for l in open('/run/hidaccel/historico').read().splitlines())
vs = [float(x) for x in hl['v'].split()]
pico, taxa = max(vs[-6:]), float(hl['taxa'])
okh = abs(pico - 8) < 0.4 and abs(taxa - 4000) < 300
print(f"{'OK ' if okh else 'ERRO'} histórico: pico {pico:.2f} c/ms (esperado 8), taxa {taxa:.0f} Hz (esperado 4000), jitter {hl['jitter_us']} µs", flush=True)
res.append(okh)

# médios: bias, Dimension, snapping soft, mão
conf('modo = pontos\npontos = 0:2\nsensibilidade_v = 0.5\nbias = 1\n')
res.append(fase_vet('bias 1: diagonal com H 2× e V 1×', 1, 1, 500, 2000, 1.5, 1.5))
res.append(fase_vet('bias 1: horizontal', 2, 0, 500, 2000, 4.0, 0))
res.append(fase_vet('bias 1: vertical', 0, 2, 500, 2000, 0, 2.0))
conf('modo = pontos\npontos = 0:1\ndim_direita = 2\n')
res.append(fase_vet('dimension: direita 2×', 2, 0, 500, 2000, 4.0, 0))
res.append(fase_vet('dimension: esquerda 1×', -2, 0, 500, 2000, -2.0, 0))
res.append(fase_vet('dimension: diagonal ↘ 1,5×', 1, 1, 500, 2000, 1.5, 1.5))
conf('modo = linear\naceleracao = 0.1\ncap = 4\ndim_direita = 2\ndim_alvo = velocidade\n')
res.append(fase('dimension na velocidade: 8→16 c/ms', 2, 0, 250, 3000, 2.6))
conf('modo = pontos\npontos = 0:1\nsnapping = 30\nsnapping_modo = suave\n')
res.append(fase_vet('snapping suave 30°: 11,3° vira 4,3°', 10, 2, 500, 2000, 10.170, 0.758))
res.append(fase_vet('snapping suave 30°: 45° não muda', 3, 3, 500, 2000, 3.0, 3.0))
conf('modo = pontos\npontos = 0:1\nmao_escala = 2\nmao_limite = 2\nmao_sobre = aceleracao\n')
res.append(fase('mão: velocidade constante não muda', 2, 0, 250, 3000, 1.0))
# rampa: dx de 1 a 8 em 100 ms → a mão acelera
coletar()
t = time.perf_counter_ns(); ent = 0
for k in range(400):
    passo = 1 + k * 7 // 399
    rel(passo, 0); ent += passo
    t += 250000
    while time.perf_counter_ns() < t: pass
time.sleep(0.15); coletar()
mr = soma['x'] / ent
okm = mr > 1.25
print(f"{'OK ' if okm else 'ERRO'} {'mão: acelerando aumenta':34s} entrada {ent:6d}  saída {soma['x']:7d}  ×{mr:.3f} (esperado > 1,25)", flush=True)
res.append(okm)
time.sleep(0.05)

# troca de config ao vivo: sensibilidade 0.5, desligado → espera ×0.5
open(CONF, 'w').write('dispositivos = 1234:abcd\nmodo = desligado\nsensibilidade = 0.5\n')
time.sleep(0.8)
res.append(fase('config ao vivo: desligado, sens 0.5', 2, 0, 250, 2000, 1.0))
open(CONF, 'w').write('dispositivos = *\nligado = sim\nmodo = linear\nestilo = legado\naceleracao = 0\nsensibilidade = 0.5\nsuavizacao_ms = 1\n')
time.sleep(1.6)
res.append(fase('config ao vivo: todos os mouses, sens 0.5', 2, 0, 250, 2000, 0.5))
open(CONF, 'w').write('dispositivos = *\nligado = nao\nmodo = linear\nsensibilidade = 0.5\n')
time.sleep(1.6)
res.append(fase('ligado = nao (programa solto)', 2, 0, 250, 2000, 1.0))
os.unlink(CONF)
time.sleep(1.6)
res.append(fase('sem config (desligado)', 2, 0, 250, 2000, 1.0))
print(open('/run/hidaccel/estado').read())

os.kill(leitor, signal.SIGKILL)
d.terminate(); d.wait(timeout=5)
os.write(uhid, ev(1, b''))
print('\nlog do daemon:')
for l in log: print('  ', l)
print('\nRESULTADO:', 'TUDO OK' if all(res) else 'FALHOU')
