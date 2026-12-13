#include "textflag.h"

// Four RGB pixels, in the same order of operations as the scalar path.
// SSE2 is part of the amd64 baseline. Unaligned loads also handle RGB stride.
TEXT ·gaussianSpan(SB), NOSPLIT, $0-49
 MOVQ src+0(FP), SI
 MOVQ dst+8(FP), DI
 MOVQ weights+16(FP), BX
 MOVQ stride+24(FP), DX
 SHLQ $2, DX
 MOVQ n+32(FP), R8
 MOVQ pixels+40(FP), R9
 MOVSS (BX), X0
 SHUFPS $0, X0, X0
span:
 MOVUPS (SI), X1
 MOVUPS 16(SI), X2
 MOVUPS 32(SI), X3
 MULPS X0, X1
 MULPS X0, X2
 MULPS X0, X3
 MOVQ SI, R10
 MOVQ SI, R11
 MOVQ $1, AX
tap:
 SUBQ DX, R10
 ADDQ DX, R11
 MOVSS (BX)(AX*4), X4
 SHUFPS $0, X4, X4
 MOVUPS (R10), X5
 MOVUPS 16(R10), X6
 MOVUPS 32(R10), X7
 MULPS X4, X5
 MULPS X4, X6
 MULPS X4, X7
 ADDPS X5, X1
 ADDPS X6, X2
 ADDPS X7, X3
 MOVUPS (R11), X5
 MOVUPS 16(R11), X6
 MOVUPS 32(R11), X7
 MULPS X4, X5
 MULPS X4, X6
 MULPS X4, X7
 ADDPS X5, X1
 ADDPS X6, X2
 ADDPS X7, X3
 INCQ AX
 CMPQ AX, R8
 JL tap
 MOVUPS X1, (DI)
 MOVUPS X2, 16(DI)
 MOVUPS X3, 32(DI)
 ADDQ $48, SI
 ADDQ $48, DI
 SUBQ $4, R9
 JNZ span
 MOVB $1, ret+48(FP)
 RET
