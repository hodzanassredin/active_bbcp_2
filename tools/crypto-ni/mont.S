	.intel_syntax noprefix
#ifdef M64
#define B rbx
#define PUSHA push rax
#define SIX rsi
#define DIX rdi
#define BPX rbp
#define POPB pop rbx
#define PUSHB push rbx
#define PUSHSI push rsi
#define POPSI pop rsi
#define PUSHDI push rdi
#define POPDI pop rdi
#define PUSHBP push rbp
#define POPBP pop rbp
#else
#define B ebx
#define PUSHA push eax
#define SIX esi
#define DIX edi
#define BPX ebp
#define POPB pop ebx
#define PUSHB push ebx
#define PUSHSI push esi
#define POPSI pop esi
#define PUSHDI push edi
#define POPDI pop edi
#define PUSHBP push ebp
#define POPBP pop ebp
#endif
	.text
	.globl mont_start, mont_end
/* eax = ws. ws (dword): 0 n, 1 n0, 2..13 p, 14..25 a, 26..37 b, 38..62 t (2n+1), 63 u.
   t := a*b + u*p, u_i = t[i]*n0: t[0..n-1] = 0, результат t[n..2n]. Числа по 32 бита без знака. */
mont_start:
	PUSHB
	PUSHSI
	PUSHDI
	PUSHBP
	PUSHA
	POPB
	/* t[0..2n] := 0 */
	xor edi, edi
	mov ecx, [B]
	add ecx, ecx
0:	mov dword ptr [B+DIX*4+152], 0
	add edi, 1
	cmp edi, ecx
	jbe 0b
	/* t += a*b */
	xor esi, esi
1:	xor ecx, ecx
	xor edi, edi
2:	mov eax, [B+SIX*4+56]
	mul dword ptr [B+DIX*4+104]
	lea ebp, [SIX+DIX]
	add eax, ecx
	adc edx, 0
	add eax, [B+BPX*4+152]
	adc edx, 0
	mov [B+BPX*4+152], eax
	mov ecx, edx
	add edi, 1
	cmp edi, [B]
	jb 2b
	lea ebp, [SIX+DIX]
	mov [B+BPX*4+152], ecx
	add esi, 1
	cmp esi, [B]
	jb 1b
	/* reduction */
	xor esi, esi
3:	mov eax, [B+SIX*4+152]
	imul eax, [B+4]
	mov [B+252], eax
	xor ecx, ecx
	xor edi, edi
4:	mov eax, [B+252]
	mul dword ptr [B+DIX*4+8]
	lea ebp, [SIX+DIX]
	add eax, ecx
	adc edx, 0
	add eax, [B+BPX*4+152]
	adc edx, 0
	mov [B+BPX*4+152], eax
	mov ecx, edx
	add edi, 1
	cmp edi, [B]
	jb 4b
	lea ebp, [SIX+DIX]
	mov edi, [B]
	add edi, edi
5:	add [B+BPX*4+152], ecx
	mov ecx, 0
	adc ecx, 0
	add ebp, 1
	cmp ebp, edi
	jbe 5b
	add esi, 1
	cmp esi, [B]
	jb 3b
	POPBP
	POPDI
	POPSI
	POPB
mont_end:
