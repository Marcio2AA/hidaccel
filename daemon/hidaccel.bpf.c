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
	__u64 x = 123ULL * mx + 51ULL * mn;
	x = (x + n / x) >> 1;
	x = (x + n / x) >> 1;
	return x;
}

static __always_inline __s64 aplicar(__s32 d, __s64 m, __s64 *resto)
{
	__s64 t = (__s64)d * m + *resto;
	__s64 o = t >> 16;            /* arredonda para baixo, o resto fica guardado */
	*resto = t - o * HA_UM;
	return o;
}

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

	/* velocidade: distância / tempo desde o último relatório */
	__u64 agora = bpf_ktime_get_ns();
	__u64 dt = agora - comp.ultimo_ns;
	__u64 v = comp.v_q16;
	comp.ultimo_ns = agora;
	if (dt > 20000000ULL) {      /* parado por mais de 20 ms: recomeça */
		v = 0;
		dt = 1000000ULL;
	}
	if (dt < 50000ULL)
		dt = 50000ULL;
	__u32 ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
	__u64 inst = dist_q7(ax, ay) * 512ULL * 1000000ULL / dt;  /* contagens/ms em Q16 */
	if (inst > (4096ULL << 16))
		inst = 4096ULL << 16;

	__u64 tau = comp.tau_ns;
	if (!tau || v == 0) {
		v = inst;
	} else {
		__u64 den = dt + tau;
		if (inst >= v)
			v += (inst - v) * dt / den;
		else
			v -= (v - inst) * dt / den;
	}
	comp.v_q16 = v;

	/* ganho por interpolação linear na tabela */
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
	__s64 a = comp.tabela[i], b = comp.tabela[i + 1];
	__s64 m = a + (((b - a) * frac) >> 16);

	gravar_eixo(hctx, comp.x_byte, comp.eixo_bytes, aplicar(dx, m, &comp.resto_x));
	gravar_eixo(hctx, comp.y_byte, comp.eixo_bytes, aplicar(dy, m, &comp.resto_y));
	comp.eventos++;
	return 0;
}

SEC(".struct_ops.link")
struct hid_bpf_ops hidaccel_ops = { .hid_device_event = (void *)hidaccel_evento };
