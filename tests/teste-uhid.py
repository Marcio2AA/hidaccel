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
