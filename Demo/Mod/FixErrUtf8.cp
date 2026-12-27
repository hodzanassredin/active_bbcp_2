MODULE DemoFixErrUtf8;
(** Проверка: журнал ошибок LinKernel (ErrString — stdout консоли, им же печатается
	отчёт о трапе) выводит не-ASCII символы в UTF-8. Было: SHORT(str[i]) — младший
	байт, русские имена модулей и строки в отчёте превращались в мусор.
	Do запускает эту же консоль (/proc/self/exe) дочерним процессом с командой
	DemoFixErrUtf8.Trap; Trap падает с локальной строкой "Тест" и именем процедуры
	TrapТест (имя в стеке отчёта). Вывод ребёнка ищем в UTF-8. Ожидается "ok". *)

IMPORT SYSTEM, LinLibc, Log;

PROCEDURE TrapТест (VAR s: ARRAY OF CHAR);
BEGIN
	s := "Тест"; HALT(77)
END TrapТест;

PROCEDURE Trap*;
	VAR s: ARRAY 8 OF CHAR;
BEGIN
	TrapТест(s)
END Trap;

PROCEDURE Find (IN buf, pat: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
	VAR i, j: INTEGER;
BEGIN
	i := 0;
	LOOP
		IF i >= len THEN RETURN FALSE END;
		j := 0;
		WHILE (pat[j] # 0X) & (i + j < len) & (buf[i + j] = pat[j]) DO INC(j) END;
		IF pat[j] = 0X THEN RETURN TRUE END;
		INC(i)
	END
END Find;

PROCEDURE Do*;
	VAR exe: ARRAY 1024 OF SHORTCHAR; cmd: ARRAY 1200 OF SHORTCHAR;
		buf: ARRAY 65536 OF SHORTCHAR; pat: ARRAY 16 OF SHORTCHAR;
		f: LinLibc.PtrFILE; n, len, res: INTEGER; r: LinLibc.size_t;
BEGIN
	r := LinLibc.readlink("/proc/self/exe", SYSTEM.VAL(LinLibc.PtrSTR, SYSTEM.ADR(exe)), LEN(exe) - 1);
	n := SHORT(r);
	IF n <= 0 THEN Log.String("FAILED: readlink /proc/self/exe"); Log.Ln; RETURN END;
	exe[n] := 0X;
	cmd := "echo DemoFixErrUtf8.Trap | '" + exe + "' 2>&1";
	f := LinLibc.popen(SYSTEM.VAL(LinLibc.PtrSTR, SYSTEM.ADR(cmd)), "r");
	IF f = 0 THEN Log.String("FAILED: popen"); Log.Ln; RETURN END;
	len := 0;
	REPEAT
		r := LinLibc.fread(SYSTEM.ADR(buf[len]), 1, LEN(buf) - 1 - len, f);
		len := len + SHORT(r)
	UNTIL (r <= 0) OR (len >= LEN(buf) - 1);
	res := LinLibc.pclose(f);
	(* "Тест" в UTF-8: D0 A2 D0 B5 D1 81 D1 82 *)
	pat[0] := 0D0X; pat[1] := 0A2X; pat[2] := 0D0X; pat[3] := 0B5X;
	pat[4] := 0D1X; pat[5] := 81X; pat[6] := 0D1X; pat[7] := 82X; pat[8] := 0X;
	IF ~Find(buf, "HALT", len) & ~Find(buf, "77", len) THEN
		Log.String("FAILED: child printed no trap, bytes "); Log.Int(len)
	ELSIF Find(buf, pat, len) THEN Log.String("UTF-8 in trap output: ok")
	ELSE Log.String("FAILED: no UTF-8 'Тест' in trap output (bytes "); Log.Int(len); Log.String(")")
	END;
	Log.Ln
END Do;

END DemoFixErrUtf8.
