MODULE DemoFixTrapSig;
(** Проверка: заголовок отчёта о трапе называет сигнал. Глобальная sig в LinKernel
	не присваивалась (параметр HandleTrap с тем же именем её заслонял), и
	PrintHeaderInfo не печатал ничего. Вывод журнала ошибок LinKernel
	перехватывается через SetErr; трап SIGSEGV (разыменование NIL) ловит Kernel.Try.
	Ожидается "ok". *)

IMPORT SYSTEM, Kernel, LinKernel, Log;

TYPE
	P = POINTER TO RECORD x: INTEGER END;

VAR
	buf: ARRAY 4096 OF CHAR;
	len: INTEGER;
	p: P;

PROCEDURE Str (IN s: ARRAY OF CHAR);
	VAR i: INTEGER;
BEGIN
	i := 0;
	WHILE (s[i] # 0X) & (len < LEN(buf) - 1) DO buf[len] := s[i]; INC(len); INC(i) END;
	buf[len] := 0X
END Str;

PROCEDURE Ln;
BEGIN Str(" ")
END Ln;

PROCEDURE Handler (a, b, c: SYSTEM.ADDRESS);
BEGIN
	p.x := 1	(* p = NIL: SIGSEGV *)
END Handler;

PROCEDURE Do*;
	VAR i: INTEGER;
BEGIN
	len := 0; buf := "";
	LinKernel.SetErr(Str, Ln);
	Kernel.Try(Handler, 0, 0, 0);
	Kernel.Try(Handler, 0, 0, 0);	(* второй трап: значение sig не от предыдущего прогона *)
	i := 0;
	WHILE (i < len) & ((buf[i] # "S") OR (buf[i + 1] # "I") OR (buf[i + 2] # "G") OR (buf[i + 3] # "S")
		OR (buf[i + 4] # "E") OR (buf[i + 5] # "G") OR (buf[i + 6] # "V")) DO INC(i) END;
	IF i < len THEN Log.String("SIGSEGV in trap header: ok")
	ELSE Log.String("FAILED: no SIGSEGV in trap header, err log: "); Log.String(buf$)
	END;
	Log.Ln
END Do;

END DemoFixTrapSig.
