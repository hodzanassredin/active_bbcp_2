MODULE DemoFixFilesBytes;
(** Проверка: Files.Reader.ReadBytes и Writer.WriteBytes с beg + len, переносящимся через
	MAX(INTEGER), дают трап 23 (предусловие), а не копируют за конец массива.
	x — поле записи из 16 байт, за ним — сторож из 64 нулевых байт. Вызов ReadBytes(r.x, 1,
	MAX(INTEGER)) идёт внутри Kernel.Try; ожидается трап с Kernel.err = 23, сторож цел.
	То же для WriteBytes(r.x, 1, MAX(INTEGER)). Ожидается "ReadBytes/WriteBytes wrap: ok".
	На снимке ASSERT(beg + len <= LEN(x), 23) проходит (сумма отрицательна) и SYSTEM.MOVE
	пишет данные файла поверх сторожа и кадра стека — процесс гибнет трапом с разрушенным стеком. *)

IMPORT SYSTEM, Kernel, Files, Log;

TYPE Rec = RECORD x: ARRAY 16 OF BYTE; guard: ARRAY 64 OF BYTE END;

VAR f: Files.File; rec: Rec;

PROCEDURE Read (a, b, c: SYSTEM.ADDRESS);
	VAR rd: Files.Reader;
BEGIN
	rd := f.NewReader(NIL); rd.SetPos(0); rd.ReadBytes(rec.x, 1, MAX(INTEGER))
END Read;

PROCEDURE Write (a, b, c: SYSTEM.ADDRESS);
	VAR w: Files.Writer;
BEGIN
	w := f.NewWriter(NIL); w.SetPos(0); w.WriteBytes(rec.x, 1, MAX(INTEGER))
END Write;

PROCEDURE Check (h: Kernel.TryHandler; IN name: ARRAY OF CHAR): BOOLEAN;
	VAR n, i: INTEGER;
BEGIN
	n := Kernel.trapCount;
	Kernel.Try(h, 0, 0, 0);
	i := 0; WHILE (i < LEN(rec.guard)) & (rec.guard[i] = 0) DO INC(i) END;
	Log.String(name); Log.String(": trap "); IF Kernel.trapCount = n THEN Log.String("none") ELSE Log.Int(Kernel.err) END;
	Log.String(", guard "); IF i = LEN(rec.guard) THEN Log.String("intact") ELSE Log.String("overwritten") END; Log.Ln;
	RETURN (Kernel.trapCount > n) & (Kernel.err = 23) & (i = LEN(rec.guard))
END Check;

PROCEDURE Do*;
	VAR w: Files.Writer; i: INTEGER; ok: BOOLEAN;
BEGIN
	f := Files.dir.Temp(); w := f.NewWriter(NIL);
	FOR i := 0 TO 99 DO w.WriteByte(7) END;
	ok := Check(Read, "ReadBytes(x, 1, MAX(INTEGER))");
	ok := Check(Write, "WriteBytes(x, 1, MAX(INTEGER))") & ok;
	IF ok THEN Log.String("ReadBytes/WriteBytes wrap: ok") ELSE Log.String("ReadBytes/WriteBytes wrap: FAILED") END;
	Log.Ln
END Do;

END DemoFixFilesBytes.
