MODULE DemoFixTcpBytes;
(** Проверка: CommTCP Stream.ReadBytes с beg + len, переносящимся через MAX(INTEGER), даёт трап 22
	(предусловие), а не recv за конец массива.
	Соединение 127.0.0.1; сервер шлёт 64 байта. Клиент читает ReadBytes(r.x, 1, MAX(INTEGER), n)
	в поле x из 16 байт, за ним — сторож из 64 нулевых байт; вызов внутри Kernel.Try.
	Ожидается Kernel.err = 22, сторож цел: "ReadBytes wrap: ok". На снимке трапа нет: recv пишет
	пришедшие байты за x, в сторож. *)

IMPORT SYSTEM, CommStreams, Kernel, Log;

CONST adr = "127.0.0.1:47813";

TYPE Rec = RECORD x: ARRAY 16 OF BYTE; guard: ARRAY 64 OF BYTE END;

VAR c: CommStreams.Stream; rec: Rec; got: INTEGER;

PROCEDURE Pause (ms: INTEGER);
	VAR t: LONGINT;
BEGIN
	t := Kernel.Time() + ms;
	WHILE Kernel.Time() < t DO END
END Pause;

PROCEDURE Read (a, b, d: SYSTEM.ADDRESS);
BEGIN
	c.ReadBytes(rec.x, 1, MAX(INTEGER), got)
END Read;

PROCEDURE Do*;
	VAR l: CommStreams.Listener; s: CommStreams.Stream; res, written, i, n: INTEGER;
		buf: ARRAY 64 OF BYTE;
BEGIN
	CommStreams.NewListener("CommTCP", adr, l, res);
	IF l = NIL THEN Log.String("cannot listen, res = "); Log.Int(res); Log.Ln; RETURN END;
	CommStreams.NewStream("CommTCP", "", adr, c, res);
	IF c = NIL THEN Log.String("cannot connect, res = "); Log.Int(res); Log.Ln; l.Close; RETURN END;
	i := 0;
	REPEAT Pause(10); l.Accept(s); INC(i) UNTIL (s # NIL) OR (i = 300);
	IF s = NIL THEN Log.String("no connection accepted"); Log.Ln; c.Close; l.Close; RETURN END;
	FOR i := 0 TO LEN(buf) - 1 DO buf[i] := 1 END;
	s.WriteBytes(buf, 0, LEN(buf), written); Pause(50);
	n := Kernel.trapCount; got := -1;
	Kernel.Try(Read, 0, 0, 0);
	i := 0; WHILE (i < LEN(rec.guard)) & (rec.guard[i] = 0) DO INC(i) END;
	Log.String("ReadBytes(x, 1, MAX(INTEGER)): trap ");
	IF Kernel.trapCount = n THEN Log.String("none, read = "); Log.Int(got) ELSE Log.Int(Kernel.err) END;
	Log.String(", guard "); IF i = LEN(rec.guard) THEN Log.String("intact") ELSE Log.String("overwritten") END; Log.Ln;
	IF (Kernel.trapCount > n) & (Kernel.err = 22) & (i = LEN(rec.guard)) THEN Log.String("ReadBytes wrap: ok")
	ELSE Log.String("ReadBytes wrap: FAILED")
	END;
	Log.Ln;
	s.Close; c.Close; l.Close
END Do;

END DemoFixTcpBytes.
