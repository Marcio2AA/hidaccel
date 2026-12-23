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
#define HA_F_SNAP_SUAVE 32u  /* snapping soft: comprime o ângulo (snap_t/snap_k) */
#define HA_F_DIM   64u   /* Dimension: ganho por direção (dim) */
#define HA_F_DIM_V 128u  /* Dimension age na velocidade (senão no multiplicador) */
#define HA_F_MAO   256u  /* modulação pela aceleração da mão */
#define HA_F_MAO_V 512u  /* a modulação age na velocidade (senão no multiplicador) */
#define HA_F_BIAS  1024u /* mistura H/V pelo ângulo (bias_q16) */

#define HA_N_ANG   257   /* entradas por octante: tan de 0 a 1 em 256 passos */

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
	__u64 tau_saida_ns; /* suavização do multiplicador aplicado (0 = sem) */
	__u64 dt_fixo_ns;   /* intervalo fixo do polling (0 = medir) */
	__u32 bias_q16;     /* 0 = componente, 1,0 = bias (sensibilidade única pelo ângulo) */
	__s32 mao_escala;   /* Q16, por (contagem/ms)/ms */
	__u32 mao_min;      /* limites do fator, Q16 */
	__u32 mao_max;
	__u32 mao_modo;     /* 0 = ambos, 1 = só acelerando, 2 = só freando */
	__u32 pad0;
	__u64 tau_mao_ns;   /* suavização da detecção */
	__u32 snap_t[HA_N_ANG];   /* snapping soft: nova tan do ângulo até o eixo, Q16 */
	__u32 snap_k[HA_N_ANG];   /* correção do módulo, Q16 */
	__u32 dim[8 * HA_N_ANG];  /* ganho por octante e tan, Q16 */
	__u32 tabela[HA_N_TAB];   /* multiplicador Q16 por velocidade: eixo X (H) */
	__u32 tabela_y[HA_N_TAB]; /* idem para o eixo Y (V) */
	/* estado: mantido pelo BPF */
	__u64 ultimo_ns;
	__u64 v_q16;        /* velocidade suavizada, contagens/ms em Q16 (ou do eixo X) */
	__u64 vy_q16;       /* velocidade suavizada do eixo Y (métrica independente) */
	__s64 resto_x;      /* Q32 */
	__s64 resto_y;
	__u64 eventos;
	__u64 m_x_q16;      /* multiplicadores suavizados (suavização da saída) */
	__u64 m_y_q16;
	__u64 ve_q16;       /* velocidade euclidiana suavizada (para a modulação da mão) */
	__u64 ve_ant;
	__s64 a_q16;        /* aceleração da mão suavizada, (c/ms)/ms em Q16 */
	/* estatísticas para o histórico: o daemon lê e zera */
	__u64 h_dist_q11;   /* distância de entrada somada, contagens em Q11 */
	__u64 h_n;          /* relatórios com movimento */
	__u64 h_dt_n;       /* intervalos medidos (sem pausas) */
	__u64 h_dt_soma;    /* µs */
	__u64 h_dt_soma2;   /* µs² */
	__u64 h_dt_min;     /* µs */
	__u64 h_dt_max;
};
#endif
