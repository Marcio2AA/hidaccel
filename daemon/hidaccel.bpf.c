// SPDX-License-Identifier: GPL-2.0-or-later
/* hidaccel: curva de aceleração estilo RawAccel aplicada no relatório HID. */
#include <linux/types.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "hidaccel.h"

char LICENSE[] SEC("license") = "GPL";

enum hid_report_type { HID_INPUT_REPORT = 0, HID_OUTPUT_REPORT = 1, HID_FEATURE_REPORT = 2 };
struct hid_device;
struct hid_bpf_ctx {
	struct hid_device *hid;
	__u32 allocated_size;
	union { __s32 retval; __s32 size; };
} __attribute__((preserve_access_index));
extern __u8 *hid_bpf_get_data(struct hid_bpf_ctx *ctx, unsigned int offset, const __u64 sz) __ksym;
struct hid_bpf_ops {
	int hid_id;
	__u32 flags;
	int (*hid_device_event)(struct hid_bpf_ctx *ctx, enum hid_report_type type, __u64 source);
};

struct hidaccel_comp comp = {};

static __always_inline int ler_eixo(struct hid_bpf_ctx *h, __u32 off, __u32 nb, __s32 *v)
{
	__u8 *p;
	if (nb == 2) {
		p = hid_bpf_get_data(h, off, 2);
		if (!p) return -1;
		*v = (__s16)(p[0] | (p[1] << 8));
	} else {
		p = hid_bpf_get_data(h, off, 1);
		if (!p) return -1;
		*v = (__s8)p[0];
	}
	return 0;
}

static __always_inline void gravar_eixo(struct hid_bpf_ctx *h, __u32 off, __u32 nb, __s64 v)
{
	__u8 *p;
	if (nb == 2) {
		if (v > 32767) v = 32767;
		if (v < -32767) v = -32767;
		p = hid_bpf_get_data(h, off, 2);
		if (p) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }
	} else {
		if (v > 127) v = 127;
		if (v < -127) v = -127;
		p = hid_bpf_get_data(h, off, 1);
		if (p) p[0] = v & 0xff;
	}
}

/* hipotenusa em Q7: estimativa 0,96·max + 0,40·min (erro < 4%)
 * refinada por duas iterações de Newton, sem desvios (o verificador agradece) */
static __always_inline __u64 dist_q7(__u32 ax, __u32 ay)
{
	__u32 mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
	__u64 n = ((__u64)ax * ax + (__u64)ay * ay) << 14;
	__u64 x = 123ULL * mx + 51ULL * mn + 1;
	x = (x + n / x) >> 1;
	x = (x + n / x) >> 1;
	return x;
}

/* d e o resto em Q16·Q16 = Q32; devolve contagens inteiras */
static __always_inline __s64 aplicar(__s64 d_q16, __s64 m, __s64 *resto)
{
	__s64 t = d_q16 * m + *resto;
	__s64 o = t >> 32;            /* arredonda para baixo, o resto fica guardado */
	*resto = t - o * 4294967296LL;
	return o;
}

static __always_inline __u64 suavizar(__u64 v, __u64 inst, __u64 dt, __u64 tau)
{
	if (!tau || v == 0)
		return inst;
	__u64 den = dt + tau;
	if (inst >= v)
		return v + (inst - v) * dt / den;
	return v - (v - inst) * dt / den;
}

/* multiplicador Q16 por interpolação linear na tabela */
static __always_inline __s64 consultar(const __u32 *tab, __u64 v)
{
	__u64 pos = v / HA_PASSO;
	__s64 frac = (__s64)((v % HA_PASSO) * 4);   /* Q16 */
	__u32 i;
	if (pos >= HA_N_TAB - 1) {
		i = HA_N_TAB - 2;
		frac = HA_UM;
	} else {
		i = (__u32)pos;
	}
	if (i > HA_N_TAB - 2)
		i = HA_N_TAB - 2;
	__s64 a = tab[i], b = tab[i + 1];
	__s64 m = a + (((b - a) * frac) >> 16);
	if (m > (__s64)HA_M_MAX) m = HA_M_MAX;
	if (m < 0) m = 0;
	return m;
}

static __always_inline __u64 absq(__s64 v) { return v < 0 ? (__u64)-v : (__u64)v; }

/* posição Q16 na tabela de ângulo: tan = min/max, 256 passos */
static __always_inline __u32 interp_ang(const __u32 *tab, __u64 mn, __u64 mx)
{
	if (!mx)
		return tab[0];
	__u64 pos = (mn << 8) * HA_UM / mx;   /* mn ≤ 2^33: mn<<8 · 2^16 ≤ 2^57 */
	__u32 i = (__u32)(pos >> 16);
	__s64 f = (__s64)(pos & 0xffff);
	if (i > HA_N_ANG - 2) {
		i = HA_N_ANG - 2;
		f = HA_UM;
	}
	__s64 a = tab[i], b = tab[i + 1];
	return (__u32)(a + (((b - a) * f) >> 16));
}

static __always_inline __s64 qmul(__s64 a, __s64 b) { return (a * b) >> 16; }

SEC("struct_ops/hid_device_event")
int BPF_PROG(hidaccel_evento, struct hid_bpf_ctx *hctx, enum hid_report_type type, __u64 source)
{
	__s32 dx, dy;

	if (type != HID_INPUT_REPORT || !comp.ativo)
		return 0;
	if (hctx->size < (__s32)comp.tam_min)
		return 0;
	if (comp.rid) {
		__u8 *r = hid_bpf_get_data(hctx, 0, 1);
		if (!r || *r != comp.rid)
			return 0;
	}
	if (ler_eixo(hctx, comp.x_byte, comp.eixo_bytes, &dx) ||
	    ler_eixo(hctx, comp.y_byte, comp.eixo_bytes, &dy))
		return 0;
	if (!dx && !dy)
		return 0;

	__u32 fl = comp.flags;
	if (fl & HA_F_INV_X) dx = -dx;
	if (fl & HA_F_INV_Y) dy = -dy;

	/* movimento em Q16 (rotação e snapping geram frações) */
	__s64 fx = (__s64)dx * HA_UM, fy = (__s64)dy * HA_UM;
	if (fl & HA_F_ROT) {
		__s64 c = comp.rot_cos, s = comp.rot_sin;
		fx = (__s64)dx * c - (__s64)dy * s;
		fy = (__s64)dx * s + (__s64)dy * c;
	}
	__u64 ax = absq(fx), ay = absq(fy);
	if (fl & HA_F_SNAP) {
		__u64 t = comp.snap_tan;
		if (ay * HA_UM < t * ax) { fy = 0; ay = 0; }
		else if (ax * HA_UM < t * ay) { fx = 0; ax = 0; }
	} else if (fl & HA_F_SNAP_SUAVE) {
		/* aproxima o ângulo do eixo mais perto, sem perder resolução */
		__u64 mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
		__u64 t2 = interp_ang(comp.snap_t, mn, mx), k = interp_ang(comp.snap_k, mn, mx);
		__u64 nmx = (mx * k) >> 16, nmn = (((mx * t2) >> 16) * k) >> 16;
		if (ax >= ay) { ax = nmx; ay = nmn; } else { ay = nmx; ax = nmn; }
		fx = fx < 0 ? -(__s64)ax : (__s64)ax;
		fy = fy < 0 ? -(__s64)ay : (__s64)ay;
	}

	/* velocidade: distância / tempo desde o último relatório */
	__u64 agora = bpf_ktime_get_ns();
	__u64 dt = agora - comp.ultimo_ns;
	__u64 v = comp.v_q16, vy = comp.vy_q16, ve = comp.ve_q16, ve_ant = comp.ve_q16;
	__u64 smx = comp.m_x_q16, smy = comp.m_y_q16;
	__s64 acel = comp.a_q16;
	comp.ultimo_ns = agora;
	if (dt > 20000000ULL) {      /* parado por mais de 20 ms: recomeça */
		v = 0;
		vy = 0;
		ve = 0;
		ve_ant = 0;
		acel = 0;
		smx = 0;
		smy = 0;
		dt = 1000000ULL;
	} else {
		/* estatística do intervalo entre relatórios */
		__u64 us = dt / 1000;
		comp.h_dt_n++;
		comp.h_dt_soma += us;
		comp.h_dt_soma2 += us * us;
		if (!comp.h_dt_min || us < comp.h_dt_min) comp.h_dt_min = us;
		if (us > comp.h_dt_max) comp.h_dt_max = us;
	}
	if (comp.dt_fixo_ns)         /* taxa de polling declarada em vez da medida */
		dt = comp.dt_fixo_ns;
	if (dt < 50000ULL)
		dt = 50000ULL;

	__u32 qx = (__u32)(ax >> 12), qy = (__u32)(ay >> 12);   /* Q4 */
	__u64 dq11 = dist_q7(qx, qy);                           /* Q11 */
	comp.h_dist_q11 += dq11;
	comp.h_n++;
	__u64 inst = dq11 * 32ULL * 1000000ULL / dt;            /* Q11 → Q16 c/ms */
	if (inst > (4096ULL << 16))
		inst = 4096ULL << 16;
	ve = suavizar(ve, inst, dt, comp.tau_ns);

	/* modulação pela aceleração da mão: fator a partir de dv/dt */
	__s64 fator = HA_UM;
	if (fl & HA_F_MAO) {
		__u64 dv = ve > ve_ant ? ve - ve_ant : ve_ant - ve;
		__s64 ai = (__s64)(dv * 1000000ULL / dt);           /* (c/ms)/ms, Q16 */
		if (ai > (1LL << 40)) ai = 1LL << 40;
		if (ve < ve_ant) ai = -ai;
		__u64 den = dt + comp.tau_mao_ns;
		if (ai >= acel)
			acel += (__s64)((__u64)(ai - acel) * dt / den);
		else
			acel -= (__s64)((__u64)(acel - ai) * dt / den);
		__s64 a = acel;
		if (comp.mao_modo == 1 && a < 0) a = 0;
		if (comp.mao_modo == 2) a = a < 0 ? -a : 0;
		fator = HA_UM + qmul(comp.mao_escala, a);
		if (fator < (__s64)comp.mao_min) fator = comp.mao_min;
		if (fator > (__s64)comp.mao_max) fator = comp.mao_max;
	}

	/* Dimension: ganho pela direção do movimento */
	__s64 gdim = HA_UM;
	if (fl & HA_F_DIM) {
		__u32 o = ((fx < 0) << 2) | ((fy < 0) << 1) | (ay > ax);
		__u64 mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
		if (o > 7) o = 7;
		gdim = interp_ang(&comp.dim[o * HA_N_ANG], mn, mx);
	}
	__s64 kv = HA_UM;            /* o que age na velocidade */
	if ((fl & HA_F_MAO) && (fl & HA_F_MAO_V)) kv = qmul(kv, fator);
	if ((fl & HA_F_DIM) && (fl & HA_F_DIM_V)) kv = qmul(kv, gdim);

	__s64 mx, my;
	if (fl & HA_F_INDEP) {
		/* cada eixo com a sua velocidade e a sua curva */
		__u64 ix = ax * 1000000ULL / dt, iy = ay * 1000000ULL / dt;
		if (ix > (4096ULL << 16)) ix = 4096ULL << 16;
		if (iy > (4096ULL << 16)) iy = 4096ULL << 16;
		v = suavizar(v, ix, dt, comp.tau_ns);
		vy = suavizar(vy, iy, dt, comp.tau_ns);
		mx = consultar(comp.tabela, ((__u64)v * (__u64)kv) >> 16);
		my = consultar(comp.tabela_y, ((__u64)vy * (__u64)kv) >> 16);
	} else {
		v = ve;
		__u64 vl = ((__u64)v * (__u64)kv) >> 16;
		mx = consultar(comp.tabela, vl);
		my = consultar(comp.tabela_y, vl);
	}
	comp.v_q16 = v;
	comp.vy_q16 = vy;
	comp.ve_q16 = ve;
	comp.a_q16 = acel;

	/* Bias: sensibilidade única pelo ângulo, preserva a direção */
	if (fl & HA_F_BIAS) {
		__u64 sx = (__u64)qx * qx, sy = (__u64)qy * qy;
		__s64 w = sx + sy ? (__s64)(sy * HA_UM / (sx + sy)) : 0;   /* sen² do ângulo */
		__s64 mu = mx + qmul(my - mx, w);
		__s64 b = comp.bias_q16;
		mx += qmul(mu - mx, b);
		my += qmul(mu - my, b);
	}
	if ((fl & HA_F_MAO) && !(fl & HA_F_MAO_V)) { mx = qmul(mx, fator); my = qmul(my, fator); }
	if ((fl & HA_F_DIM) && !(fl & HA_F_DIM_V)) { mx = qmul(mx, gdim); my = qmul(my, gdim); }
	if (mx > (__s64)HA_M_MAX) mx = HA_M_MAX;
	if (my > (__s64)HA_M_MAX) my = HA_M_MAX;
	if (mx < 0) mx = 0;
	if (my < 0) my = 0;

	/* suavização da saída: o multiplicador aplicado muda aos poucos */
	if (comp.tau_saida_ns) {
		smx = suavizar(smx, (__u64)mx, dt, comp.tau_saida_ns);
		smy = suavizar(smy, (__u64)my, dt, comp.tau_saida_ns);
		mx = (__s64)smx;
		my = (__s64)smy;
	}
	comp.m_x_q16 = (__u64)mx;
	comp.m_y_q16 = (__u64)my;

	gravar_eixo(hctx, comp.x_byte, comp.eixo_bytes, aplicar(fx, mx, &comp.resto_x));
	gravar_eixo(hctx, comp.y_byte, comp.eixo_bytes, aplicar(fy, my, &comp.resto_y));
	comp.eventos++;
	return 0;
}

SEC(".struct_ops.link")
struct hid_bpf_ops hidaccel_ops = { .hid_device_event = (void *)hidaccel_evento };
