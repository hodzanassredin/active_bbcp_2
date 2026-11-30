MODULE DemoFixTcpWrite;
(** Проверка: запись в соединение, закрытое другой стороной, закрывает поток.
	Сервер принимает соединение, пишет клиенту несколько байт и закрывает сокет.
	Клиент эти байты не читает и пишет сам: первый send проходит (в ответ придёт
	RST), следующие получают EPIPE или ECONNRESET.
	Ожидается "write to closed peer: ok, stream closed after N writes".
	Исходный CommTCP на ошибке send возвращает written = 0 и сокет не закрывает,
	а IsConnected видит непрочитанные байты и отвечает TRUE: цикл «пока
	соединено — пиши» не кончается никогда. *)

IMPORT CommStreams, Kernel, Log;

CONST
	adr = "127.0.0.1:47811";
	maxWrites = 200;

PROCEDURE Pause (ms: INTEGER);
	VAR t: LONGINT;
BEGIN
	t := Kernel.Time() + ms;
	WHILE Kernel.Time() < t DO END
END Pause;

PROCEDURE Do*;
	VAR l: CommStreams.Listener; c, s: CommStreams.Stream; res, n, written, i: INTEGER;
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
	s.WriteBytes(buf, 0, LEN(buf), written);	(* клиент их не прочитает *)
	Pause(50); s.Close; Pause(50);
	n := 0;
	WHILE c.IsConnected() & (n < maxWrites) DO
		c.WriteBytes(buf, 0, LEN(buf), written); INC(n); Pause(5)
	END;
	IF c.IsConnected() THEN
		Log.String("write to closed peer: FAILED, still connected after "); Log.Int(n); Log.String(" writes");
		c.Close
	ELSE
		Log.String("write to closed peer: ok, stream closed after "); Log.Int(n); Log.String(" writes")
	END;
	Log.Ln;
	l.Close
END Do;

END DemoFixTcpWrite.
