MODULE DemoFixV24Bytes;
(** Проверка: CommV24.SendBytes с отрицательным beg или с beg + len, переносящимся через
	MAX(INTEGER), даёт трап 22 (предусловие), а не write по адресу вне массива.
	Соединение — ведущий псевдотерминал /dev/ptmx, неблокирующий. Вызовы идут внутри Kernel.Try;
	ожидается Kernel.err = 22 у SendBytes(x, -16, 16) и у SendBytes(x, MAX(INTEGER), 1).
	Ожидается "SendBytes bounds: ok". На снимке трапа нет: write уходит по ADR(x) - 16 или
	ADR(x) + MAX(INTEGER). *)

IMPORT SYSTEM, Kernel, CommV24, Log;

VAR c: CommV24.Connection; x: ARRAY 16 OF BYTE;

PROCEDURE Neg (a, b, d: SYSTEM.ADDRESS);
BEGIN
	CommV24.SendBytes(c, x, -16, 16)
END Neg;

PROCEDURE Wrap (a, b, d: SYSTEM.ADDRESS);
BEGIN
	CommV24.SendBytes(c, x, MAX(INTEGER), 1)
END Wrap;

PROCEDURE Check (h: Kernel.TryHandler; IN name: ARRAY OF CHAR): BOOLEAN;
	VAR n: INTEGER;
BEGIN
	n := Kernel.trapCount;
	Kernel.Try(h, 0, 0, 0);
	Log.String(name); Log.String(": trap ");
	IF Kernel.trapCount = n THEN Log.String("none") ELSE Log.Int(Kernel.err) END; Log.Ln;
	RETURN (Kernel.trapCount > n) & (Kernel.err = 22)
END Check;

PROCEDURE Do*;
	VAR ok: BOOLEAN;
BEGIN
	CommV24.Open("/dev/ptmx", 9600, {CommV24.nonblocking}, c);
	IF c = NIL THEN Log.String("cannot open /dev/ptmx"); Log.Ln; RETURN END;
	ok := Check(Neg, "SendBytes(x, -16, 16)");
	ok := Check(Wrap, "SendBytes(x, MAX(INTEGER), 1)") & ok;
	CommV24.Close(c);
	IF ok THEN Log.String("SendBytes bounds: ok") ELSE Log.String("SendBytes bounds: FAILED") END;
	Log.Ln
END Do;

END DemoFixV24Bytes.
