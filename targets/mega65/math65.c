/* A work-in-progess MEGA65 (Commodore 65 clone origins) emulator
   Part of the Xemu project, please visit: https://github.com/lgblgblgb/xemu
   Copyright (C)2016-2026 LGB (Gábor Lénárt) <lgblgblgb@gmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA */

// NOTE: future math stuff (like the "spread-shit stuff") should goes here too

#include "xemu/emutools.h"
#include "math65.h"
#include "io_mapper.h"

bool math65_div_result_is_valid = false;
bool math65_mul_result_is_valid = false;

//#define NEW_DIV_CODE


static XEMU_INLINE void do_mult_update ( const Uint32 input_a, const Uint32 input_b )
{
	xemu_u64le_to_u8p(D7XX + 0x78, (Uint64)input_a * (Uint64)input_b);
	DEBUGPRINT("*** update multiplicator unit" NL);
	math65_mul_result_is_valid = true;
}


void math65_update_hw_mul_result ( void )
{
	do_mult_update(xemu_u8p_to_u32le(D7XX + 0x70), xemu_u8p_to_u32le(D7XX + 0x74));
}


#ifdef NEW_DIV_CODE

#warning "*** New code is not production-ready yet ***"

// Unfortunately the algorithm used by mega65-core to do division is kinda complicated.
// It requires significant amount of code to replicate correctly ...

static void subl68bit ( Uint32 result[3], const Uint32 a[3], const Uint32 b[3] )
{
	Uint32 borrow = 0;
	for (int i = 0; i < 3; i++) {
		const Uint64 diff = (Uint64)a[i] - (Uint64)b[i] - (Uint64)borrow;
		result[i] = (Uint32)diff;
		borrow = (Uint32)((diff >> 63) & 1);
	}
	result[2] &= 0xF;
}


static void addl68bit ( Uint32 result[3], const Uint32 a[3], const Uint32 b[3] )
{
	Uint32 carry = 0;
	for (int i = 0; i < 3; i++) {
		const Uint64 sum = (Uint64)a[i] + (Uint64)b[i] + (Uint64)carry;
		result[i] = (Uint32)sum;
		carry = (Uint32)(sum >> 32);
	}
	result[2] &= 0xF;
}


static void mul_for_fpgadiv_with_rounding ( Uint32 a[3], const Uint32 b[3], int *steps_remaining )
{
	Uint32 temp138[5] = {0};
	for (int bi = 0; bi < 3; bi++) {
		Uint64 carry = 0;
		for (int ai = 0; ai < 3; ai++) {
			const Uint64 prod = (Uint64)a[ai] * (Uint64)b[bi];
			const Uint64 sum = (Uint64)temp138[ai + bi] + (Uint64)(prod & 0xFFFFFFFFU) + carry;
			temp138[ai + bi] = (Uint32)sum;
			carry = (Uint64)(prod >> 32) + (Uint64)(sum >> 32);
		}
	}
	a[0] = (temp138[3] << 28) | (temp138[2] >> 4);
	a[1] = (temp138[4] << 28) | (temp138[3] >> 4);
	a[2] = (temp138[4] >> 4) & 0xF;
	bool add_one = !!(temp138[67 / 32] & (1 << (67 % 32)));
	if (steps_remaining != NULL) {
		if (a[0] == 0xFFFFFFFFU && a[1] == 0xFFFFFFFFU && a[2] == 0xF) {
			add_one = false;
			*steps_remaining = 0;
		}
	}
	if (add_one) {
		static const Uint32 c1[3] = { 1, 0, 0 };
		addl68bit(a, a, c1);
	}
}


static inline void do_fpga_divide ( Uint32 n, Uint32 d )
{
	Uint32 c2[3] = {0};
	c2[69 / 32] = 1 << (69 % 32);
	for (int steps_remaining = 5; steps_remaining; steps_remaining-- ) {
		Uint32 f[3];
		subl68bit(f, c2, dd);
		mul_for_fpgadiv_with_rounding(nn, f, NULL);
		mul_for_fpgadiv_with_rounding(dd, f, &steps_remaining);
	}
}





#define UINT160_SET_BIT(var,n) var[(n)/32]|=1<<((n)%32)
#define UINT160_GET_BIT(var,n) (var[(n)/32]&(1<<((n)%32)))


static inline void do_fpga_divide ( Uint32 n, Uint32 d )
{
	const int leading_zeroes = __builtin_clz(d);	// gcc/clang built-in
	const Uint64 padded_d = (Uint64)d << 32;
	const Uint32 extract_d = (Uint32)(padded_d >> (32 - leading_zeroes));
	Uint160 dd = {0};
	dd[1] = extract_d << 4;			// from idx-1 beause there will be an extra 32 bit padding in VHDL at the end
	dd[2] = extract_d >> (32 - 4);
	Uint160 nn = {0};
	const int n_shift = 4 + leading_zeroes;
	const int n_pos_idx = n_shift >> 5;		// "/32", which Uint32 of Uint160
	const int n_bit_idx = n_shift & 31;		// "%32", which bit position within an Uint32 of Uint160
	nn[n_pos_idx] = n << n_bit_idx;
	if (n_bit_idx > 0)
		nn[n_pos_idx + 1] = n >> (32 - n_bit_idx);
	Uint160 const_2 = {0};
	UINT160_SET_BIT(const_2, 69);
	Uint160 const_lo1 = {0};
	UINT160_SET_BIT(const_lo1, 0);
	Uint160 temp138;
	for (int steps_remaining = 5; steps_remaining; steps_remaining-- ) {
		Uint160 f;
		// -- f = 2 - dd
		sub160(f, const_2, dd);
		// -- Now multiply both nn and dd by f
		mul160(temp138, nn, f);
		// -- Check whether to round up
		//nn <= temp138(135 downto 68);
		shr160(nn, temp138, 68);

		if (UINT160_GET_BIT(temp138, 67))
			add160(nn, nn, const_lo1);

	}


	// TODO!
}


void math65_update_hw_div_result ( void )
{
	const Uint32 input_a = xemu_u8p_to_u32le(D7XX + 0x70);
	const Uint32 input_b = xemu_u8p_to_u32le(D7XX + 0x74);
	// Multiplication is light-weight (compared to the iteration based exact emulation of mega65-core algorithm for divide), so do it here anyway:
	if (!math65_mul_result_is_valid)
		do_mult_update(input_a, input_b);
	// --- Do the quotient, divide ---
	if (input_b) {	// ... only if it's not dividing by zero!
		do_fpga_divide(input_a, input_b);
	}
	DEBUGPRINT("*** update divider unit NEW" NL);
	math65_div_result_is_valid = true;
}


#else


void math65_update_hw_div_result ( void )
{
	const Uint32 input_a = xemu_u8p_to_u32le(D7XX + 0x70);
	const Uint32 input_b = xemu_u8p_to_u32le(D7XX + 0x74);
	// Multiplication is light-weight, so do it here anyway:
	if (!math65_mul_result_is_valid)
		do_mult_update(input_a, input_b);
	// --- Do the quotient, divide ---
	// ... but we really don't want to divide by zero, so let's test this
	if (XEMU_LIKELY(input_b)) {
		// input_b is non-zero, it's OK to divide
		xemu_u64le_to_u8p(D7XX + 0x68, (Uint64)((Uint64)input_a << 32) / (Uint64)input_b);
	} else {
		// Previously VHDL set all bytes to $FF in case of division by zero.
		// However it seems it has changed, and now it's set to $00.
		// https://github.com/MEGA65/mega65-core/commit/ed1794e5f49dc09ed415d7fd4fb788ddee1c0e6c
		memset(D7XX + 0x68, 0x00, 8);
	}
	DEBUGPRINT("*** update divider unit OLD" NL);
	math65_div_result_is_valid = true;
}


#endif
