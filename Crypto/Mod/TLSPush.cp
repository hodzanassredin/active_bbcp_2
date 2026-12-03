MODULE CryptoTLSPush;
(** TLS без блокирующего чтения: сторона, которой нужен автомат, сама кладёт принятые шифрованные байты
	(Feed), просит обработать целые записи (Step), забирает расшифрованные данные (ReadPlain), отдаёт
	открытый текст (Write) и забирает шифрованные байты для сокета (Output/Consumed).

	Рукопожатие и записи ведёт тот же CryptoTLS.Connection: транспорт у него — память. ReceiveRecord зовётся,
	только когда запись целиком лежит в очереди, поэтому он не блокируется; приёмник отдаёт читателю не больше
	текущей записи, чтобы читатель не унёс байты следующей. Очереди выделяются по требованию и отпускаются, когда пусты. *)

	IMPORT CryptoTLS, TCP := CryptoAosTCP, Streams := CryptoAosStreams, AO := CryptoAosCompat, SYSTEM;

	CONST
		maxQueue = 4 * 1024 * 1024;	(* потолок очереди шифрованного вывода: дальше Write отказывает *)

	TYPE
		Chars = POINTER TO ARRAY OF SHORTCHAR;

		Session* = POINTER TO RECORD (CryptoTLS.PlainSink)
			tls: CryptoTLS.Connection;
			inq: Chars; inBeg, inEnd: INTEGER;	(* принятое, ещё не разобранное *)
			recLeft: INTEGER;	(* сколько байтов текущей записи ещё не выдано читателю *)
			plq: Chars; plBeg, plEnd: INTEGER;	(* расшифрованное, ещё не прочитанное *)
			outq: Chars; outBeg, outEnd: INTEGER;	(* шифрованный вывод, ещё не ушедший в сокет *)
			dead-, trimmed: BOOLEAN
		END;

		MemRecv = POINTER TO RECORD (Streams.Receiver) s: Session END;
		MemSend = POINTER TO RECORD (Streams.Sender) s: Session END;

	PROCEDURE Need (VAR q: Chars; VAR beg, end: INTEGER; add: INTEGER);
		VAR nq: Chars; n, i: INTEGER;
	BEGIN
		IF q = NIL THEN NEW(q, 1024 + add); beg := 0; end := 0
		ELSIF end + add > LEN(q^) THEN
			IF beg = end THEN beg := 0; end := 0 END;
			IF end + add > LEN(q^) THEN
				IF beg > 0 THEN
					FOR i := 0 TO end - beg - 1 DO q[i] := q[beg + i] END;
					DEC(end, beg); beg := 0
				END;
				IF end + add > LEN(q^) THEN
					n := LEN(q^) * 2;
					WHILE n < end + add DO n := n * 2 END;
					NEW(nq, n);
					FOR i := 0 TO end - 1 DO nq[i] := q[i] END;
					q := nq
				END
			END
		END
	END Need;

	PROCEDURE (s: Session) Plain* (IN data: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE);
		VAR i: INTEGER;
	BEGIN
		Need(s.plq, s.plBeg, s.plEnd, SHORT(len));
		FOR i := 0 TO SHORT(len) - 1 DO s.plq[s.plEnd + i] := data[ofs + i] END;
		INC(s.plEnd, SHORT(len))
	END Plain;

	PROCEDURE (r: MemRecv) Receive (VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER);
		VAR s: Session; n, i: INTEGER;
	BEGIN
		s := r.s; n := s.inEnd - s.inBeg;
		IF (s.recLeft = 0) & (n >= 5) THEN
			s.recLeft := 5 + 256 * (ORD(s.inq[s.inBeg + 3]) MOD 256) + (ORD(s.inq[s.inBeg + 4]) MOD 256)
		END;
		IF n > s.recLeft THEN n := s.recLeft END;
		IF n > size THEN n := SHORT(size) END;
		FOR i := 0 TO n - 1 DO buf[ofs + i] := s.inq[s.inBeg + i] END;
		INC(s.inBeg, n); DEC(s.recLeft, n);
		len := n;
		IF n >= min THEN res := Streams.Ok ELSE res := Streams.EOF END
	END Receive;

	PROCEDURE (w: MemSend) Send (IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER);
		VAR s: Session; i: INTEGER;
	BEGIN
		s := w.s;
		Need(s.outq, s.outBeg, s.outEnd, SHORT(len));
		FOR i := 0 TO SHORT(len) - 1 DO s.outq[s.outEnd + i] := buf[ofs + i] END;
		INC(s.outEnd, SHORT(len));
		res := Streams.Ok
	END Send;

	PROCEDURE NewServer* (ctx: CryptoTLS.Context): Session;
		(** Сессия сервера на контексте ctx (сертификат, ключ, ALPN, виртуальные хосты). *)
		VAR s: Session; tcp: TCP.Connection; r: MemRecv; w: MemSend;
	BEGIN
		NEW(s);
		NEW(tcp); tcp.Init();
		NEW(r); r.s := s; NEW(w); w.s := s;
		tcp.receiver := r; tcp.sender := w; tcp.state := TCP.Established;
		s.tls := CryptoTLS.GetPushConnection(s);
		s.tls.SetContext(ctx);
		s.tls.SetConnection(tcp);
		RETURN s
	END NewServer;

	PROCEDURE NewClient* (ctx: CryptoTLS.Context; IN name: ARRAY OF SHORTCHAR): Session;
		(** Сессия клиента: ClientHello уже в очереди вывода; name — для SNI и проверки сертификата. *)
		VAR s: Session;
	BEGIN
		s := NewServer(ctx);
		s.tls.StartPushClient(name);
		RETURN s
	END NewClient;

	PROCEDURE (s: Session) Feed* (IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Принятые из сокета шифрованные байты. *)
		VAR i: INTEGER;
	BEGIN
		IF s.dead THEN RETURN END;
		Need(s.inq, s.inBeg, s.inEnd, len);
		FOR i := 0 TO len - 1 DO s.inq[s.inEnd + i] := SHORT(CHR(b[beg + i] MOD 256)) END;
		INC(s.inEnd, len)
	END Feed;

	PROCEDURE (s: Session) Step* (), NEW;
		(** Разобрать все целые записи очереди: рукопожатие идёт само, данные — в очередь открытого текста. *)
		VAR need: INTEGER;
	BEGIN
		WHILE ~s.dead & (s.inEnd - s.inBeg >= 5) & (s.plEnd - s.plBeg < 32768) DO
			need := 5 + 256 * (ORD(s.inq[s.inBeg + 3]) MOD 256) + (ORD(s.inq[s.inBeg + 4]) MOD 256);
			IF s.inEnd - s.inBeg < need THEN
				IF need > 18432 + 5 THEN s.dead := TRUE END;
				RETURN
			END;
			s.tls.ProcessRecord();
			IF s.tls.State() = TCP.Closed THEN s.dead := TRUE END
		END;
		IF ~s.trimmed & ~s.dead & (s.tls.State() = TCP.Established) THEN s.trimmed := TRUE; s.tls.TrimHandshake() END;
		IF s.inBeg = s.inEnd THEN s.inq := NIL; s.inBeg := 0; s.inEnd := 0 END
	END Step;

	PROCEDURE (s: Session) PlainAvailable* (): INTEGER, NEW;
	BEGIN
		RETURN s.plEnd - s.plBeg
	END PlainAvailable;

	PROCEDURE (s: Session) ReadPlain* (VAR b: ARRAY OF BYTE; beg, len: INTEGER; OUT n: INTEGER), NEW;
		(** Расшифрованные данные; 0, если их нет. *)
		VAR i: INTEGER;
	BEGIN
		n := s.plEnd - s.plBeg; IF n > len THEN n := len END;
		FOR i := 0 TO n - 1 DO b[beg + i] := SYSTEM.VAL(BYTE, ORD(s.plq[s.plBeg + i]) MOD 256) END;
		INC(s.plBeg, n);
		IF s.plBeg >= s.plEnd THEN s.plq := NIL; s.plBeg := 0; s.plEnd := 0 END
	END ReadPlain;

	PROCEDURE (s: Session) Established* (): BOOLEAN, NEW;
	BEGIN
		RETURN ~s.dead & (s.tls.State() = TCP.Established)
	END Established;

	PROCEDURE (s: Session) Write* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN, NEW;
		(** Открытый текст на отправку: шифруется в очередь вывода. FALSE — сессия не готова или очередь переполнена. *)
		VAR buf: ARRAY 8192 OF SHORTCHAR; k, i: INTEGER; res: INTEGER;
	BEGIN
		IF s.dead OR (s.tls.State() # TCP.Established) OR (s.outEnd - s.outBeg > maxQueue) THEN RETURN FALSE END;
		WHILE len > 0 DO
			k := len; IF k > LEN(buf) THEN k := LEN(buf) END;
			FOR i := 0 TO k - 1 DO buf[i] := SHORT(CHR(b[beg + i] MOD 256)) END;
			s.tls.Send(buf, 0, k, TRUE, res);
			INC(beg, k); DEC(len, k)
		END;
		RETURN TRUE
	END Write;

	PROCEDURE (s: Session) Pending* (): INTEGER, NEW;
		(** Сколько шифрованных байтов ждёт отправки в сокет. *)
	BEGIN
		RETURN s.outEnd - s.outBeg
	END Pending;

	PROCEDURE (s: Session) Output* (VAR b: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER), NEW;
		(** Копия ждущих отправки байтов (не больше max); отправленное подтверждается Consumed. *)
		VAR i: INTEGER;
	BEGIN
		n := s.outEnd - s.outBeg; IF n > max THEN n := max END;
		FOR i := 0 TO n - 1 DO b[beg + i] := SYSTEM.VAL(BYTE, ORD(s.outq[s.outBeg + i]) MOD 256) END
	END Output;

	PROCEDURE (s: Session) Consumed* (n: INTEGER), NEW;
	BEGIN
		INC(s.outBeg, n);
		IF s.outBeg >= s.outEnd THEN s.outq := NIL; s.outBeg := 0; s.outEnd := 0 END
	END Consumed;

	PROCEDURE (s: Session) Alpn* (OUT proto: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		s.tls.NegotiatedAlpn(proto)
	END Alpn;

END CryptoTLSPush.
