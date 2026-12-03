	.intel_syntax noprefix
#ifdef M64
#define AX rax
#define CX rcx
#define PB push rbx
#define OB pop rbx
#else
#define AX eax
#define CX ecx
#define PB push ebx
#define OB pop ebx
#endif
	.text
	.globl sha_start, sha_end, cpu2_start, cpu2_end
/* eax = ws (байты): 0 H[8], 64 K[80], 704 блок (128 Б, BE), 832 W[80], 1472 V[8] (a..h). Только xmm0-7, eax, ecx.
   SSE2: movq, paddq, pxor, pand, por, psrlq, psllq. Одни байты на i386 и amd64. */
.macro ROR d, s, k, t
	movdqa \d, \s
	psrlq \d, \k
	movdqa \t, \s
	psllq \t, 64-\k
	por \d, \t
.endm
.macro SIG d, s, a, b, c
	ROR \d, \s, \a, xmm6
	ROR xmm7, \s, \b, xmm6
	pxor \d, xmm7
	ROR xmm7, \s, \c, xmm6
	pxor \d, xmm7
.endm
.macro SGM d, s, a, b, c
	ROR \d, \s, \a, xmm6
	ROR xmm7, \s, \b, xmm6
	pxor \d, xmm7
	movdqa xmm7, \s
	psrlq xmm7, \c
	pxor \d, xmm7
.endm
sha_start:
	/* W[0..15] из блока: слово BE */
	xor ecx, ecx
0:	mov edx, [AX+CX*8+704]
	bswap edx
	mov [AX+CX*8+836], edx
	mov edx, [AX+CX*8+708]
	bswap edx
	mov [AX+CX*8+832], edx
	add ecx, 1
	cmp ecx, 16
	jb 0b
	/* W[16..79] */
1:	movq xmm0, qword ptr [AX+CX*8+832-16]
	SGM xmm1, xmm0, 19, 61, 6
	movq xmm2, qword ptr [AX+CX*8+832-120]
	SGM xmm3, xmm2, 1, 8, 7
	paddq xmm1, xmm3
	movq xmm4, qword ptr [AX+CX*8+832-128]
	paddq xmm1, xmm4
	movq xmm4, qword ptr [AX+CX*8+832-56]
	paddq xmm1, xmm4
	movq qword ptr [AX+CX*8+832], xmm1
	add ecx, 1
	cmp ecx, 80
	jb 1b
	/* V := H */
	xor ecx, ecx
2:	movq xmm0, qword ptr [AX+CX*8]
	movq qword ptr [AX+CX*8+1472], xmm0
	add ecx, 1
	cmp ecx, 8
	jb 2b
	xor ecx, ecx
3:	movq xmm0, qword ptr [AX+1472+32]
	SIG xmm1, xmm0, 14, 18, 41
	movq xmm2, qword ptr [AX+1472+40]
	movq xmm3, qword ptr [AX+1472+48]
	pxor xmm2, xmm3
	pand xmm2, xmm0
	pxor xmm2, xmm3
	paddq xmm1, xmm2
	movq xmm4, qword ptr [AX+1472+56]
	paddq xmm1, xmm4
	movq xmm4, qword ptr [AX+CX*8+64]
	paddq xmm1, xmm4
	movq xmm4, qword ptr [AX+CX*8+832]
	paddq xmm1, xmm4
	movq xmm0, qword ptr [AX+1472]
	SIG xmm2, xmm0, 28, 34, 39
	movq xmm3, qword ptr [AX+1472+8]
	movq xmm4, qword ptr [AX+1472+16]
	movdqa xmm5, xmm0
	pand xmm5, xmm3
	por xmm0, xmm3
	pand xmm0, xmm4
	por xmm0, xmm5
	paddq xmm2, xmm0
	movq xmm3, qword ptr [AX+1472+24]
	paddq xmm3, xmm1
	movq xmm4, qword ptr [AX+1472+48]
	movq qword ptr [AX+1472+56], xmm4
	movq xmm4, qword ptr [AX+1472+40]
	movq qword ptr [AX+1472+48], xmm4
	movq xmm4, qword ptr [AX+1472+32]
	movq qword ptr [AX+1472+40], xmm4
	movq qword ptr [AX+1472+32], xmm3
	movq xmm4, qword ptr [AX+1472+16]
	movq qword ptr [AX+1472+24], xmm4
	movq xmm4, qword ptr [AX+1472+8]
	movq qword ptr [AX+1472+16], xmm4
	movq xmm4, qword ptr [AX+1472]
	movq qword ptr [AX+1472+8], xmm4
	paddq xmm1, xmm2
	movq qword ptr [AX+1472], xmm1
	add ecx, 1
	cmp ecx, 80
	jb 3b
	/* H += V */
	xor ecx, ecx
4:	movq xmm0, qword ptr [AX+CX*8]
	movq xmm1, qword ptr [AX+CX*8+1472]
	paddq xmm0, xmm1
	movq qword ptr [AX+CX*8], xmm0
	add ecx, 1
	cmp ecx, 8
	jb 4b
sha_end:
cpu2_start:
	PB
	mov eax, 1
	cpuid
	mov eax, edx
	OB
cpu2_end:
