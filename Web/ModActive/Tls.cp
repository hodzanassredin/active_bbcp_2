MODULE WebTls;
(** HTTPS и wss: поток TLS поверх сокетного потока — для автоматного сервера и для клиента задач. Читает сокет без блокировки,
	кормит CryptoTLSPush, отдаёт серверу открытый текст; шифрованный вывод держит в очереди, пока сокет
	не примет. Для WebServer — обычный CommStreams.Stream: Server.SetWrap(WebTls.NewWrapper(ctx)). *)

	IMPORT Kernel, Poller, AsyncIO, CommStreams, WebServer, CryptoTLS, CryptoTLSPush;

	CONST scratch = 16384;

	TYPE
		Stream* = POINTER TO RECORD (CommStreams.Stream)
			raw: CommStreams.Stream;
			ses: CryptoTLSPush.Session;
			accepted: INTEGER	(* открытый текст, уже зашифрованный в очередь, но не подтверждённый серверу *)
		END;

		Wrapper* = POINTER TO RECORD (WebServer.StreamWrap) ctx: CryptoTLS.Context END;

	VAR
		buf: POINTER TO ARRAY OF BYTE;	(* общий буфер сокета: нить одна *)

	PROCEDURE (s: Stream) Alpn* (OUT proto: ARRAY OF SHORTCHAR), NEW;
		(** Согласованный протокол ALPN (пусто — не согласован). *)
	BEGIN
		s.ses.Alpn(proto)
	END Alpn;

	PROCEDURE (s: Stream) Flush (): BOOLEAN, NEW;
		(* вывести очередь в сокет; TRUE — очередь пуста *)
		VAR n, w: INTEGER;
	BEGIN
		WHILE s.ses.Pending() > 0 DO
			s.ses.Output(buf^, 0, LEN(buf^), n);
			s.raw.WriteBytes(buf^, 0, n, w);
			IF w <= 0 THEN RETURN FALSE END;
			s.ses.Consumed(w)
		END;
		RETURN TRUE
	END Flush;

	PROCEDURE (s: Stream) PeerClosed* (): BOOLEAN, NEW;
		(** Собеседник закрыл сеанс close_notify (конец данных честный, а не обрыв соединения). *)
	BEGIN
		RETURN s.ses.PeerClosed()
	END PeerClosed;

	PROCEDURE (s: Stream) RemoteAdr* (): CommStreams.Adr;
	BEGIN
		RETURN s.raw.RemoteAdr()
	END RemoteAdr;

	PROCEDURE (s: Stream) IsConnected* (): BOOLEAN;
	BEGIN
		RETURN ~s.ses.dead & s.raw.IsConnected()
	END IsConnected;

	PROCEDURE (s: Stream) Handle* (): INTEGER;
	BEGIN
		RETURN s.raw.Handle()
	END Handle;

	PROCEDURE (s: Stream) Close*;
	BEGIN
		s.raw.Close
	END Close;

	PROCEDURE (s: Stream) Pump (): INTEGER, NEW;
		(* прочитать из сокета без блокировки, разобрать записи, вывести ответ; сколько байтов прочитано *)
		VAR n, total, rounds: INTEGER; ok: BOOLEAN;
	BEGIN
		total := 0; rounds := 0;
		LOOP
			s.raw.ReadBytes(buf^, 0, LEN(buf^), n);
			IF n <= 0 THEN EXIT END;
			INC(total, n);
			s.ses.Feed(buf^, 0, n);
			s.ses.Step;
			ok := s.Flush();
			IF (s.ses.PlainAvailable() > 0) OR s.ses.dead THEN EXIT END;
			INC(rounds); IF rounds > 8 THEN EXIT END
		END;
		RETURN total
	END Pump;

	PROCEDURE (s: Stream) ReadBytes* (VAR x: ARRAY OF BYTE; beg, len: INTEGER; OUT read: INTEGER);
		VAR ok: BOOLEAN; n: INTEGER;
	BEGIN
		read := 0;
		ok := s.Flush();
		s.ses.ReadPlain(x, beg, len, read);
		IF read > 0 THEN RETURN END;
		n := s.Pump();
		s.ses.ReadPlain(x, beg, len, read)
	END ReadBytes;

	PROCEDURE (s: Stream) WriteBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER);
		VAR ok: BOOLEAN; k: INTEGER;
	BEGIN
		written := 0;
		IF s.accepted > 0 THEN
			(* повтор после «сокет занят»: данные уже зашифрованы, ждём, пока очередь уйдёт *)
			IF s.Flush() THEN written := s.accepted; s.accepted := 0 END;
			RETURN
		END;
		IF ~s.Flush() THEN RETURN END;
		IF ~s.ses.CanWrite() THEN RETURN END;
		k := len; IF k > scratch THEN k := scratch END;
		IF ~s.ses.Write(x, beg, k) THEN RETURN END;
		IF s.Flush() THEN written := k ELSE s.accepted := k END
	END WriteBytes;

	PROCEDURE (w: Wrapper) Wrap* (raw: CommStreams.Stream): CommStreams.Stream;
		VAR s: Stream;
	BEGIN
		NEW(s); s.raw := raw; s.ses := CryptoTLSPush.NewServer(w.ctx);
		RETURN s
	END Wrap;

	PROCEDURE (w: Wrapper) CloseNotify* (s: CommStreams.Stream): BOOLEAN;
		(* плавное закрытие после ответа-ошибки (ADR 0157): close_notify в очередь и очередь в сокет *)
	BEGIN
		WITH s: Stream DO
			s.ses.CloseNotify;
			RETURN s.Flush()
		ELSE
			RETURN TRUE
		END
	END CloseNotify;

	PROCEDURE (w: Wrapper) Early* (s: CommStreams.Stream): BOOLEAN;
		(* последнее чтение вернуло байты ранних данных TLS 1.3 (ADR 0128) *)
	BEGIN
		WITH s: Stream DO
			RETURN s.ses.ReadWasEarly()
		ELSE
			RETURN FALSE
		END
	END Early;

	PROCEDURE (w: Wrapper) IsH2* (s: CommStreams.Stream): BOOLEAN;
		(* ALPN этого соединения — h2 (контекст предложил «h2» через CryptoTLS.Context.SetAlpn) *)
		VAR proto: ARRAY 16 OF SHORTCHAR;
	BEGIN
		WITH s: Stream DO
			s.ses.Alpn(proto);
			RETURN proto = "h2"
		ELSE
			RETURN FALSE
		END
	END IsH2;

	PROCEDURE (w: Wrapper) Tickets* (stateless: BOOLEAN; rotationSec: LONGINT);
		(* от WebServer.Server.SetTicketKeys: включённые тикеты без хранения включают и выдачу тикетов *)
	BEGIN
		IF stateless THEN w.ctx.SetTickets(TRUE) END;
		w.ctx.SetStatelessTickets(stateless);
		w.ctx.SetTicketKeyRotation(rotationSec)
	END Tickets;

	PROCEDURE (w: Wrapper) RotateTicketKey*;
	BEGIN
		w.ctx.RotateTicketKey
	END RotateTicketKey;

	PROCEDURE (w: Wrapper) SetTicketStore* (s: CryptoTLS.TicketStore), NEW;
		(** Своё хранилище ключей тикетов и реестра повторов 0-RTT (ADR 0165), например общее для процессов за одним
			адресом; включает тикеты без хранения и их выдачу. NIL — назад к хранилищу в памяти процесса. *)
	BEGIN
		IF s # NIL THEN w.ctx.SetTickets(TRUE) END;
		w.ctx.SetTicketStore(s)
	END SetTicketStore;

	PROCEDURE NewClient* (raw: CommStreams.Stream; ctx: CryptoTLS.Context; IN name: ARRAY OF SHORTCHAR;
			timeoutMs: LONGINT; OUT s: CommStreams.Stream): BOOLEAN;
		(** Клиентский TLS поверх raw: рукопожатие до конца (задача ждёт сокет, не нить). ctx — NIL: корни системы. *)
		VAR st: Stream; deadline, left: LONGINT; fd, n: INTEGER; ok: BOOLEAN;
	BEGIN
		s := NIL;
		IF ctx = NIL THEN ctx := CryptoTLS.SystemContext() END;
		NEW(st); st.raw := raw; st.ses := CryptoTLSPush.NewClient(ctx, name);
		deadline := Kernel.Time() + timeoutMs;
		LOOP
			ok := st.Flush();
			IF st.ses.dead THEN RETURN FALSE END;
			IF st.ses.Established() & (st.ses.Pending() = 0) THEN s := st; RETURN TRUE END;
			n := st.Pump();
			IF st.ses.Established() & (st.ses.Pending() = 0) THEN s := st; RETURN TRUE END;
			IF n = 0 THEN
				left := deadline - Kernel.Time();
				IF left <= 0 THEN RETURN FALSE END;
				fd := raw.Handle();
				IF fd < 0 THEN RETURN FALSE END;
				IF st.ses.Pending() > 0 THEN AsyncIO.WaitFdFor(fd, Poller.Out, left)
				ELSE AsyncIO.WaitFdFor(fd, Poller.In, left) END
			END
		END
	END NewClient;

	PROCEDURE NewWrapper* (ctx: CryptoTLS.Context): Wrapper;
		VAR w: Wrapper;
	BEGIN
		NEW(w); w.ctx := ctx; RETURN w
	END NewWrapper;

BEGIN
	NEW(buf, scratch)
END WebTls.
