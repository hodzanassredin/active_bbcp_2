	.intel_syntax noprefix
#ifdef M64
#define A rax
#define C rcx
#define D rdx
#define B rbx
#define POPC pop rcx
#define POPD pop rdx
#define PUSHB push rbx
#define POPB pop rbx
#else
#define A eax
#define C ecx
#define D edx
#define B ebx
#define POPC pop ecx
#define POPD pop edx
#define PUSHB push ebx
#define POPB pop ebx
#endif
	.text
	.globl ctr_start, ctr_end, gh_start, gh_end, cpu_start, cpu_end
/* CTR: eax=st, (stack) ecx=src, edx=dst. st: 0..239 round keys, 240 bswap-lane3 mask(16), 256 one(16),
   272 counter block (BE, as in GCM), 288 rounds(dword), 292 total bytes (dword) */
ctr_start:
	POPC
	POPD
	PUSHB
	movdqu xmm5, [A+240]
	movdqu xmm6, [A+256]
	movdqu xmm7, [A+272]
	pshufb xmm7, xmm5
	xor ebx, ebx
1:	movdqa xmm0, xmm7
	pshufb xmm0, xmm5
	movdqu xmm1, [A]
	pxor xmm0, xmm1
	movdqu xmm1, [A+16]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+32]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+48]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+64]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+80]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+96]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+112]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+128]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+144]
	aesenc xmm0, xmm1
	cmp dword ptr [A+288], 10
	je 4f
	movdqu xmm1, [A+160]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+176]
	aesenc xmm0, xmm1
	cmp dword ptr [A+288], 12
	je 3f
	movdqu xmm1, [A+192]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+208]
	aesenc xmm0, xmm1
	movdqu xmm1, [A+224]
	jmp 5f
3:	movdqu xmm1, [A+192]
	jmp 5f
4:	movdqu xmm1, [A+160]
5:	aesenclast xmm0, xmm1
	movdqu xmm1, [C+B]
	pxor xmm0, xmm1
	movdqu [D+B], xmm0
	paddd xmm7, xmm6
	add ebx, 16
	cmp ebx, [A+292]
	jb 1b
	pshufb xmm7, xmm5
	movdqu [A+272], xmm7
	POPB
ctr_end:
/* GHASH: eax=st, ecx=data. st: 0 H(BE bytes), 16 Y(BE bytes), 32 bswap mask(16), 48 total bytes (dword) */
gh_start:
	POPC
	PUSHB
	movdqu xmm7, [A+32]
	movdqu xmm1, [A]
	pshufb xmm1, xmm7
	movdqu xmm0, [A+16]
	pshufb xmm0, xmm7
	xor ebx, ebx
1:	movdqu xmm2, [C+B]
	pshufb xmm2, xmm7
	pxor xmm0, xmm2
	movdqa xmm2, xmm0
	pclmulqdq xmm2, xmm1, 0x00
	movdqa xmm3, xmm0
	pclmulqdq xmm3, xmm1, 0x11
	movdqa xmm4, xmm0
	pclmulqdq xmm4, xmm1, 0x10
	movdqa xmm5, xmm0
	pclmulqdq xmm5, xmm1, 0x01
	pxor xmm4, xmm5
	movdqa xmm5, xmm4
	pslldq xmm5, 8
	psrldq xmm4, 8
	pxor xmm2, xmm5
	pxor xmm3, xmm4
	movdqa xmm4, xmm2
	movdqa xmm5, xmm3
	psrld xmm4, 31
	psrld xmm5, 31
	pslld xmm2, 1
	pslld xmm3, 1
	movdqa xmm6, xmm4
	psrldq xmm6, 12
	pslldq xmm5, 4
	pslldq xmm4, 4
	por xmm2, xmm4
	por xmm3, xmm5
	por xmm3, xmm6
	movdqa xmm4, xmm2
	movdqa xmm5, xmm2
	movdqa xmm6, xmm2
	pslld xmm4, 31
	pslld xmm5, 30
	pslld xmm6, 25
	pxor xmm4, xmm5
	pxor xmm4, xmm6
	movdqa xmm5, xmm4
	psrldq xmm5, 4
	pslldq xmm4, 12
	pxor xmm2, xmm4
	movdqa xmm0, xmm2
	movdqa xmm6, xmm2
	movdqa xmm4, xmm2
	psrld xmm0, 1
	psrld xmm6, 2
	psrld xmm4, 7
	pxor xmm0, xmm6
	pxor xmm0, xmm4
	pxor xmm0, xmm5
	pxor xmm0, xmm2
	pxor xmm0, xmm3
	add ebx, 16
	cmp ebx, [A+48]
	jb 1b
	pshufb xmm0, xmm7
	movdqu [A+16], xmm0
	POPB
gh_end:
/* CPUID: leaf 1, result ecx */
cpu_start:
	PUSHB
	mov eax, 1
	cpuid
	mov eax, ecx
	POPB
cpu_end:
