// SPDX-License-Identifier: GPL-2.0-or-later
/* Estrutura compartilhada entre o programa BPF e o daemon (.bss mapeado). */
#ifndef HIDACCEL_H
#define HIDACCEL_H
#include <linux/types.h>

#define HA_N_TAB   1024          /* posições da tabela de ganho */
#define HA_PASSO   16384         /* 0,25 contagem/ms por posição, em Q16 */
#define HA_UM      65536         /* 1,0 em Q16 */
#define HA_M_MAX   (1000u * HA_UM) /* maior multiplicador aceito (evita estouro) */

/* bits de comp.flags */
#define HA_F_INDEP  1u   /* métrica independente: |x| na curva H, |y| na curva V */
#define HA_F_INV_X  2u
#define HA_F_INV_Y  4u
#define HA_F_ROT    8u   /* rotação ligada (rot_cos/rot_sin) */
#define HA_F_SNAP  16u   /* angle snapping ligado (snap_tan) */

struct hidaccel_comp {
	/* configuração: escrita pelo daemon */
	__u32 ativo;
	__u32 rid;          /* report ID (0 = relatório sem ID) */
	__u32 x_byte;       /* posição do eixo X no relatório (com o ID) */
	__u32 y_byte;
	__u32 eixo_bytes;   /* 1 ou 2 */
	__u32 tam_min;      /* tamanho mínimo do relatório */
	__u64 tau_ns;       /* suavização da velocidade */
	__u32 flags;        /* HA_F_* */
	__s32 rot_cos;      /* Q16 */
	__s32 rot_sin;      /* Q16 */
	__u32 snap_tan;     /* tan(limiar do snapping), Q16 */
	__u32 tabela[HA_N_TAB];   /* multiplicador Q16 por velocidade: eixo X (H) */
	__u32 tabela_y[HA_N_TAB]; /* idem para o eixo Y (V) */
	/* estado: mantido pelo BPF */
	__u64 ultimo_ns;
	__u64 v_q16;        /* velocidade suavizada, contagens/ms em Q16 (ou do eixo X) */
	__u64 vy_q16;       /* velocidade suavizada do eixo Y (métrica independente) */
	__s64 resto_x;      /* Q32 */
	__s64 resto_y;
	__u64 eventos;
};
#endif
