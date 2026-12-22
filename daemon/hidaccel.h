// SPDX-License-Identifier: GPL-2.0-or-later
/* Estrutura compartilhada entre o programa BPF e o daemon (.bss mapeado). */
#ifndef HIDACCEL_H
#define HIDACCEL_H
#include <linux/types.h>

#define HA_N_TAB   1024          /* posições da tabela de ganho */
#define HA_PASSO   16384         /* 0,25 contagem/ms por posição, em Q16 */
#define HA_UM      65536         /* 1,0 em Q16 */

struct hidaccel_comp {
	/* configuração: escrita pelo daemon */
	__u32 ativo;
	__u32 rid;          /* report ID (0 = relatório sem ID) */
	__u32 x_byte;       /* posição do eixo X no relatório (com o ID) */
	__u32 y_byte;
	__u32 eixo_bytes;   /* 1 ou 2 */
	__u32 tam_min;      /* tamanho mínimo do relatório */
	__u64 tau_ns;       /* suavização da velocidade */
	__u32 tabela[HA_N_TAB]; /* multiplicador Q16 por velocidade */
	/* estado: mantido pelo BPF */
	__u64 ultimo_ns;
	__u64 v_q16;        /* velocidade suavizada, contagens/ms em Q16 */
	__s64 resto_x;
	__s64 resto_y;
	__u64 eventos;
};
#endif
