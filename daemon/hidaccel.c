// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * hidaccel: aceleração de mouse estilo RawAccel no Linux via HID-BPF.
 *
 *   hidaccel daemon  [-c arquivo]   anexa aos mouses e aplica a curva (root)
 *   hidaccel curva   [-c arquivo]   mostra a curva configurada
 *   hidaccel mouses  [-c arquivo]   lista os mouses encontrados e o formato
 */
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <bpf/libbpf.h>
#include "hidaccel.h"

#ifndef HA_BPF_OBJ
#define HA_BPF_OBJ "/usr/local/lib/hidaccel/hidaccel.bpf.o"
#endif
#define CONF_PADRAO "/etc/hidaccel.conf"
#define ESTADO_DIR "/run/hidaccel"
#define ESTADO_ARQ ESTADO_DIR "/estado"
#ifndef HA_VERSAO
#define HA_VERSAO "1.0.0"
#endif

/* ------------------------------------------------------------ config */

enum modo { M_DESLIGADO, M_LINEAR, M_CLASSIC, M_NATURAL, M_POWER };
static const char *nomes_modo[] = { "desligado", "linear", "classic", "natural", "power" };

struct conf {
	char disp[16][16];
	int ndisp;
	int ligado;
	enum modo modo;
	int ganho;         /* 1 = estilo "gain" do RawAccel, 0 = legado */
	double sens, acel, expo, offset, cap, suav_ms;
};

static void conf_padrao(struct conf *c)
{
	memset(c, 0, sizeof *c);
	strcpy(c->disp[0], "*");
	c->ndisp = 1;
	c->ligado = 1;
	c->modo = M_LINEAR;
	c->ganho = 1;
	c->sens = 1.0;
	c->acel = 0.02;
	c->expo = 2.0;
	c->offset = 0.0;
	c->cap = 2.0;
	c->suav_ms = 2.0;
}

static char *aparar(char *s)
{
	while (*s == ' ' || *s == '\t') s++;
	char *f = s + strlen(s);
	while (f > s && (f[-1] == ' ' || f[-1] == '\t' || f[-1] == '\n' || f[-1] == '\r')) *--f = 0;
	return s;
}

static int conf_ler(const char *arq, struct conf *c, char *erro, size_t nerro)
{
	conf_padrao(c);
	FILE *f = fopen(arq, "r");
	if (!f && errno == ENOENT) { c->ligado = 0; snprintf(erro, nerro, "sem config em %s", arq); return 1; }
	if (!f) { snprintf(erro, nerro, "não abriu %s: %s", arq, strerror(errno)); return -1; }
	char linha[512];
	int n = 0;
	while (fgets(linha, sizeof linha, f)) {
		n++;
		char *h = strchr(linha, '#');
		if (h) *h = 0;
		char *s = aparar(linha);
		if (!*s) continue;
		char *eq = strchr(s, '=');
		if (!eq) { snprintf(erro, nerro, "linha %d: falta '='", n); fclose(f); return -1; }
		*eq = 0;
		char *k = aparar(s), *v = aparar(eq + 1);
		char *fim = NULL;
		double d = strtod(v, &fim);
		int num = fim && fim != v && !*aparar(fim);
		if (!strcmp(k, "dispositivos")) {
			c->ndisp = 0;
			for (char *t = strtok(v, " ,"); t && c->ndisp < 16; t = strtok(NULL, " ,"))
				snprintf(c->disp[c->ndisp++], sizeof c->disp[0], "%s", t);
		} else if (!strcmp(k, "modo")) {
			int ok = 0;
			for (int i = 0; i < 5; i++)
				if (!strcasecmp(v, nomes_modo[i])) { c->modo = i; ok = 1; }
			if (!ok) { snprintf(erro, nerro, "linha %d: modo '%s' desconhecido", n, v); fclose(f); return -1; }
		} else if (!strcmp(k, "ligado")) {
			if (!strcasecmp(v, "sim") || !strcmp(v, "1") || !strcasecmp(v, "true")) c->ligado = 1;
			else if (!strcasecmp(v, "nao") || !strcasecmp(v, "não") || !strcmp(v, "0") || !strcasecmp(v, "false")) c->ligado = 0;
			else { snprintf(erro, nerro, "linha %d: ligado deve ser sim ou nao", n); fclose(f); return -1; }
		} else if (!strcmp(k, "estilo")) {
			if (!strcasecmp(v, "ganho")) c->ganho = 1;
			else if (!strcasecmp(v, "legado")) c->ganho = 0;
			else { snprintf(erro, nerro, "linha %d: estilo deve ser ganho ou legado", n); fclose(f); return -1; }
		} else if (!num) {
			snprintf(erro, nerro, "linha %d: '%s' precisa de um número", n, k); fclose(f); return -1;
		} else if (!strcmp(k, "sensibilidade")) c->sens = d;
		else if (!strcmp(k, "aceleracao")) c->acel = d;
		else if (!strcmp(k, "expoente")) c->expo = d;
		else if (!strcmp(k, "offset")) c->offset = d;
		else if (!strcmp(k, "cap") || !strcmp(k, "limite")) c->cap = d;
		else if (!strcmp(k, "suavizacao_ms")) c->suav_ms = d;
		else if (!strcmp(k, "dpi")) { /* só usado pela interface */ }
		else { snprintf(erro, nerro, "linha %d: opção '%s' desconhecida", n, k); fclose(f); return -1; }
	}
	fclose(f);
	if (c->sens <= 0 || c->sens > 20) { snprintf(erro, nerro, "sensibilidade fora de 0..20"); return -1; }
	if (c->acel < 0 || c->offset < 0 || c->cap < 0 || c->suav_ms < 0 || c->suav_ms > 20) {
		snprintf(erro, nerro, "aceleracao, offset, cap e suavizacao_ms (até 20) não podem ser negativos"); return -1;
	}
	return 0;
}

/* ------------------------------------------------------------ curvas */

/* f(v): ganho (estilo ganho) ou multiplicador (legado), sem a sensibilidade.
 * v em contagens/ms. */
static double curva_f(const struct conf *c, double v)
{
	double x = v - c->offset;
	if (x < 0) x = 0;
	double f = 1.0;
	switch (c->modo) {
	case M_DESLIGADO: return 1.0;
	case M_LINEAR:  f = 1.0 + c->acel * x; break;
	case M_CLASSIC: f = 1.0 + pow(c->acel * x, c->expo - 1.0); break;
	case M_NATURAL: {
		double lim = c->cap > 1.0 ? c->cap : 2.0;
		return lim - (lim - 1.0) * exp(-c->acel * x);
	}
	case M_POWER:
		if (v <= 0) return c->cap > 0 ? c->cap : 1.0;
		f = pow(c->acel * v, c->expo);
		if (c->cap > 0 && f < c->cap) f = c->cap;   /* no power o cap é o piso */
		return f;
	}
	if (c->cap > 0 && f > c->cap) f = c->cap;
	return f;
}

/* multiplicador final aplicado ao movimento na velocidade v */
static double multiplicador(const struct conf *c, double v)
{
	double m;
	if (!c->ganho || c->modo == M_DESLIGADO || v <= 0) {
		m = curva_f(c, v);
	} else {
		/* estilo ganho: velocidade de saída = integral do ganho; mult = saída / v */
		int passos = (int)(v / 0.01) + 1;
		double h = v / passos, s = 0;
		for (int k = 0; k < passos; k++)
			s += (curva_f(c, k * h) + curva_f(c, (k + 1) * h)) * 0.5 * h;
		m = s / v;
	}
	return m * c->sens;
}

static void montar_tabela(const struct conf *c, __u32 *t)
{
	for (int i = 0; i < HA_N_TAB; i++) {
		double m = multiplicador(c, i * (double)HA_PASSO / HA_UM);
		if (m < 0) m = 0;
		if (m > 60000) m = 60000;
		t[i] = (__u32)lround(m * HA_UM);
	}
}

/* ------------------------------------------------------- descritor HID */

struct formato {
	int ok;
	int rid;        /* 0 se o dispositivo não usa report ID */
	int x_byte, y_byte, eixo_bytes, tam_min;
	char motivo[96];
};

static void analisar_rdesc(const uint8_t *b, size_t n, struct formato *fm)
{
	uint32_t upage = 0, rsize = 0, rcount = 0, rid = 0;
	uint32_t pilha[8][4]; int npilha = 0;
	uint32_t us[64]; int nus = 0, faixa = 0; uint32_t umin = 0, umax = 0;
	int bits[256] = {0};
	int usa_id = 0;
	int xr = -1, xb = -1, yb = -1, xs = 0, ys = 0;
	memset(fm, 0, sizeof *fm);

	for (size_t i = 0; i < n;) {
		uint8_t p = b[i];
		if (p == 0xfe) { if (i + 1 >= n) break; i += 3 + b[i + 1]; continue; }
		int sz = p & 3; if (sz == 3) sz = 4;
		int tipo = (p >> 2) & 3, tag = p >> 4;
		if (i + 1 + sz > n) break;
		uint32_t val = 0;
		for (int k = 0; k < sz; k++) val |= (uint32_t)b[i + 1 + k] << (8 * k);
		i += 1 + sz;
		if (tipo == 1) {                         /* global */
			switch (tag) {
			case 0: upage = val; break;
			case 7: rsize = val; break;
			case 8: rid = val & 0xff; usa_id = 1; break;
			case 9: rcount = val; break;
			case 10: if (npilha < 8) { pilha[npilha][0] = upage; pilha[npilha][1] = rsize; pilha[npilha][2] = rcount; pilha[npilha][3] = rid; npilha++; } break;
			case 11: if (npilha > 0) { npilha--; upage = pilha[npilha][0]; rsize = pilha[npilha][1]; rcount = pilha[npilha][2]; rid = pilha[npilha][3]; } break;
			}
		} else if (tipo == 2) {                  /* local */
			uint32_t u = sz == 4 ? val : (upage << 16) | val;
			if (tag == 0 && nus < 64) us[nus++] = u;
			else if (tag == 1) umin = u;
			else if (tag == 2) { umax = u; faixa = 1; }
		} else if (tipo == 0) {                  /* main */
			if (tag == 8) {                      /* Input */
				int cnst = val & 1, var = val & 2, rel = val & 4;
				if (!cnst && var && rid < 256) {
					for (uint32_t k = 0; k < rcount && k < 256; k++) {
						uint32_t u = 0;
						if (faixa) { u = umin + k; if (u > umax) u = umax; }
						else if (nus) u = us[k < (uint32_t)nus ? k : (uint32_t)nus - 1];
						int off = bits[rid] + (int)(k * rsize);
						if (rel && u == 0x10030 && xb < 0) { xb = off; xs = rsize; xr = rid; }
						if (rel && u == 0x10031 && yb < 0 && (int)rid == xr) { yb = off; ys = rsize; }
					}
				}
				if (rid < 256) bits[rid] += rsize * rcount;
			}
			nus = 0; faixa = 0;
		}
	}
	if (xb < 0 || yb < 0) { snprintf(fm->motivo, sizeof fm->motivo, "sem eixos X/Y relativos"); return; }
	if (xs != ys || (xs != 8 && xs != 16) || xb % 8 || yb % 8) {
		snprintf(fm->motivo, sizeof fm->motivo, "eixos de %d bits fora do alinhamento de byte (sem suporte)", xs);
		return;
	}
	int extra = usa_id ? 1 : 0;
	fm->ok = 1;
	fm->rid = usa_id ? xr : 0;
	fm->x_byte = xb / 8 + extra;
	fm->y_byte = yb / 8 + extra;
	fm->eixo_bytes = xs / 8;
	int maior = fm->x_byte > fm->y_byte ? fm->x_byte : fm->y_byte;
	fm->tam_min = maior + fm->eixo_bytes;
}

static int le_formato(const char *nome, struct formato *fm)
{
	char p[512];
	uint8_t b[4096];
	snprintf(p, sizeof p, "/sys/bus/hid/devices/%s/report_descriptor", nome);
	FILE *f = fopen(p, "rb");
	if (!f) { memset(fm, 0, sizeof *fm); snprintf(fm->motivo, sizeof fm->motivo, "sem descritor"); return -1; }
	size_t n = fread(b, 1, sizeof b, f);
	fclose(f);
	analisar_rdesc(b, n, fm);
	return 0;
}

/* "0003:373B:11FE.0007" casa com "373b:11fe" ou "373b:*" */
static int casa(const struct conf *c, const char *nome, int *hid_id)
{
	unsigned bus, vid, pid, id;
	if (sscanf(nome, "%x:%x:%x.%x", &bus, &vid, &pid, &id) != 4) return 0;
	for (int i = 0; i < c->ndisp; i++) {
		if (!strcmp(c->disp[i], "*")) { *hid_id = (int)id; return 1; }
		unsigned cv, cp;
		char resto[8] = "";
		if (sscanf(c->disp[i], "%x:%7s", &cv, resto) != 2 || cv != vid) continue;
		if (!strcmp(resto, "*") || (sscanf(resto, "%x", &cp) == 1 && cp == pid)) { *hid_id = (int)id; return 1; }
	}
	return 0;
}

/* ------------------------------------------------------------- anexos */

struct anexo {
	char nome[64];
	int hid_id;
	struct bpf_object *obj;
	struct bpf_link *link;
	struct hidaccel_comp *comp;
	int visto;
};

static struct anexo anexos[32];
static int nanexos;
static volatile sig_atomic_t sair;
static const char *bpf_obj = HA_BPF_OBJ;

static void log_msg(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

static int log_libbpf(enum libbpf_print_level nivel, const char *fmt, va_list ap)
{
	if (nivel == LIBBPF_DEBUG) return 0;
	return vfprintf(stderr, fmt, ap);
}

static void aplicar_conf(struct hidaccel_comp *comp, const struct conf *c, const __u32 *tab)
{
	comp->tau_ns = (__u64)(c->suav_ms * 1e6);
	memcpy(comp->tabela, tab, sizeof comp->tabela);
}

static int anexar(const char *nome, int hid_id, const struct formato *fm, const struct conf *c, const __u32 *tab)
{
	if (nanexos >= 32) return -1;
	struct bpf_object *obj = bpf_object__open_file(bpf_obj, NULL);
	if (!obj) { log_msg("%s: não abriu %s: %s", nome, bpf_obj, strerror(errno)); return -1; }
	struct bpf_map *ops = bpf_object__find_map_by_name(obj, "hidaccel_ops");
	size_t sz;
	int *pid = ops ? bpf_map__initial_value(ops, &sz) : NULL;
	if (!pid) { log_msg("%s: objeto BPF sem hidaccel_ops", nome); bpf_object__close(obj); return -1; }
	*pid = hid_id;
	int err = bpf_object__load(obj);
	if (err) { log_msg("%s: FALHA ao carregar no kernel: %s", nome, strerror(-err)); bpf_object__close(obj); return -1; }
	struct bpf_map *bss = bpf_object__find_map_by_name(obj, ".bss");
	struct hidaccel_comp *comp = bss ? bpf_map__initial_value(bss, &sz) : NULL;
	if (!comp || sz < sizeof *comp) { log_msg("%s: .bss inesperado", nome); bpf_object__close(obj); return -1; }
	comp->rid = fm->rid;
	comp->x_byte = fm->x_byte;
	comp->y_byte = fm->y_byte;
	comp->eixo_bytes = fm->eixo_bytes;
	comp->tam_min = fm->tam_min;
	aplicar_conf(comp, c, tab);
	comp->ativo = 1;
	struct bpf_link *link = bpf_map__attach_struct_ops(ops);
	if (!link) { log_msg("%s: FALHA ao anexar: %s", nome, strerror(errno)); bpf_object__close(obj); return -1; }
	struct anexo *a = &anexos[nanexos++];
	snprintf(a->nome, sizeof a->nome, "%.63s", nome);
	a->hid_id = hid_id;
	a->obj = obj;
	a->link = link;
	a->comp = comp;
	a->visto = 1;
	log_msg("anexado: %s (report ID %d, X no byte %d, Y no byte %d, %d bits)",
		nome, fm->rid, fm->x_byte, fm->y_byte, fm->eixo_bytes * 8);
	return 0;
}

static void desanexar(int i)
{
	struct anexo *a = &anexos[i];
	bpf_link__destroy(a->link);
	bpf_object__close(a->obj);
	log_msg("desanexado: %s", a->nome);
	anexos[i] = anexos[--nanexos];
}

struct mouse {
	char nome[64];
	char hid_name[128];
	unsigned vid, pid;
	int hid_id;
	struct formato fm;
	int visto;
};
static struct mouse mouses[64];
static int nmouses;
static char estado_conf[300] = "ok";

static void ler_hid_name(const char *nome, char *out, size_t n)
{
	char p[512], l[256];
	snprintf(p, sizeof p, "/sys/bus/hid/devices/%s/uevent", nome);
	out[0] = 0;
	FILE *f = fopen(p, "r");
	if (!f) return;
	while (fgets(l, sizeof l, f))
		if (!strncmp(l, "HID_NAME=", 9)) snprintf(out, n, "%s", aparar(l + 9));
	fclose(f);
}

static void gravar_estado(const struct conf *c)
{
	static char ultimo[16384];
	char buf[16384];
	size_t u = 0;
	u += snprintf(buf + u, sizeof buf - u, "versao %s\nconfig %s\nligado %d\n", HA_VERSAO, estado_conf, c->ligado);
	for (int i = 0; i < nmouses && u < sizeof buf - 300; i++) {
		int anex = 0;
		for (int j = 0; j < nanexos; j++) if (!strcmp(anexos[j].nome, mouses[i].nome)) anex = 1;
		u += snprintf(buf + u, sizeof buf - u, "mouse %s %04x:%04x %d %s\n", mouses[i].nome,
			      mouses[i].vid, mouses[i].pid, anex, mouses[i].hid_name[0] ? mouses[i].hid_name : "?");
	}
	if (!strcmp(buf, ultimo) && access(ESTADO_ARQ, F_OK) == 0) return;
	snprintf(ultimo, sizeof ultimo, "%s", buf);
	mkdir(ESTADO_DIR, 0755);
	FILE *f = fopen(ESTADO_ARQ ".tmp", "w");
	if (!f) return;
	fputs(buf, f);
	fclose(f);
	rename(ESTADO_ARQ ".tmp", ESTADO_ARQ);
}

static void varrer(const struct conf *c, const __u32 *tab)
{
	for (int i = 0; i < nmouses; i++) mouses[i].visto = 0;
	DIR *d = opendir("/sys/bus/hid/devices");
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		unsigned bus, vid, pid, id;
		if (sscanf(e->d_name, "%x:%x:%x.%x", &bus, &vid, &pid, &id) != 4) continue;
		int k = -1;
		for (int i = 0; i < nmouses; i++) if (!strcmp(mouses[i].nome, e->d_name)) k = i;
		if (k < 0) {
			struct formato fm;
			le_formato(e->d_name, &fm);
			if (!fm.ok || nmouses >= 64) continue;
			k = nmouses++;
			memset(&mouses[k], 0, sizeof mouses[k]);
			snprintf(mouses[k].nome, sizeof mouses[k].nome, "%.63s", e->d_name);
			ler_hid_name(e->d_name, mouses[k].hid_name, sizeof mouses[k].hid_name);
			mouses[k].vid = vid;
			mouses[k].pid = pid;
			mouses[k].hid_id = (int)id;
			mouses[k].fm = fm;
			log_msg("mouse encontrado: %s %s (report ID %d, X byte %d, Y byte %d, %d bits)", e->d_name,
				mouses[k].hid_name, fm.rid, fm.x_byte, fm.y_byte, fm.eixo_bytes * 8);
		}
		mouses[k].visto = 1;
	}
	closedir(d);
	/* mouses que sumiram */
	for (int i = nmouses - 1; i >= 0; i--)
		if (!mouses[i].visto) {
			for (int j = nanexos - 1; j >= 0; j--) if (!strcmp(anexos[j].nome, mouses[i].nome)) desanexar(j);
			log_msg("mouse removido: %s", mouses[i].nome);
			mouses[i] = mouses[--nmouses];
		}
	/* anexa ou solta conforme a config */
	int ativo = c->ligado && c->modo != M_DESLIGADO;
	for (int i = 0; i < nmouses; i++) {
		int id, quer = ativo && casa(c, mouses[i].nome, &id);
		int j = -1;
		for (int t = 0; t < nanexos; t++) if (!strcmp(anexos[t].nome, mouses[i].nome)) j = t;
		if (quer && j < 0) {
			static char falhou[64][64];
			static int nfalhou;
			int f = 0;
			for (int t = 0; t < nfalhou; t++) if (!strcmp(falhou[t], mouses[i].nome)) f = 1;
			if (!f && anexar(mouses[i].nome, mouses[i].hid_id, &mouses[i].fm, c, tab) < 0 && nfalhou < 64)
				snprintf(falhou[nfalhou++], 64, "%.63s", mouses[i].nome);
		} else if (!quer && j >= 0) {
			desanexar(j);
		}
	}
	gravar_estado(c);
}

static void resumo_conf(const struct conf *c)
{
	log_msg("%s; curva: modo %s, estilo %s, sensibilidade %.3f, aceleracao %.4f, expoente %.2f, offset %.2f, cap %.2f, suavizacao %.1f ms",
		c->ligado ? "ligado" : "DESLIGADO", nomes_modo[c->modo], c->ganho ? "ganho" : "legado", c->sens, c->acel, c->expo, c->offset, c->cap, c->suav_ms);
}

static void ao_sinal(int s) { (void)s; sair = 1; }

static int cmd_daemon(const char *arq)
{
	struct conf c;
	char erro[256];
	static __u32 tab[HA_N_TAB];
	int r = conf_ler(arq, &c, erro, sizeof erro);
	if (r < 0) { log_msg("config com erro, aceleração desligada: %s", erro); conf_padrao(&c); c.ligado = 0; snprintf(estado_conf, sizeof estado_conf, "erro %s", erro); }
	else if (r > 0) { log_msg("%s: aceleração desligada até a config existir", erro); snprintf(estado_conf, sizeof estado_conf, "ausente"); }
	libbpf_set_print(log_libbpf);
	signal(SIGINT, ao_sinal);
	signal(SIGTERM, ao_sinal);
	FILE *lk = fopen("/sys/kernel/security/lockdown", "r");
	char s[128] = "?";
	if (lk) { if (!fgets(s, sizeof s, lk)) strcpy(s, "?"); fclose(lk); }
	log_msg("hidaccel %s iniciado (lockdown: %s)", HA_VERSAO, aparar(s));
	montar_tabela(&c, tab);
	resumo_conf(&c);

	struct stat st;
	time_t mt = stat(arq, &st) == 0 ? st.st_mtime : 0;
	long mtn = stat(arq, &st) == 0 ? st.st_mtim.tv_nsec : 0;
	ino_t ino = stat(arq, &st) == 0 ? st.st_ino : 0;
	int tique = 0;
	while (!sair) {
		if (tique % 4 == 0) varrer(&c, tab);
		tique++;
		struct timespec z = { 0, 250000000 };
		nanosleep(&z, NULL);
		int existe = stat(arq, &st) == 0;
		if (existe ? (st.st_mtime != mt || st.st_mtim.tv_nsec != mtn || st.st_ino != ino) : mt != 0) {
			mt = existe ? st.st_mtime : 0;
			mtn = existe ? st.st_mtim.tv_nsec : 0;
			ino = existe ? st.st_ino : 0;
			struct conf nova;
			int rr = conf_ler(arq, &nova, erro, sizeof erro);
			if (rr < 0) {
				log_msg("config com erro, mantendo a anterior: %s", erro);
				snprintf(estado_conf, sizeof estado_conf, "erro %s", erro);
				gravar_estado(&c);
				continue;
			}
			snprintf(estado_conf, sizeof estado_conf, rr > 0 ? "ausente" : "ok");
			c = nova;
			montar_tabela(&c, tab);
			for (int i = 0; i < nanexos; i++) aplicar_conf(anexos[i].comp, &c, tab);
			log_msg("config recarregada");
			resumo_conf(&c);
			tique = 0;   /* nova lista de dispositivos: varre já */
		}
	}
	while (nanexos) desanexar(nanexos - 1);
	unlink(ESTADO_ARQ);
	log_msg("hidaccel encerrado: mouses de volta ao normal");
	return 0;
}

/* -------------------------------------------------------- curva/mouses */

static int cmd_curva(const char *arq)
{
	struct conf c;
	char erro[256];
	if (conf_ler(arq, &c, erro, sizeof erro) < 0) { fprintf(stderr, "config: %s\n", erro); return 1; }
	resumo_conf(&c);
	puts("\n velocidade (contagens/ms)   multiplicador");
	double vs[] = { 0, 1, 2, 5, 10, 15, 20, 30, 40, 60, 80, 100, 150, 200, 255 };
	for (unsigned i = 0; i < sizeof vs / sizeof vs[0]; i++)
		printf(" %8.0f                   %6.3f×\n", vs[i], multiplicador(&c, vs[i]));

	enum { L = 64, A = 14 };
	double vmax = 100, mmax = 0;
	for (int x = 0; x < L; x++) { double m = multiplicador(&c, vmax * x / (L - 1)); if (m > mmax) mmax = m; }
	mmax = ceil(mmax * 1.1 * 4) / 4;
	if (mmax < 1) mmax = 1;
	char g[A][L + 1];
	for (int y = 0; y < A; y++) { memset(g[y], ' ', L); g[y][L] = 0; }
	for (int x = 0; x < L; x++) {
		double m = multiplicador(&c, vmax * x / (L - 1));
		int y = (int)lround(m / mmax * (A - 1));
		if (y > A - 1) y = A - 1;
		if (y < 0) y = 0;
		g[A - 1 - y][x] = '*';
	}
	printf("\n multiplicador × velocidade (0 a %.0f contagens/ms)\n", vmax);
	for (int y = 0; y < A; y++) printf(" %5.2f |%s\n", mmax * (A - 1 - y) / (A - 1), g[y]);
	printf("       +"); for (int x = 0; x < L; x++) putchar('-'); puts("");
	puts("\n Dica: contagens/ms = DPI × velocidade(m/s) / 25,4. A 1600 DPI, 10 c/ms ≈ 0,16 m/s.");
	return 0;
}

static int cmd_mouses(const char *arq)
{
	struct conf c;
	char erro[256];
	if (conf_ler(arq, &c, erro, sizeof erro) < 0) { fprintf(stderr, "config: %s\n", erro); return 1; }
	DIR *d = opendir("/sys/bus/hid/devices");
	if (!d) return 1;
	struct dirent *e;
	int n = 0;
	while ((e = readdir(d))) {
		int id;
		if (e->d_name[0] == '.') continue;
		int ok = casa(&c, e->d_name, &id);
		struct formato fm;
		le_formato(e->d_name, &fm);
		if (!ok && !fm.ok) continue;
		char nome[256] = "", p[512];
		snprintf(p, sizeof p, "/sys/bus/hid/devices/%s/uevent", e->d_name);
		FILE *f = fopen(p, "r");
		if (f) { char l[256]; while (fgets(l, sizeof l, f)) if (!strncmp(l, "HID_NAME=", 9)) snprintf(nome, sizeof nome, "%s", aparar(l + 9)); fclose(f); }
		printf("%s %-20s %s\n   ", ok ? "[usa]" : "[   ]", e->d_name, nome);
		if (fm.ok) printf("mouse: report ID %d, X byte %d, Y byte %d, %d bits\n", fm.rid, fm.x_byte, fm.y_byte, fm.eixo_bytes * 8);
		else printf("%s\n", fm.motivo);
		n++;
	}
	closedir(d);
	if (!n) puts("nenhum dispositivo encontrado");
	puts("\n[usa] = casa com 'dispositivos' da config");
	return 0;
}

int main(int argc, char **argv)
{
	const char *arq = CONF_PADRAO;
	const char *cmd = argc > 1 ? argv[1] : "";
	for (int i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "-c") && i + 1 < argc) arq = argv[++i];
		else if (!strcmp(argv[i], "--bpf") && i + 1 < argc) bpf_obj = argv[++i];
	}
	if (!strcmp(cmd, "daemon")) return cmd_daemon(arq);
	if (!strcmp(cmd, "curva")) return cmd_curva(arq);
	if (!strcmp(cmd, "mouses")) return cmd_mouses(arq);
	if (!strcmp(cmd, "--versao") || !strcmp(cmd, "--version")) { puts(HA_VERSAO); return 0; }
	fprintf(stderr,
		"uso: hidaccel <comando> [-c config] [--bpf objeto]\n"
		"  daemon   aplica a curva nos mouses (precisa de root)\n"
		"  curva    mostra a curva da config\n"
		"  mouses   lista os mouses e o formato detectado\n"
		"config padrão: %s\n", CONF_PADRAO);
	return 2;
}
