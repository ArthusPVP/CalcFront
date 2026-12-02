; CalcFront - hand-written eZ80 for the setup screen's map preview (r_preview
; in src/ce/render.c)
;
; The C version of the row loop (preview_row_c in render.c) takes ~0.6 s for
; World Large; this one keeps every pointer in a register and gives the same
; pixels (draw_selftest in a CF_SELFTEST build, screenshots).
;
; void preview_row(uint8_t *d, const uint8_t *src, const uint8_t *dt, unsigned W, bool shrink)
;   Writes one pixel a dt entry from d: colLUT[tile at src], then src moves
;   on by the entry (tiles), up to the 0xFF that ends dt (preview_steps).
;   When shrinking (entries >= 1) a pixel shows the first land tile among
;   src[0], src[1], src[W], src[W + 1], else src[W + 1].
;   colLUT is 256-aligned: the tile is its low address byte.
; Uses AF, BC, DE, HL, IY; preserves IX.

	.assume	ADL = 1

T_TERR	= 0x60

	.section	.text._preview_row,"ax",@progbits
	.globl	_preview_row
	.type	_preview_row,@function
_preview_row:
	ld	iy, 0
	add	iy, sp
	push	ix
	ld	ix, (iy + 6)		; src
	ld	hl, (iy + 9)		; dt
	ld	a, (iy + 15)		; shrink
	ld	bc, (iy + 12)		; W
	ld	de, (iy + 3)		; d
	ld	iy, (iy + 6)
	add	iy, bc			; src + W: the row below
	ld	bc, _colLUT
	or	a, a
	jr	z, .Lgrow
.Lshr:
	ld	a, (ix + 0)
	tst	a, T_TERR
	jr	nz, .Lshr_c
	ld	a, (ix + 1)
	tst	a, T_TERR
	jr	nz, .Lshr_c
	ld	a, (iy + 0)
	tst	a, T_TERR
	jr	nz, .Lshr_c
	ld	a, (iy + 1)
.Lshr_c:
	ld	c, a
	ld	a, (bc)
	ld	(de), a
	inc	de
	ld	a, (hl)			; >= 1
	inc	hl
.Lshr_a:
	inc	ix
	inc	iy
	dec	a
	jr	nz, .Lshr_a
	ld	a, (hl)
	inc	a			; 0xFF: end of the row
	jr	nz, .Lshr
	pop	ix
	ret

.Lgrow:
	ld	c, (ix + 0)
	ld	a, (bc)
	ld	(de), a
	inc	de
	ld	a, (hl)			; 0 or 1
	inc	hl
	or	a, a
	jr	z, .Lgrow_n
.Lgrow_a:
	inc	ix
	dec	a
	jr	nz, .Lgrow_a
.Lgrow_n:
	ld	a, (hl)
	inc	a
	jr	nz, .Lgrow
	pop	ix
	ret
.Lfunc_end_preview_row:
	.size	_preview_row, .Lfunc_end_preview_row-_preview_row
