/***************************************************************************
 *   Original copyright notice from PGXP code from Beetle PSX.             *
 *   Copyright (C) 2016 by iCatButler                                      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.           *
 ***************************************************************************/

#ifndef SWANSTATION_CORE_PGXP_H
#define SWANSTATION_CORE_PGXP_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

/* Follows the coordinates the GTE projects through registers and memory to
 * the GPU, with the fractions the console drops. What is known of a register
 * or a word of memory only counts while it still has the value it was known
 * for, which is why every function here is given that value. */

RETRO_BEGIN_DECLS

void pgxp_initialize(void);
void pgxp_reset(void);
void pgxp_shutdown(void);

/* The vertex value came from address and is at x, y with the drawing offset. Gives where it was before it was
 * rounded, or just that. True if it has a W as well; w is 1 without. */
bool pgxp_get_precise_vertex(uint32_t address, uint32_t value, int32_t x, int32_t y, float *precise_x,
      float *precise_y, float *w);

/* GTE commands. The vertex is the one that has just been pushed to the FIFO, as sxy2. */
void pgxp_gte_push_vertex(float x, float y, float z, uint32_t sxy2);
/* False if one of the FIFO's coordinates is not known. */
bool pgxp_gte_nclip(uint32_t sxy0, uint32_t sxy1, uint32_t sxy2, float *nclip);

/* Moves between the GTE and the CPU or memory */
void pgxp_cpu_mfc2(uint32_t inst, uint32_t value);
void pgxp_cpu_mtc2(uint32_t inst, uint32_t value);
void pgxp_cpu_cfc2(uint32_t inst, uint32_t value);
void pgxp_cpu_ctc2(uint32_t inst, uint32_t value);
void pgxp_cpu_lwc2(uint32_t inst, uint32_t value, uint32_t address);
void pgxp_cpu_swc2(uint32_t inst, uint32_t value, uint32_t address);

/* Loads and stores. The value is the whole register, extended if it was loaded. */
void pgxp_cpu_lw(uint32_t inst, uint32_t value, uint32_t address);
void pgxp_cpu_lh(uint32_t inst, uint32_t value, uint32_t address);
void pgxp_cpu_lb(uint32_t inst, uint32_t value, uint32_t address);
void pgxp_cpu_sb(uint32_t inst, uint32_t value, uint32_t address);
void pgxp_cpu_sh(uint32_t inst, uint32_t value, uint32_t address);
void pgxp_cpu_sw(uint32_t inst, uint32_t value, uint32_t address);

/* From register rd_and_rs & 0xFF to rd_and_rs >> 8 */
void pgxp_cpu_move(uint32_t rd_and_rs, uint32_t rs);

/* The rest is only followed in the CPU mode. rs and rt are what the registers held. */
void pgxp_cpu_addi(uint32_t inst, uint32_t rs);
void pgxp_cpu_andi(uint32_t inst, uint32_t rs);
void pgxp_cpu_ori(uint32_t inst, uint32_t rs);
void pgxp_cpu_xori(uint32_t inst, uint32_t rs);
void pgxp_cpu_slti(uint32_t inst, uint32_t rs);
void pgxp_cpu_sltiu(uint32_t inst, uint32_t rs);
void pgxp_cpu_lui(uint32_t inst);

void pgxp_cpu_add(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_sub(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_and(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_or(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_xor(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_nor(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_slt(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_sltu(uint32_t inst, uint32_t rs, uint32_t rt);

void pgxp_cpu_mult(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_multu(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_div(uint32_t inst, uint32_t rs, uint32_t rt);
void pgxp_cpu_divu(uint32_t inst, uint32_t rs, uint32_t rt);

/* The variable shifts take the five bits of rs that count from it. */
void pgxp_cpu_sll(uint32_t inst, uint32_t rt);
void pgxp_cpu_srl(uint32_t inst, uint32_t rt);
void pgxp_cpu_sra(uint32_t inst, uint32_t rt);
void pgxp_cpu_sllv(uint32_t inst, uint32_t rt, uint32_t rs);
void pgxp_cpu_srlv(uint32_t inst, uint32_t rt, uint32_t rs);
void pgxp_cpu_srav(uint32_t inst, uint32_t rt, uint32_t rs);

void pgxp_cpu_mfhi(uint32_t inst, uint32_t hi);
void pgxp_cpu_mthi(uint32_t inst, uint32_t rs);
void pgxp_cpu_mflo(uint32_t inst, uint32_t lo);
void pgxp_cpu_mtlo(uint32_t inst, uint32_t rs);
void pgxp_cpu_mfc0(uint32_t inst, uint32_t value);
/* Not every bit of rt has to reach the register, which then holds value. */
void pgxp_cpu_mtc0(uint32_t inst, uint32_t value, uint32_t rt);

RETRO_END_DECLS

#endif
