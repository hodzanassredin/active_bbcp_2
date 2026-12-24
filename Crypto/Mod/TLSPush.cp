MODULE CryptoTLSPush;
(** TLS без блокирующего чтения: сторона, которой нужен автомат, сама кладёт принятые шифрованные байты
	(Feed), просит обработать целые записи (Step), забирает расшифрованные данные (ReadPlain), отдаёт
	открытый текст (Write) и забирает шифрованные байты для сокета (Output/Consumed).

	Рукопожатие и записи ведёт тот же CryptoTLS.Connection: транспорт у него — память. ReceiveRecord зовётся,
	только когда запись целиком лежит в очереди, поэтому он не блокируется; приёмник отдаёт читателю не больше
	текущей записи, чтобы читатель не унёс байты следующей. Очереди выделяются по требованию и отпускаются, когда пусты;
	после Keep пустые очереди остаются за сессией, и рабочий обмен идёт без выделений (ActorVTls, ADR 0100). *)

	IMPORT CryptoTLS, TCP := CryptoAosTCP, Streams := CryptoAosStreams, AO := CryptoAosCompat, X509 := CryptoX509, SYSTEM;

	(* Копирование между очередями и массивами — SYSTEM.MOVE (байты одного размера), не по байту. *)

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
			dead-, trimmed, keep: BOOLEAN;
			earlyLeft: INTEGER;	(* сколько байтов очереди открытого текста пришло ранними данными (0-RTT): они в начале очереди *)
			readEarly: BOOLEAN	(* последний ReadPlain вернул и ранние байты *)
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
					SYSTEM.MOVE(SYSTEM.ADR(q[beg]), SYSTEM.ADR(q[0]), end - beg);
					DEC(end, beg); beg := 0
				END;
				IF end + add > LEN(q^) THEN
					n := LEN(q^) * 2;
					WHILE n < end + add DO n := n * 2 END;
					NEW(nq, n);
					IF end > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(q[0]), SYSTEM.ADR(nq[0]), end) END;
					q := nq
				END
			END
		END
	END Need;

	PROCEDURE (s: Session) Plain* (IN data: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE);
		VAR i: INTEGER;
	BEGIN
		ASSERT((ofs >= 0) & (len >= 0) & (len <= LEN(data) - ofs), 20);
		Need(s.plq, s.plBeg, s.plEnd, SHORT(len));
		IF len > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(data[ofs]), SYSTEM.ADR(s.plq[s.plEnd]), len) END;
		INC(s.plEnd, SHORT(len));
		IF s.tls.InEarlyData() THEN INC(s.earlyLeft, SHORT(len)) END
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
		IF n > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(s.inq[s.inBeg]), SYSTEM.ADR(buf[ofs]), n) END;
		INC(s.inBeg, n); DEC(s.recLeft, n);
		len := n;
		IF n >= min THEN res := Streams.Ok ELSE res := Streams.EOF END
	END Receive;

	PROCEDURE (w: MemSend) Send (IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER);
		VAR s: Session; i: INTEGER;
	BEGIN
		s := w.s;
		Need(s.outq, s.outBeg, s.outEnd, SHORT(len));
		IF len > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(buf[ofs]), SYSTEM.ADR(s.outq[s.outEnd]), len) END;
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

	PROCEDURE NewClientEarly* (ctx: CryptoTLS.Context; IN name: ARRAY OF SHORTCHAR; IN data: ARRAY OF BYTE; beg, len: INTEGER): Session;
		(** Клиент с ранними данными (0-RTT): если в кэше контекста есть тикет, разрешающий их, данные уходят сразу за
			ClientHello; иначе (и при отказе сервера) — обычным путём сразу после рукопожатия. Ранние данные можно переиграть. *)
		VAR s: Session; tmp: Chars; i: INTEGER;
	BEGIN
		s := NewServer(ctx);
		NEW(tmp, len + 1);
		FOR i := 0 TO len - 1 DO tmp[i] := SHORT(CHR(data[beg + i] MOD 256)) END;
		s.tls.SetEarlyData(tmp^, len);
		s.tls.StartPushClient(name);
		RETURN s
	END NewClientEarly;

	PROCEDURE (s: Session) ReadWasEarly* (): BOOLEAN, NEW;
	(** Последний ReadPlain вернул байты, пришедшие ранними данными (0-RTT): их можно переиграть (RFC 8446, 8.1). *)
	BEGIN
		RETURN s.readEarly
	END ReadWasEarly;

	PROCEDURE (s: Session) Resumed* (): BOOLEAN, NEW;
	(** Соединение возобновлено по тикету (без сертификатов). *)
	BEGIN
		RETURN s.tls.Resumed()
	END Resumed;

	PROCEDURE (s: Session) EarlyAccepted* (): BOOLEAN, NEW;
	(** Ранние данные приняты сервером. *)
	BEGIN
		RETURN s.tls.EarlyDataAccepted()
	END EarlyAccepted;

	PROCEDURE (s: Session) InEarly* (): BOOLEAN, NEW;
	(** Сервер: сейчас читаются ранние данные; всё, что пришло в этом состоянии, можно переиграть. *)
	BEGIN
		RETURN s.tls.InEarlyData()
	END InEarly;

	PROCEDURE (s: Session) Feed* (IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Принятые из сокета шифрованные байты. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);
		IF s.dead THEN RETURN END;
		Need(s.inq, s.inBeg, s.inEnd, len);
		IF len > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(b[beg]), SYSTEM.ADR(s.inq[s.inEnd]), len) END;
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
		IF s.inBeg = s.inEnd THEN
			IF ~s.keep THEN s.inq := NIL END;
			s.inBeg := 0; s.inEnd := 0
		END
	END Step;

	PROCEDURE (s: Session) PlainAvailable* (): INTEGER, NEW;
	BEGIN
		RETURN s.plEnd - s.plBeg
	END PlainAvailable;

	PROCEDURE (s: Session) ReadPlain* (VAR b: ARRAY OF BYTE; beg, len: INTEGER; OUT n: INTEGER), NEW;
		(** Расшифрованные данные; 0, если их нет. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);
		n := s.plEnd - s.plBeg; IF n > len THEN n := len END;
		IF n > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(s.plq[s.plBeg]), SYSTEM.ADR(b[beg]), n) END;
		INC(s.plBeg, n);
		s.readEarly := (n > 0) & (s.earlyLeft > 0);
		IF n >= s.earlyLeft THEN s.earlyLeft := 0 ELSE DEC(s.earlyLeft, n) END;
		IF s.plBeg >= s.plEnd THEN
			IF ~s.keep THEN s.plq := NIL END;
			s.plBeg := 0; s.plEnd := 0
		END
	END ReadPlain;

	PROCEDURE (s: Session) Established* (): BOOLEAN, NEW;
	BEGIN
		RETURN ~s.dead & (s.tls.State() = TCP.Established)
	END Established;

	PROCEDURE (s: Session) CanWrite* (): BOOLEAN, NEW;
	(** Write принимает данные: рукопожатие завершено либо сервер принял ранние данные и ответ можно слать до клиентского Finished. *)
	BEGIN
		RETURN ~s.dead & s.tls.CanSend()
	END CanWrite;

	PROCEDURE (s: Session) Write* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN, NEW;
		(** Открытый текст на отправку: шифруется в очередь вывода. FALSE — сессия не готова или очередь переполнена. *)
		VAR buf: ARRAY 8192 OF SHORTCHAR; k, i: INTEGER; res: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);
		IF s.dead OR ~s.tls.CanSend() OR (s.outEnd - s.outBeg > maxQueue) THEN RETURN FALSE END;
		WHILE len > 0 DO
			k := len; IF k > LEN(buf) THEN k := LEN(buf) END;
			SYSTEM.MOVE(SYSTEM.ADR(b[beg]), SYSTEM.ADR(buf[0]), k);
			s.tls.Send(buf, 0, k, TRUE, res);
			INC(beg, k); DEC(len, k)
		END;
		RETURN TRUE
	END Write;

	PROCEDURE (s: Session) CloseNotify* (), NEW;
		(** Конец записи сеанса: предупреждение close_notify (RFC 8446, 6.1) в очередь вывода; сессия дальше не принимает и не
			пишет. Повторный вызов ничего не делает. Очередь вывода (Output/Consumed) отдаётся и после. *)
	BEGIN
		IF ~s.dead THEN s.tls.Close; s.dead := TRUE END
	END CloseNotify;

	PROCEDURE (s: Session) PeerClosed* (): BOOLEAN, NEW;
		(** Собеседник прислал close_notify: данные кончились честно, а не оборваны. *)
	BEGIN
		RETURN s.tls.PeerClosed()
	END PeerClosed;

	PROCEDURE (s: Session) Pending* (): INTEGER, NEW;
		(** Сколько шифрованных байтов ждёт отправки в сокет. *)
	BEGIN
		RETURN s.outEnd - s.outBeg
	END Pending;

	PROCEDURE (s: Session) Output* (VAR b: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER), NEW;
		(** Копия ждущих отправки байтов (не больше max); отправленное подтверждается Consumed. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (max >= 0) & (max <= LEN(b) - beg), 20);
		n := s.outEnd - s.outBeg; IF n > max THEN n := max END;
		IF n > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(s.outq[s.outBeg]), SYSTEM.ADR(b[beg]), n) END
	END Output;

	PROCEDURE (s: Session) Consumed* (n: INTEGER), NEW;
	BEGIN
		INC(s.outBeg, n);
		IF s.outBeg >= s.outEnd THEN
			IF ~s.keep THEN s.outq := NIL END;
			s.outBeg := 0; s.outEnd := 0
		END
	END Consumed;

	PROCEDURE (s: Session) Keep* (), NEW;
		(** Пустые очереди не отпускать: память сессии растёт до наибольшей пачки и дальше не выделяется. *)
	BEGIN
		s.keep := TRUE
	END Keep;

	PROCEDURE (s: Session) Buffered* (): BOOLEAN, NEW;
		(** Есть ли неотданный открытый текст или целая неразобранная запись: Step и ReadPlain дадут данные без сокета. *)
		VAR n: INTEGER;
	BEGIN
		IF s.dead THEN RETURN FALSE END;
		IF s.plEnd > s.plBeg THEN RETURN TRUE END;
		n := s.inEnd - s.inBeg;
		RETURN (n >= 5) & (n >= 5 + 256 * (ORD(s.inq[s.inBeg + 3]) MOD 256) + (ORD(s.inq[s.inBeg + 4]) MOD 256))
	END Buffered;

	PROCEDURE (s: Session) PeerCertificate* (): X509.Certificate, NEW;
		(** Сертификат второй стороны после рукопожатия; NIL — его не было. *)
	BEGIN
		RETURN s.tls.PeerCertificate()
	END PeerCertificate;

	PROCEDURE (s: Session) Cnsa* (): BOOLEAN, NEW;
	(** Согласованное соединение целиком из списка CNSA (версия, набор, группа, подпись, ключ сертификата). *)
	BEGIN
		RETURN s.tls.NegotiatedCnsa()
	END Cnsa;

	PROCEDURE (s: Session) NonCnsaReasons* (OUT r: ARRAY OF SHORTCHAR), NEW;
	(** Причины «не CNSA» словами; пусто, если соединение CNSA. *)
	BEGIN
		s.tls.NonCnsaReasons(r)
	END NonCnsaReasons;

	PROCEDURE (s: Session) Negotiated* (OUT suite, group: INTEGER), NEW;
	(** Набор шифров (код RFC) и группа обмена ключами, согласованные рукопожатием; помнятся и после того, как автомат
		отпустил его состояние. *)
	BEGIN
		suite := SHORT(s.tls.NegotiatedSuite()); group := SHORT(s.tls.NegotiatedGroup())
	END Negotiated;

	PROCEDURE (s: Session) Alpn* (OUT proto: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		s.tls.NegotiatedAlpn(proto)
	END Alpn;

END CryptoTLSPush.
