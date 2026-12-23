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
	}

	/* velocidade: distância / tempo desde o último relatório */
	__u64 agora = bpf_ktime_get_ns();
	__u64 dt = agora - comp.ultimo_ns;
	__u64 v = comp.v_q16, vy = comp.vy_q16;
	comp.ultimo_ns = agora;
	if (dt > 20000000ULL) {      /* parado por mais de 20 ms: recomeça */
		v = 0;
		vy = 0;
		dt = 1000000ULL;
	}
	if (dt < 50000ULL)
		dt = 50000ULL;

	__s64 mx, my;
	if (fl & HA_F_INDEP) {
		/* cada eixo com a sua velocidade e a sua curva */
		__u64 ix = ax * 1000000ULL / dt, iy = ay * 1000000ULL / dt;
		if (ix > (4096ULL << 16)) ix = 4096ULL << 16;
		if (iy > (4096ULL << 16)) iy = 4096ULL << 16;
		v = suavizar(v, ix, dt, comp.tau_ns);
		vy = suavizar(vy, iy, dt, comp.tau_ns);
		mx = consultar(comp.tabela, v);
		my = consultar(comp.tabela_y, vy);
	} else {
		__u32 qx = (__u32)(ax >> 12), qy = (__u32)(ay >> 12);   /* Q4 */
		__u64 inst = dist_q7(qx, qy) * 32ULL * 1000000ULL / dt; /* Q11 → Q16 c/ms */
		if (inst > (4096ULL << 16))
			inst = 4096ULL << 16;
		v = suavizar(v, inst, dt, comp.tau_ns);
		mx = consultar(comp.tabela, v);
		my = consultar(comp.tabela_y, v);
	}
	comp.v_q16 = v;
	comp.vy_q16 = vy;

	gravar_eixo(hctx, comp.x_byte, comp.eixo_bytes, aplicar(fx, mx, &comp.resto_x));
	gravar_eixo(hctx, comp.y_byte, comp.eixo_bytes, aplicar(fy, my, &comp.resto_y));
	comp.eventos++;
	return 0;
}

SEC(".struct_ops.link")
struct hid_bpf_ops hidaccel_ops = { .hid_device_event = (void *)hidaccel_evento };
