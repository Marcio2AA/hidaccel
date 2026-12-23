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
#define HIST_ARQ ESTADO_DIR "/historico"
#define HIST_N 600   /* janelas de 100 ms com movimento guardadas */
#ifndef HA_VERSAO
#define HA_VERSAO "1.2.0"
#endif

/* ------------------------------------------------------------ config */

enum modo { M_DESLIGADO, M_LINEAR, M_CLASSIC, M_NATURAL, M_POWER, M_PONTOS };
static const char *nomes_modo[] = { "desligado", "linear", "classic", "natural", "power", "pontos" };
#define N_MODOS 6
#define MAX_PONTOS 64

/* curva por pontos de controle (estilo Custom Curve): spline cúbica monotônica */
struct pontos {
	int n;
	double x[MAX_PONTOS], y[MAX_PONTOS], t[MAX_PONTOS]; /* t = tangente em cada ponto */
};

struct conf {
	char disp[16][16];
	int ndisp;
	int ligado;
	enum modo modo;
	int ganho;         /* 1 = estilo "gain" do RawAccel, 0 = legado */
	double sens, acel, expo, offset, cap, suav_ms;
	struct pontos ph, pv; /* curva horizontal e vertical (pv.n == 0: usa a horizontal) */
	int cauda;            /* depois do último ponto: 0 = limite (reta), 1 = segue a inclinação, 2 = inclinação fixa */
	double cauda_incl;    /* inclinação fixa (multiplicador por unidade de velocidade) */
	int pol_s;            /* curva em polegadas/s em vez de contagens/ms */
	double dpi;
	int indep;            /* métrica independente (|x| e |y| separados) */
	double razao_v;       /* sensibilidade vertical relativa */
	int inv_x, inv_y;
	double rotacao, snap; /* graus */
	int snap_suave;       /* snapping soft (comprime) em vez de cortar */
	double suav_saida_ms; /* suavização do multiplicador aplicado */
	int meia_vida;        /* os tempos de suavização são meia-vida */
	double polling_hz;    /* 0 = medir o intervalo real */
	double bias;          /* 0 = componente, 1 = bias */
	double dim[4], dim_diag; /* Dimension: direita, cima, esquerda, baixo; extra nas diagonais */
	int dim_vel;          /* Dimension age na velocidade */
	double mao_escala, mao_limite;
	int mao_modo, mao_vel, mao_suav; /* modo 0 ambos/1 acelerando/2 freando; suav 0 baixa/1 normal/2 alta */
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
	c->dpi = 800;
	c->razao_v = 1.0;
	for (int i = 0; i < 4; i++) c->dim[i] = 1.0;
	c->dim_diag = 1.0;
	c->mao_limite = 2.0;
	c->mao_suav = 1;
}

/* tangentes de Fritsch–Carlson: a spline passa pelos pontos sem passar do ponto */
static void pontos_preparar(struct pontos *p)
{
	int n = p->n;
	double d[MAX_PONTOS];
	if (n < 2) { if (n == 1) p->t[0] = 0; return; }
	for (int i = 0; i < n - 1; i++) d[i] = (p->y[i + 1] - p->y[i]) / (p->x[i + 1] - p->x[i]);
	p->t[0] = d[0];
	p->t[n - 1] = d[n - 2];
	for (int i = 1; i < n - 1; i++)
		p->t[i] = (d[i - 1] * d[i] <= 0) ? 0 : (d[i - 1] + d[i]) / 2;
	for (int i = 0; i < n - 1; i++) {
		if (d[i] == 0) { p->t[i] = p->t[i + 1] = 0; continue; }
		double a = p->t[i] / d[i], b = p->t[i + 1] / d[i], h = a * a + b * b;
		if (h > 9) { double k = 3 / sqrt(h); p->t[i] = k * a * d[i]; p->t[i + 1] = k * b * d[i]; }
	}
}

static double pontos_avaliar(const struct pontos *p, int cauda, double incl, double u)
{
	int n = p->n;
	if (n <= 0) return 1.0;
	if (u <= p->x[0]) return p->y[0];
	if (u >= p->x[n - 1]) {
		if (cauda == 0) return p->y[n - 1];
		double r = p->y[n - 1] + (cauda == 1 ? p->t[n - 1] : incl) * (u - p->x[n - 1]);
		return r > 0 ? r : 0;
	}
	int a = 0, b = n - 1;
	while (b - a > 1) { int m = (a + b) / 2; if (p->x[m] <= u) a = m; else b = m; }
	double h = p->x[b] - p->x[a], s = (u - p->x[a]) / h, s2 = s * s, s3 = s2 * s;
	double r = (2 * s3 - 3 * s2 + 1) * p->y[a] + (s3 - 2 * s2 + s) * h * p->t[a]
		 + (-2 * s3 + 3 * s2) * p->y[b] + (s3 - s2) * h * p->t[b];
	return r > 0 ? r : 0;
}

static int cmp_dbl2(const void *a, const void *b)
{
	const double *x = a, *y = b;
	return (x[0] > y[0]) - (x[0] < y[0]);
}

/* "0:1 10:1.2 30:1.5" → pontos ordenados */
static int pontos_ler(char *v, struct pontos *p, char *erro, size_t nerro)
{
	double par[MAX_PONTOS][2];
	int n = 0;
	for (char *t = strtok(v, " ,;"); t; t = strtok(NULL, " ,;")) {
		char *dp = strchr(t, ':'), *f1, *f2;
		if (!dp) { snprintf(erro, nerro, "ponto '%s' sem ':' (use velocidade:multiplicador)", t); return -1; }
		*dp = 0;
		double x = strtod(t, &f1), y = strtod(dp + 1, &f2);
		if (f1 == t || *f1 || f2 == dp + 1 || *f2) { snprintf(erro, nerro, "ponto inválido '%s:%s'", t, dp + 1); return -1; }
		if (x < 0 || y < 0 || y > 100) { snprintf(erro, nerro, "ponto %g:%g fora do limite (x ≥ 0, 0 ≤ y ≤ 100)", x, y); return -1; }
		if (n >= MAX_PONTOS) { snprintf(erro, nerro, "no máximo %d pontos", MAX_PONTOS); return -1; }
		par[n][0] = x; par[n][1] = y; n++;
	}
	if (!n) { snprintf(erro, nerro, "lista de pontos vazia"); return -1; }
	qsort(par, n, sizeof par[0], cmp_dbl2);
	for (int i = 1; i < n; i++)
		if (par[i][0] - par[i - 1][0] < 1e-6) { snprintf(erro, nerro, "dois pontos com a mesma velocidade (%g)", par[i][0]); return -1; }
	p->n = n;
	for (int i = 0; i < n; i++) { p->x[i] = par[i][0]; p->y[i] = par[i][1]; }
	pontos_preparar(p);
	return 0;
}

static int ler_bool(const char *v, int *out)
{
	if (!strcasecmp(v, "sim") || !strcmp(v, "1") || !strcasecmp(v, "true")) *out = 1;
	else if (!strcasecmp(v, "nao") || !strcasecmp(v, "não") || !strcmp(v, "0") || !strcasecmp(v, "false")) *out = 0;
	else return -1;
	return 0;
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
			for (int i = 0; i < N_MODOS; i++)
				if (!strcasecmp(v, nomes_modo[i])) { c->modo = i; ok = 1; }
			if (!ok) { snprintf(erro, nerro, "linha %d: modo '%s' desconhecido", n, v); fclose(f); return -1; }
		} else if (!strcmp(k, "ligado") || !strcmp(k, "inverter_x") || !strcmp(k, "inverter_y")) {
			int *alvo = !strcmp(k, "ligado") ? &c->ligado : !strcmp(k, "inverter_x") ? &c->inv_x : &c->inv_y;
			if (ler_bool(v, alvo)) { snprintf(erro, nerro, "linha %d: %s deve ser sim ou nao", n, k); fclose(f); return -1; }
		} else if (!strcmp(k, "pontos") || !strcmp(k, "pontos_v")) {
			char e2[200];
			struct pontos *alvo = !strcmp(k, "pontos") ? &c->ph : &c->pv;
			if (!strcmp(k, "pontos_v") && (!*v || !strcasecmp(v, "igual"))) alvo->n = 0;
			else if (pontos_ler(v, alvo, e2, sizeof e2)) { snprintf(erro, nerro, "linha %d: %s", n, e2); fclose(f); return -1; }
		} else if (!strcmp(k, "cauda")) {
			if (!strcasecmp(v, "limite")) c->cauda = 0;
			else if (!strcasecmp(v, "alinhar")) c->cauda = 1;
			else if (num) { c->cauda = 2; c->cauda_incl = d; }
			else { snprintf(erro, nerro, "linha %d: cauda deve ser limite, alinhar ou um número (inclinação)", n); fclose(f); return -1; }
		} else if (!strcmp(k, "snapping_modo")) {
			if (!strcasecmp(v, "corte")) c->snap_suave = 0;
			else if (!strcasecmp(v, "suave")) c->snap_suave = 1;
			else { snprintf(erro, nerro, "linha %d: snapping_modo deve ser corte ou suave", n); fclose(f); return -1; }
		} else if (!strcmp(k, "suavizacao_modo")) {
			if (!strcasecmp(v, "tempo")) c->meia_vida = 0;
			else if (!strcasecmp(v, "meia_vida") || !strcasecmp(v, "meia-vida")) c->meia_vida = 1;
			else { snprintf(erro, nerro, "linha %d: suavizacao_modo deve ser tempo ou meia_vida", n); fclose(f); return -1; }
		} else if (!strcmp(k, "dim_alvo") || !strcmp(k, "mao_alvo")) {
			int *alvo = k[0] == 'd' ? &c->dim_vel : &c->mao_vel;
			if (!strcasecmp(v, "velocidade")) *alvo = 1;
			else if (!strcasecmp(v, "sensibilidade")) *alvo = 0;
			else { snprintf(erro, nerro, "linha %d: %s deve ser velocidade ou sensibilidade", n, k); fclose(f); return -1; }
		} else if (!strcmp(k, "mao_sobre")) {
			if (!strcasecmp(v, "ambos")) c->mao_modo = 0;
			else if (!strcasecmp(v, "aceleracao")) c->mao_modo = 1;
			else if (!strcasecmp(v, "desaceleracao")) c->mao_modo = 2;
			else { snprintf(erro, nerro, "linha %d: mao_sobre deve ser ambos, aceleracao ou desaceleracao", n); fclose(f); return -1; }
		} else if (!strcmp(k, "mao_suavizacao")) {
			if (!strcasecmp(v, "baixa")) c->mao_suav = 0;
			else if (!strcasecmp(v, "normal")) c->mao_suav = 1;
			else if (!strcasecmp(v, "alta")) c->mao_suav = 2;
			else { snprintf(erro, nerro, "linha %d: mao_suavizacao deve ser baixa, normal ou alta", n); fclose(f); return -1; }
		} else if (!strcmp(k, "unidade")) {
			if (!strcasecmp(v, "cms") || !strcasecmp(v, "c/ms")) c->pol_s = 0;
			else if (!strcasecmp(v, "pols") || !strcasecmp(v, "pol/s") || !strcasecmp(v, "in/s")) c->pol_s = 1;
			else { snprintf(erro, nerro, "linha %d: unidade deve ser cms ou pols", n); fclose(f); return -1; }
		} else if (!strcmp(k, "metrica")) {
			if (!strcasecmp(v, "euclidiana")) c->indep = 0;
			else if (!strcasecmp(v, "independente")) c->indep = 1;
			else { snprintf(erro, nerro, "linha %d: metrica deve ser euclidiana ou independente", n); fclose(f); return -1; }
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
		else if (!strcmp(k, "dpi")) c->dpi = d;
		else if (!strcmp(k, "sensibilidade_v")) c->razao_v = d;
		else if (!strcmp(k, "rotacao")) c->rotacao = d;
		else if (!strcmp(k, "snapping")) c->snap = d;
		else if (!strcmp(k, "suavizacao_saida_ms")) c->suav_saida_ms = d;
		else if (!strcmp(k, "polling_hz")) c->polling_hz = d;
		else if (!strcmp(k, "bias")) c->bias = d;
		else if (!strcmp(k, "dim_direita")) c->dim[0] = d;
		else if (!strcmp(k, "dim_cima")) c->dim[1] = d;
		else if (!strcmp(k, "dim_esquerda")) c->dim[2] = d;
		else if (!strcmp(k, "dim_baixo")) c->dim[3] = d;
		else if (!strcmp(k, "dim_diagonal")) c->dim_diag = d;
		else if (!strcmp(k, "mao_escala")) c->mao_escala = d;
		else if (!strcmp(k, "mao_limite")) c->mao_limite = d;
		else { snprintf(erro, nerro, "linha %d: opção '%s' desconhecida", n, k); fclose(f); return -1; }
	}
	fclose(f);
	if (c->sens <= 0 || c->sens > 20) { snprintf(erro, nerro, "sensibilidade fora de 0..20"); return -1; }
	if (c->acel < 0 || c->offset < 0 || c->cap < 0 || c->suav_ms < 0 || c->suav_ms > 20) {
		snprintf(erro, nerro, "aceleracao, offset, cap e suavizacao_ms (até 20) não podem ser negativos"); return -1;
	}
	if (c->dpi < 50 || c->dpi > 64000) { snprintf(erro, nerro, "dpi fora de 50..64000"); return -1; }
	if (c->razao_v <= 0 || c->razao_v > 20) { snprintf(erro, nerro, "sensibilidade_v fora de 0..20"); return -1; }
	if (c->rotacao < -180 || c->rotacao > 180) { snprintf(erro, nerro, "rotacao fora de -180..180 graus"); return -1; }
	if (c->snap < 0 || c->snap > 44) { snprintf(erro, nerro, "snapping fora de 0..44 graus"); return -1; }
	if (c->suav_saida_ms < 0 || c->suav_saida_ms > 50) { snprintf(erro, nerro, "suavizacao_saida_ms fora de 0..50"); return -1; }
	if (c->polling_hz != 0 && (c->polling_hz < 50 || c->polling_hz > 16000)) { snprintf(erro, nerro, "polling_hz deve ser 0 (medir) ou 50..16000"); return -1; }
	if (c->bias < 0 || c->bias > 1) { snprintf(erro, nerro, "bias fora de 0..1"); return -1; }
	for (int i = 0; i < 4; i++)
		if (c->dim[i] <= 0 || c->dim[i] > 10) { snprintf(erro, nerro, "dim_direita/cima/esquerda/baixo fora de 0..10"); return -1; }
	if (c->dim_diag <= 0 || c->dim_diag > 10) { snprintf(erro, nerro, "dim_diagonal fora de 0..10"); return -1; }
	if (fabs(c->mao_escala) > 100) { snprintf(erro, nerro, "mao_escala fora de -100..100"); return -1; }
	if (c->mao_limite < 1 || c->mao_limite > 20) { snprintf(erro, nerro, "mao_limite fora de 1..20"); return -1; }
	if (c->modo == M_PONTOS && c->ph.n == 0) {
		/* sem lista: começa reta em 1× */
		c->ph.n = 2; c->ph.x[0] = 0; c->ph.y[0] = 1; c->ph.x[1] = 10; c->ph.y[1] = 1;
		pontos_preparar(&c->ph);
	}
	return 0;
}

/* ------------------------------------------------------------ curvas */

/* f(v): ganho (estilo ganho) ou multiplicador (legado), sem a sensibilidade.
 * v em contagens/ms. */
static double curva_f(const struct conf *c, double v, int vert)
{
	if (c->pol_s) v = v * 1000.0 / c->dpi;   /* contagens/ms → pol/s */
	if (c->modo == M_PONTOS)
		return pontos_avaliar(vert && c->pv.n ? &c->pv : &c->ph, c->cauda, c->cauda_incl, v);
	double x = v - c->offset;
	if (x < 0) x = 0;
	double f = 1.0;
	switch (c->modo) {
	case M_DESLIGADO: case M_PONTOS: return 1.0;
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
static double multiplicador(const struct conf *c, double v, int vert)
{
	double m;
	if (!c->ganho || c->modo == M_DESLIGADO || v <= 0) {
		m = curva_f(c, v, vert);
	} else {
		/* estilo ganho: velocidade de saída = integral do ganho; mult = saída / v */
		int passos = (int)(v / 0.01) + 1;
		double h = v / passos, s = 0;
		for (int k = 0; k < passos; k++)
			s += (curva_f(c, k * h, vert) + curva_f(c, (k + 1) * h, vert)) * 0.5 * h;
		m = s / v;
	}
	return m * c->sens * (vert ? c->razao_v : 1.0);
}

static void montar_tabela(const struct conf *c, __u32 *t, int vert)
{
	for (int i = 0; i < HA_N_TAB; i++) {
		double m = multiplicador(c, i * (double)HA_PASSO / HA_UM, vert);
		if (m < 0) m = 0;
		if (m > (double)HA_M_MAX / HA_UM) m = (double)HA_M_MAX / HA_UM;
		t[i] = (__u32)lround(m * HA_UM);
	}
}

struct tabelas { __u32 x[HA_N_TAB], y[HA_N_TAB]; };

static void montar_tabelas(const struct conf *c, struct tabelas *t)
{
	montar_tabela(c, t->x, 0);
	if (c->razao_v == 1.0 && !(c->modo == M_PONTOS && c->pv.n))
		memcpy(t->y, t->x, sizeof t->y);
	else
		montar_tabela(c, t->y, 1);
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

static int dim_ativa(const struct conf *c)
{
	return c->dim[0] != 1 || c->dim[1] != 1 || c->dim[2] != 1 || c->dim[3] != 1 || c->dim_diag != 1;
}

/* ganho do Dimension na direção th (graus; 0 = direita, 90 = cima) */
static double dim_ganho(const struct conf *c, double th)
{
	while (th < 0) th += 360;
	while (th >= 360) th -= 360;
	int q = (int)(th / 90);
	if (q > 3) q = 3;
	double a = (th - 90 * q) * M_PI / 180;
	double ga = c->dim[q], gb = c->dim[(q + 1) % 4];
	double s = sin(a), s2 = sin(2 * a);
	return (ga + (gb - ga) * s * s) * (1 + (c->dim_diag - 1) * s2 * s2);
}

static __u32 q16(double v)
{
	if (v < 0) v = 0;
	if (v > 60000) v = 60000;
	return (__u32)lround(v * HA_UM);
}

static void aplicar_conf(struct hidaccel_comp *comp, const struct conf *c, const struct tabelas *tab)
{
	double k_mv = c->meia_vida ? 1.0 / M_LN2 : 1.0;   /* meia-vida → constante de tempo */
	comp->tau_ns = (__u64)(c->suav_ms * k_mv * 1e6);
	comp->tau_saida_ns = (__u64)(c->suav_saida_ms * k_mv * 1e6);
	comp->dt_fixo_ns = c->polling_hz > 0 ? (__u64)(1e9 / c->polling_hz) : 0;
	comp->bias_q16 = q16(c->bias);
	double esc = c->mao_escala * (c->pol_s ? 1000.0 / c->dpi : 1.0);
	comp->mao_escala = (__s32)lround(esc * HA_UM);
	comp->mao_min = q16(1.0 / c->mao_limite);
	comp->mao_max = q16(c->mao_limite);
	comp->mao_modo = c->mao_modo;
	comp->tau_mao_ns = (__u64)((c->mao_suav == 0 ? 2.0 : c->mao_suav == 1 ? 5.0 : 12.0) * 1e6);
	double th = c->snap * M_PI / 180;
	for (int i = 0; i < HA_N_ANG; i++) {
		double t = i / 256.0, f = atan(t), f2 = f < th ? th * (f / th) * (f / th) : f;
		double t2 = tan(f2);
		comp->snap_t[i] = q16(t2);
		comp->snap_k[i] = q16(sqrt(1 + t * t) / sqrt(1 + t2 * t2));
	}
	for (int o = 0; o < 8; o++)
		for (int i = 0; i < HA_N_ANG; i++) {
			double t = i / 256.0;
			double X = (o & 1) ? t : 1, Y = (o & 1) ? 1 : t;
			if (o & 4) X = -X;
			if (o & 2) Y = -Y;
			comp->dim[o * HA_N_ANG + i] = q16(dim_ganho(c, atan2(-Y, X) * 180 / M_PI));
		}
	memcpy(comp->tabela, tab->x, sizeof comp->tabela);
	memcpy(comp->tabela_y, tab->y, sizeof comp->tabela_y);
	__u32 fl = 0;
	if (c->indep) fl |= HA_F_INDEP;
	if (c->inv_x) fl |= HA_F_INV_X;
	if (c->inv_y) fl |= HA_F_INV_Y;
	if (fabs(c->rotacao) > 1e-9) fl |= HA_F_ROT;
	if (c->snap > 1e-9) fl |= c->snap_suave ? HA_F_SNAP_SUAVE : HA_F_SNAP;
	if (dim_ativa(c)) fl |= HA_F_DIM | (c->dim_vel ? HA_F_DIM_V : 0);
	if (c->mao_escala != 0) fl |= HA_F_MAO | (c->mao_vel ? HA_F_MAO_V : 0);
	if (c->bias > 1e-9) fl |= HA_F_BIAS;
	double r = c->rotacao * M_PI / 180.0;
	comp->rot_cos = (__s32)lround(cos(r) * HA_UM);
	comp->rot_sin = (__s32)lround(sin(r) * HA_UM);
	comp->snap_tan = (__u32)lround(tan(c->snap * M_PI / 180.0) * HA_UM);
	comp->flags = fl;
}

static int anexar(const char *nome, int hid_id, const struct formato *fm, const struct conf *c, const struct tabelas *tab)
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

static void varrer(const struct conf *c, const struct tabelas *tab)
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

static void resumo_pontos(const char *nome, const struct pontos *p)
{
	char b[1200];
	size_t u = 0;
	for (int i = 0; i < p->n && u < sizeof b - 32; i++)
		u += snprintf(b + u, sizeof b - u, "%s%g:%g", i ? " " : "", p->x[i], p->y[i]);
	log_msg("  %s = %s", nome, p->n ? b : "(igual à horizontal)");
}

static void resumo_conf(const struct conf *c)
{
	log_msg("%s; curva: modo %s, estilo %s, sensibilidade %.3f, aceleracao %.4f, expoente %.2f, offset %.2f, cap %.2f, suavizacao %.1f ms",
		c->ligado ? "ligado" : "DESLIGADO", nomes_modo[c->modo], c->ganho ? "ganho" : "legado", c->sens, c->acel, c->expo, c->offset, c->cap, c->suav_ms);
	log_msg("  unidade %s (dpi %g), metrica %s, sensibilidade_v %.3f, inverter x/y %s/%s, rotacao %.1f°, snapping %.1f°",
		c->pol_s ? "pol/s" : "c/ms", c->dpi, c->indep ? "independente" : "euclidiana", c->razao_v,
		c->inv_x ? "sim" : "nao", c->inv_y ? "sim" : "nao", c->rotacao, c->snap);
	if (c->modo == M_PONTOS) {
		resumo_pontos("pontos", &c->ph);
		resumo_pontos("pontos_v", &c->pv);
		if (c->cauda == 2) log_msg("  cauda com inclinação %g", c->cauda_incl);
		else log_msg("  cauda %s", c->cauda ? "alinhar" : "limite");
	}
	log_msg("  suavizacao %s, saida %.1f ms, polling %s, snapping %s, bias %.2f",
		c->meia_vida ? "por meia-vida" : "por constante de tempo", c->suav_saida_ms,
		c->polling_hz > 0 ? "fixo" : "medido", c->snap_suave ? "suave" : "corte", c->bias);
	if (c->polling_hz > 0) log_msg("  polling_hz %g", c->polling_hz);
	if (dim_ativa(c))
		log_msg("  dimension: direita %.2f cima %.2f esquerda %.2f baixo %.2f diagonal %.2f (na %s)",
			c->dim[0], c->dim[1], c->dim[2], c->dim[3], c->dim_diag, c->dim_vel ? "velocidade" : "sensibilidade");
	if (c->mao_escala != 0)
		log_msg("  mao: escala %.3f limite %.2f sobre %s, na %s, suavizacao %s", c->mao_escala, c->mao_limite,
			c->mao_modo == 0 ? "ambos" : c->mao_modo == 1 ? "aceleracao" : "desaceleracao",
			c->mao_vel ? "velocidade" : "sensibilidade", c->mao_suav == 0 ? "baixa" : c->mao_suav == 1 ? "normal" : "alta");
}

/* ------------------------------------------------------------ histórico */

static struct {
	float v[HIST_N];       /* c/ms médio de cada janela de 100 ms com movimento */
	int ini, n;
	unsigned long total;
	unsigned long gravado;
	/* taxa do período desde a última gravação (interface com mais relatórios) */
	double dt_n, dt_soma, dt_soma2, dt_min, dt_max;
	double taxa, taxa_min, taxa_max, media_us, jitter_us; /* últimos valores com movimento */
} hist;

static double agora_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void hist_coletar(double janela_ms)
{
	double dist = 0;
	__u64 melhor_n = 0;
	struct hidaccel_comp *m = NULL;
	__u64 dn = 0, ds = 0, ds2 = 0, dmin = 0, dmax = 0;
	for (int i = 0; i < nanexos; i++) {
		struct hidaccel_comp *c = anexos[i].comp;
		__u64 d = c->h_dist_q11; c->h_dist_q11 = 0;
		__u64 n = c->h_n; c->h_n = 0;
		__u64 tn = c->h_dt_n, ts = c->h_dt_soma, ts2 = c->h_dt_soma2, tmin = c->h_dt_min, tmax = c->h_dt_max;
		c->h_dt_n = 0; c->h_dt_soma = 0; c->h_dt_soma2 = 0; c->h_dt_min = 0; c->h_dt_max = 0;
		dist += d / 2048.0;
		if (n > melhor_n) { melhor_n = n; m = c; dn = tn; ds = ts; ds2 = ts2; dmin = tmin; dmax = tmax; }
	}
	if (!m || dist <= 0 || janela_ms <= 0) return;
	int pos = (hist.ini + hist.n) % HIST_N;
	hist.v[pos] = (float)(dist / janela_ms);
	if (hist.n < HIST_N) hist.n++; else hist.ini = (hist.ini + 1) % HIST_N;
	hist.total++;
	if (dn) {
		hist.dt_n += dn; hist.dt_soma += ds; hist.dt_soma2 += ds2;
		if (!hist.dt_min || dmin < hist.dt_min) hist.dt_min = dmin;
		if (dmax > hist.dt_max) hist.dt_max = dmax;
	}
}

static void hist_gravar(void)
{
	if (hist.total == hist.gravado) return;
	hist.gravado = hist.total;
	if (hist.dt_n >= 20) {
		double med = hist.dt_soma / hist.dt_n;
		double var = hist.dt_soma2 / hist.dt_n - med * med;
		hist.media_us = med;
		hist.jitter_us = var > 0 ? sqrt(var) : 0;
		hist.taxa = med > 0 ? 1e6 / med : 0;
		hist.taxa_max = hist.dt_min > 0 ? 1e6 / hist.dt_min : 0;
		hist.taxa_min = hist.dt_max > 0 ? 1e6 / hist.dt_max : 0;
	}
	hist.dt_n = hist.dt_soma = hist.dt_soma2 = hist.dt_min = hist.dt_max = 0;
	mkdir(ESTADO_DIR, 0755);
	FILE *f = fopen(HIST_ARQ ".tmp", "w");
	if (!f) return;
	fprintf(f, "total %lu\ntaxa %.0f\ntaxa_min %.0f\ntaxa_max %.0f\nmedia_us %.1f\njitter_us %.1f\nv",
		hist.total, hist.taxa, hist.taxa_min, hist.taxa_max, hist.media_us, hist.jitter_us);
	for (int i = 0; i < hist.n; i++) fprintf(f, " %.2f", hist.v[(hist.ini + i) % HIST_N]);
	fputc('\n', f);
	fclose(f);
	rename(HIST_ARQ ".tmp", HIST_ARQ);
}

static void ao_sinal(int s) { (void)s; sair = 1; }

static int cmd_daemon(const char *arq)
{
	struct conf c;
	char erro[256];
	static struct tabelas tab;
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
	montar_tabelas(&c, &tab);
	resumo_conf(&c);

	struct stat st;
	time_t mt = stat(arq, &st) == 0 ? st.st_mtime : 0;
	long mtn = stat(arq, &st) == 0 ? st.st_mtim.tv_nsec : 0;
	ino_t ino = stat(arq, &st) == 0 ? st.st_ino : 0;
	int tique = 0;
	double t_hist = agora_ms();
	while (!sair) {
		if (tique % 10 == 0) varrer(&c, &tab);
		tique++;
		struct timespec z = { 0, 100000000 };
		nanosleep(&z, NULL);
		double t = agora_ms();
		hist_coletar(t - t_hist);
		t_hist = t;
		if (tique % 5 == 0) hist_gravar();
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
			montar_tabelas(&c, &tab);
			for (int i = 0; i < nanexos; i++) aplicar_conf(anexos[i].comp, &c, &tab);
			log_msg("config recarregada");
			resumo_conf(&c);
			tique = 0;   /* nova lista de dispositivos: varre já */
		}
	}
	while (nanexos) desanexar(nanexos - 1);
	unlink(ESTADO_ARQ);
	unlink(HIST_ARQ);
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
	int sep = c.razao_v != 1.0 || (c.modo == M_PONTOS && c.pv.n);
	printf("\n velocidade (contagens/ms)%s   multiplicador%s\n", c.pol_s ? "   pol/s" : "", sep ? " H        V" : "");
	double vs[] = { 0, 1, 2, 5, 10, 15, 20, 30, 40, 60, 80, 100, 150, 200, 255 };
	for (unsigned i = 0; i < sizeof vs / sizeof vs[0]; i++) {
		printf(" %8.0f                 ", vs[i]);
		if (c.pol_s) printf(" %7.1f", vs[i] * 1000.0 / c.dpi);
		printf("   %6.3f×", multiplicador(&c, vs[i], 0));
		if (sep) printf("  %6.3f×", multiplicador(&c, vs[i], 1));
		putchar('\n');
	}

	enum { L = 64, A = 14 };
	double vmax = 100, mmax = 0;
	for (int x = 0; x < L; x++) { double m = multiplicador(&c, vmax * x / (L - 1), 0); if (m > mmax) mmax = m; }
	mmax = ceil(mmax * 1.1 * 4) / 4;
	if (mmax < 1) mmax = 1;
	char g[A][L + 1];
	for (int y = 0; y < A; y++) { memset(g[y], ' ', L); g[y][L] = 0; }
	for (int x = 0; x < L; x++) {
		double m = multiplicador(&c, vmax * x / (L - 1), 0);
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
