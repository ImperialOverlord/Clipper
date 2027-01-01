#include "textflag.h"

// The loops that put the interface together, four pixels at a time (premultiplied BGRA). SSE2 is part of every amd64 processor.
// The sums are those of the plain loops in blit488.go, to the last bit: 16-bit words, +128, >>8.

DATA half488<>+0(SB)/8, $0x0080008000800080
DATA half488<>+8(SB)/8, $0x0080008000800080
GLOBL half488<>(SB), RODATA|NOPTR, $16
DATA one488<>+0(SB)/8, $0x0100010001000100
DATA one488<>+8(SB)/8, $0x0100010001000100
GLOBL one488<>(SB), RODATA|NOPTR, $16
DATA opaque488<>+0(SB)/8, $0xFF000000FF000000
DATA opaque488<>+8(SB)/8, $0xFF000000FF000000
GLOBL opaque488<>(SB), RODATA|NOPTR, $16
DATA dim488<>+0(SB)/8, $0x0100000000000000
DATA dim488<>+8(SB)/8, $0x0100000000000000
GLOBL dim488<>(SB), RODATA|NOPTR, $16
DATA bgr488<>+0(SB)/8, $0x0000FFFFFFFFFFFF
DATA bgr488<>+8(SB)/8, $0x0000FFFFFFFFFFFF
GLOBL bgr488<>(SB), RODATA|NOPTR, $16

// func over4(dst, src *uint32, n, ga int)
TEXT ·over4(SB), NOSPLIT, $0-32
	MOVQ dst+0(FP), DI
	MOVQ src+8(FP), SI
	MOVQ n+16(FP), CX
	MOVQ ga+24(FP), AX
	SHRQ $2, CX
	JZ   overdone
	PXOR X14, X14
	MOVOU half488<>(SB), X13
	MOVOU one488<>(SB), X12
	MOVOU opaque488<>(SB), X11
	MOVQ AX, X10
	PSHUFLW $0, X10, X10
	PUNPCKLQDQ X10, X10
overloop:
	MOVOU (SI), X0
	MOVO X0, X1
	PCMPEQL X14, X1
	PMOVMSKB X1, BX
	CMPL BX, $0xFFFF // nothing there
	JEQ  overnext
	CMPQ AX, $256
	JNE  overfade
	MOVO X0, X1 // all opaque: as it is
	PAND X11, X1
	PCMPEQL X11, X1
	PMOVMSKB X1, BX
	CMPL BX, $0xFFFF
	JNE  overplain
	MOVOU X0, (DI)
	JMP  overnext
overplain:
	MOVO X0, X1
	PUNPCKLBW X14, X0
	PUNPCKHBW X14, X1
	JMP  overmix
overfade:
	MOVO X0, X1
	PUNPCKLBW X14, X0
	PUNPCKHBW X14, X1
	PMULLW X10, X0
	PMULLW X10, X1
	PADDW X13, X0
	PADDW X13, X1
	PSRLW $8, X0
	PSRLW $8, X1
overmix:
	PSHUFLW $0xFF, X0, X2 // alpha
	PSHUFHW $0xFF, X2, X2
	PSHUFLW $0xFF, X1, X3
	PSHUFHW $0xFF, X3, X3
	MOVO X2, X4 // where it's 0 nothing is drawn
	PCMPEQW X14, X4
	PANDN X0, X4
	MOVO X3, X5
	PCMPEQW X14, X5
	PANDN X1, X5
	MOVO X12, X6 // 256 - a - a>>7
	PSUBW X2, X6
	PSRLW $7, X2
	PSUBW X2, X6
	MOVO X12, X7
	PSUBW X3, X7
	PSRLW $7, X3
	PSUBW X3, X7
	MOVOU (DI), X8
	MOVO X8, X9
	PUNPCKLBW X14, X8
	PUNPCKHBW X14, X9
	PMULLW X6, X8
	PMULLW X7, X9
	PADDW X13, X8
	PADDW X13, X9
	PSRLW $8, X8
	PSRLW $8, X9
	PACKUSWB X9, X8
	PACKUSWB X5, X4
	PADDUSB X4, X8
	MOVOU X8, (DI)
overnext:
	ADDQ $16, SI
	ADDQ $16, DI
	DECQ CX
	JNZ  overloop
overdone:
	RET

// func dim4(dst, src *uint32, n, k int): colours * k>>8, the alpha as it is
TEXT ·dim4(SB), NOSPLIT, $0-32
	MOVQ dst+0(FP), DI
	MOVQ src+8(FP), SI
	MOVQ n+16(FP), CX
	MOVQ k+24(FP), AX
	SHRQ $2, CX
	JZ   dimdone
	PXOR X7, X7
	MOVQ AX, X6
	PSHUFLW $0, X6, X6
	PUNPCKLQDQ X6, X6
	MOVOU bgr488<>(SB), X5
	PAND X5, X6
	MOVOU dim488<>(SB), X5
	POR X5, X6 // k k k 256
dimloop:
	MOVOU (SI), X0
	MOVO X0, X1
	PUNPCKLBW X7, X0
	PUNPCKHBW X7, X1
	PMULLW X6, X0
	PMULLW X6, X1
	PSRLW $8, X0
	PSRLW $8, X1
	PACKUSWB X1, X0
	MOVOU X0, (DI)
	ADDQ $16, SI
	ADDQ $16, DI
	DECQ CX
	JNZ  dimloop
dimdone:
	RET

// func mix4(dst, a, b *uint32, n, k int): a -> b by k/256
TEXT ·mix4(SB), NOSPLIT, $0-40
	MOVQ dst+0(FP), DI
	MOVQ a+8(FP), SI
	MOVQ b+16(FP), DX
	MOVQ n+24(FP), CX
	MOVQ k+32(FP), AX
	SHRQ $2, CX
	JZ   mixdone
	PXOR X7, X7
	MOVOU half488<>(SB), X6
	MOVQ AX, X5
	PSHUFLW $0, X5, X5
	PUNPCKLQDQ X5, X5
	MOVOU one488<>(SB), X4
	PSUBW X5, X4
mixloop:
	MOVOU (SI), X0
	MOVOU (DX), X2
	MOVO X0, X1
	MOVO X2, X3
	PUNPCKLBW X7, X0
	PUNPCKHBW X7, X1
	PUNPCKLBW X7, X2
	PUNPCKHBW X7, X3
	PMULLW X4, X0
	PMULLW X4, X1
	PMULLW X5, X2
	PMULLW X5, X3
	PADDW X2, X0
	PADDW X3, X1
	PADDW X6, X0
	PADDW X6, X1
	PSRLW $8, X0
	PSRLW $8, X1
	PACKUSWB X1, X0
	MOVOU X0, (DI)
	ADDQ $16, SI
	ADDQ $16, DX
	ADDQ $16, DI
	DECQ CX
	JNZ  mixloop
mixdone:
	RET

// func scale1(dst, r0, r1 *uint32, xs *int32, wt *[8]uint16, n, ty int): between two rows, a pixel at a time
TEXT ·scale1(SB), NOSPLIT, $0-56
	MOVQ dst+0(FP), DI
	MOVQ r0+8(FP), SI
	MOVQ r1+16(FP), DX
	MOVQ xs+24(FP), R8
	MOVQ wt+32(FP), R9
	MOVQ n+40(FP), CX
	MOVQ ty+48(FP), AX
	TESTQ CX, CX
	JZ   scaledone
	PXOR X7, X7
	MOVOU half488<>(SB), X6
	MOVQ AX, X5
	PSHUFLW $0, X5, X5 // ty in the low four
	MOVOU one488<>(SB), X4
	PSUBW X5, X4
	PUNPCKLQDQ X5, X4 // 256-ty ×4, ty ×4
scaleloop:
	MOVLQSX (R8), R10
	MOVQ (SI)(R10*4), X0
	MOVQ (DX)(R10*4), X1
	MOVOU (R9), X2
	PUNPCKLBW X7, X0
	PUNPCKLBW X7, X1
	PMULLW X2, X0
	PMULLW X2, X1
	MOVO X0, X3
	PUNPCKLQDQ X1, X0
	PUNPCKHQDQ X1, X3
	PADDW X3, X0
	PADDW X6, X0
	PSRLW $8, X0
	PMULLW X4, X0
	PSHUFD $0x4E, X0, X3
	PADDW X3, X0
	PADDW X6, X0
	PSRLW $8, X0
	PACKUSWB X0, X0
	MOVL X0, (DI)
	ADDQ $4, R8
	ADDQ $16, R9
	ADDQ $4, DI
	DECQ CX
	JNZ  scaleloop
scaledone:
	RET

// func zeros4(v *float32, n int) int: how many of the first n are 0, in fours
TEXT ·zeros4(SB), NOSPLIT, $0-24
	MOVQ v+0(FP), SI
	MOVQ n+8(FP), CX
	XORQ AX, AX
	PXOR X7, X7
	SUBQ $4, CX
zeroloop:
	CMPQ AX, CX
	JGT  zerodone
	MOVOU (SI)(AX*4), X0
	PCMPEQL X7, X0
	PMOVMSKB X0, BX
	CMPL BX, $0xFFFF
	JNE  zerodone
	ADDQ $4, AX
	JMP  zeroloop
zerodone:
	MOVQ AX, ret+16(FP)
	RET

// func paint4(dst *uint32, n int, col uint32, ai int): dst -> col by ai/256, rounded down
TEXT ·paint4(SB), NOSPLIT, $0-32
	MOVQ dst+0(FP), DI
	MOVQ n+8(FP), CX
	MOVL col+16(FP), BX
	MOVQ ai+24(FP), AX
	MOVL BX, X0
	PSHUFL $0, X0, X0
	PXOR X7, X7
	CMPQ AX, $255
	JGE  solid
	MOVQ AX, X5
	PSHUFLW $0, X5, X5
	PUNPCKLQDQ X5, X5
	PUNPCKLBW X7, X0
	PMULLW X5, X0 // col * ai
	MOVOU one488<>(SB), X4
	PSUBW X5, X4 // 256 - ai
	SHRQ $2, CX
	JZ   paintdone
paintloop:
	MOVOU (DI), X1
	MOVO X1, X2
	PUNPCKLBW X7, X1
	PUNPCKHBW X7, X2
	PMULLW X4, X1
	PMULLW X4, X2
	PADDW X0, X1
	PADDW X0, X2
	PSRLW $8, X1
	PSRLW $8, X2
	PACKUSWB X2, X1
	MOVOU X1, (DI)
	ADDQ $16, DI
	DECQ CX
	JNZ  paintloop
	RET
solid:
	SHRQ $2, CX
	JZ   paintdone
solidloop:
	MOVOU X0, (DI)
	ADDQ $16, DI
	DECQ CX
	JNZ  solidloop
paintdone:
	RET

// func box1(dst, a, b *uint32, n int, s *boxState18)
// a box filter's run over a row, a pixel at a time, its four channels at once: s holds the sum of the whole pixels, the two at its ends (left
// and right in one 32-bit lane each), their weights and 1/(256 w), and is left as it is after the last pixel
TEXT ·box1(SB), NOSPLIT, $0-40
	MOVQ dst+0(FP), DI
	MOVQ a+8(FP), SI
	MOVQ b+16(FP), DX
	MOVQ n+24(FP), CX
	MOVQ s+32(FP), BX
	MOVOU 0(BX), X0  // sum
	MOVOU 16(BX), X1 // left | right<<16
	MOVOU 32(BX), X2 // their weights
	MOVOU 48(BX), X3 // 1/(256 w)
	PXOR X7, X7
	TESTQ CX, CX
	JZ boxdone
boxloop:
	MOVO X0, X4
	POR X1, X4
	PCMPEQL X7, X4
	PMOVMSKB X4, AX
	CMPL AX, $0xFFFF
	JEQ boxempty
	MOVO X1, X4
	PMADDWL X2, X4
	MOVO X0, X5
	PSLLL $8, X5
	PADDL X5, X4
	CVTPL2PS X4, X4
	MULPS X3, X4
	CVTPS2PL X4, X4
	PACKSSLW X4, X4
	PACKUSWB X4, X4
	MOVL X4, (DI)
boxnext:
	MOVL (SI), X5
	PUNPCKLBW X7, X5
	PUNPCKLWL X7, X5
	PSRLL $16, X1
	PADDL X1, X0
	PSUBL X5, X0
	MOVL (DX), X6
	PUNPCKLBW X7, X6
	PUNPCKLWL X7, X6
	PSLLL $16, X6
	POR X5, X6
	MOVO X6, X1
	ADDQ $4, SI
	ADDQ $4, DX
	ADDQ $4, DI
	DECQ CX
	JNZ boxloop
boxdone:
	MOVOU X0, 0(BX)
	MOVOU X1, 16(BX)
	RET
boxempty:
	MOVL $0, (DI)
	JMP boxnext

// func cols4(dst *uint32, sum *uint64, l, r, next *uint32, n int, k *colState18)
// a row of a box filter that runs down the columns, four pixels at once: the sums of the whole rows, the rows at the two ends in part, and the
// sums as the next row needs them
TEXT ·cols4(SB), NOSPLIT, $0-56
	MOVQ dst+0(FP), DI
	MOVQ sum+8(FP), SI
	MOVQ l+16(FP), R8
	MOVQ r+24(FP), R9
	MOVQ next+32(FP), R10
	MOVQ n+40(FP), CX
	MOVQ k+48(FP), BX
	MOVOU 0(BX), X8   // the weight of the left row
	MOVOU 16(BX), X9  // ... the right one
	MOVOU 32(BX), X10 // 65536 / w
	MOVOU 48(BX), X11 // w / 2
	MOVOU half488<>(SB), X12
	PXOR X15, X15
	SHRQ $2, CX
	JZ colsdone
colsloop:
	MOVOU (R8), X0
	MOVO X0, X1
	PUNPCKLBW X15, X0
	PUNPCKHBW X15, X1
	PMULLW X8, X0
	PMULLW X8, X1
	PADDW X12, X0
	PADDW X12, X1
	PSRLW $8, X0
	PSRLW $8, X1
	MOVOU (R9), X2
	MOVO X2, X3
	PUNPCKLBW X15, X2
	PUNPCKHBW X15, X3
	MOVO X2, X4
	MOVO X3, X5
	PMULLW X9, X4
	PMULLW X9, X5
	PADDW X12, X4
	PADDW X12, X5
	PSRLW $8, X4
	PSRLW $8, X5
	PADDW X4, X0
	PADDW X5, X1
	MOVOU 0(SI), X6
	MOVOU 16(SI), X7
	PADDW X6, X0
	PADDW X7, X1
	PADDUSW X11, X0
	PADDUSW X11, X1
	PMULHUW X10, X0
	PMULHUW X10, X1
	PACKUSWB X1, X0
	MOVOU X0, (DI)
	MOVOU (R10), X4
	MOVO X4, X5
	PUNPCKLBW X15, X4
	PUNPCKHBW X15, X5
	PADDW X2, X6
	PADDW X3, X7
	PSUBW X4, X6
	PSUBW X5, X7
	MOVOU X6, 0(SI)
	MOVOU X7, 16(SI)
	ADDQ $16, DI
	ADDQ $32, SI
	ADDQ $16, R8
	ADDQ $16, R9
	ADDQ $16, R10
	DECQ CX
	JNZ colsloop
colsdone:
	RET
