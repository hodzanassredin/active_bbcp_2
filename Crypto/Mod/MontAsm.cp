MODULE CryptoMontAsm;
(** Ядро умножения Монтгомери по 32-битным разрядам машинным кодом (mul/adc): t := a*b + u*p, u_i = t[i]*n0.
	Байты одни на i386 и amd64 (tools/crypto-ni/mont.S, сверка as --32 и --64; регистры eax, ebx, ecx, edx, esi, edi, ebp
	сохраняются или свободны). Время не зависит от значений: циклы по n, перенос без ветвлений. Рабочее состояние —
	локальный массив вызывающего (нитебезопасно). *)

	IMPORT S := SYSTEM;

	CONST MaxLimbs = 12;

	PROCEDURE [code] Run (ws: S.ADDRESS)
		053H, 056H, 057H, 055H, 050H, 05BH, 031H, 0FFH, 08BH, 00BH, 001H, 0C9H,
		0C7H, 084H, 0BBH, 098H, 000H, 000H, 000H, 000H, 000H, 000H, 000H, 083H,
		0C7H, 001H, 039H, 0CFH, 076H, 0EEH, 031H, 0F6H, 031H, 0C9H, 031H, 0FFH,
		08BH, 044H, 0B3H, 038H, 0F7H, 064H, 0BBH, 068H, 08DH, 02CH, 03EH, 001H,
		0C8H, 083H, 0D2H, 000H, 003H, 084H, 0ABH, 098H, 000H, 000H, 000H, 083H,
		0D2H, 000H, 089H, 084H, 0ABH, 098H, 000H, 000H, 000H, 089H, 0D1H, 083H,
		0C7H, 001H, 03BH, 03BH, 072H, 0D6H, 08DH, 02CH, 03EH, 089H, 08CH, 0ABH,
		098H, 000H, 000H, 000H, 083H, 0C6H, 001H, 03BH, 033H, 072H, 0C1H, 031H,
		0F6H, 08BH, 084H, 0B3H, 098H, 000H, 000H, 000H, 00FH, 0AFH, 043H, 004H,
		089H, 083H, 0FCH, 000H, 000H, 000H, 031H, 0C9H, 031H, 0FFH, 08BH, 083H,
		0FCH, 000H, 000H, 000H, 0F7H, 064H, 0BBH, 008H, 08DH, 02CH, 03EH, 001H,
		0C8H, 083H, 0D2H, 000H, 003H, 084H, 0ABH, 098H, 000H, 000H, 000H, 083H,
		0D2H, 000H, 089H, 084H, 0ABH, 098H, 000H, 000H, 000H, 089H, 0D1H, 083H,
		0C7H, 001H, 03BH, 03BH, 072H, 0D4H, 08DH, 02CH, 03EH, 08BH, 03BH, 001H,
		0FFH, 001H, 08CH, 0ABH, 098H, 000H, 000H, 000H, 0B9H, 000H, 000H, 000H,
		000H, 083H, 0D1H, 000H, 083H, 0C5H, 001H, 039H, 0FDH, 076H, 0EAH, 083H,
		0C6H, 001H, 03BH, 033H, 072H, 09BH, 05DH, 05FH, 05EH, 05BH;

	(** t[0..2n] := a*b + u*p так, что t[0..n-1] = 0; результат a*b/R — в t[n..2n]. n0 = -p^(-1) mod 2^32. *)
	PROCEDURE Core* (n, n0: INTEGER; IN a, b, p: ARRAY OF INTEGER; VAR t: ARRAY OF INTEGER);
		VAR ws: ARRAY 64 OF INTEGER; i: INTEGER;
	BEGIN
		ASSERT((n >= 1) & (n <= MaxLimbs), 20);
		ws[0] := n; ws[1] := n0;
		FOR i := 0 TO n - 1 DO ws[2 + i] := p[i]; ws[14 + i] := a[i]; ws[26 + i] := b[i] END;
		Run(S.ADR(ws[0]));
		FOR i := 0 TO 2 * n DO t[i] := ws[38 + i] END
	END Core;

END CryptoMontAsm.
