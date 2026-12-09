MODULE WebQuicServer;
(** Сервер HTTP/3 на UDP-сокете Os (ADR 0132, 0147): Os.UdpOpen + WebQuic.Endpoint + приёмщик WebH3. Один исходник для Linux
	(amd64, i386) и Windows: сокет ждёт Poller (хук консоли: poll или WSAPoll), сроки QUIC и продвижение запросов идут по
	таймеру Services (каждые 10 мс). Одна нить. Контекст TLS обязан быть с ALPN "h3".

	Адрес второй стороны для WebQuic — одно число LONGINT: IPv4 Os (байты в порядке сети, первый — младший) без знака,
	умноженный на 65536, плюс порт. Приём и отправка не выделяют память: датаграмма — в буфере сервера. *)

	IMPORT S := SYSTEM, Services, Poller, Os, Q := WebQuic, H3 := WebH3, WebServer, CryptoTLS;

	CONST
		tickMs = 10;
		maxRecv = 256;		(* датаграмм за один приём *)
		maxSend = 4096;	(* датаграмм за одну отправку *)

	TYPE
		Server* = POINTER TO RECORD
			ep: Q.Endpoint;
			srv: WebServer.Server;
			acc: H3.Acceptor;
			fd: INTEGER;
			w: Waiter; tick: Tick;
			running: BOOLEAN;
			buf: ARRAY 2048 OF BYTE;
			port-: INTEGER;
			received-, sent-: LONGINT
		END;

		Waiter = POINTER TO RECORD (Poller.Waiter) s: Server END;
		Tick = POINTER TO RECORD (Services.Action) s: Server END;

	PROCEDURE Ip* (a, b, c, d: INTEGER): INTEGER;
		(** Адрес a.b.c.d в виде Os (порядок сети). *)
		VAR x: LONGINT;
	BEGIN
		x := ((LONG(d) * 256 + c) * 256 + b) * 256 + a;
		IF x >= 2147483648 THEN x := x - 4294967296 END;
		RETURN SHORT(x)
	END Ip;

	PROCEDURE Peer* (ip, port: INTEGER): LONGINT;
		(** Адрес второй стороны для WebQuic. *)
		VAR x: LONGINT;
	BEGIN
		x := ip; IF x < 0 THEN x := x + 4294967296 END;
		RETURN x * 65536 + port
	END Peer;

	PROCEDURE PeerIp* (peer: LONGINT): INTEGER;
		VAR x: LONGINT;
	BEGIN
		x := peer DIV 65536;
		IF x >= 2147483648 THEN x := x - 4294967296 END;
		RETURN SHORT(x)
	END PeerIp;

	PROCEDURE PeerPort* (peer: LONGINT): INTEGER;
	BEGIN
		RETURN SHORT(peer MOD 65536)
	END PeerPort;

	PROCEDURE (s: Server) Flush (), NEW;
		(* отправить всё, что накопили соединения *)
		VAR n, k: INTEGER; to: LONGINT;
	BEGIN
		k := 0;
		LOOP
			n := s.ep.Poll(s.buf, to, Services.Ticks());
			IF (n = 0) OR (k > maxSend) THEN EXIT END;
			IF Os.hook.UdpSend(s.fd, S.ADR(s.buf[0]), n, PeerIp(to), PeerPort(to)) = n THEN INC(s.sent) END;
			INC(k)
		END
	END Flush;

	PROCEDURE (s: Server) Pump (), NEW;
		VAR n, k, ip, port: INTEGER;
	BEGIN
		k := 0;
		LOOP
			n := Os.hook.UdpRecv(s.fd, S.ADR(s.buf[0]), LEN(s.buf), ip, port);
			IF (n <= 0) OR (k > maxRecv) THEN EXIT END;
			INC(s.received);
			s.ep.Datagram(s.buf, 0, n, Peer(ip, port), Services.Ticks());
			INC(k)
		END;
		s.Flush
	END Pump;

	PROCEDURE (s: Server) Step* (), NEW;
		(** Один шаг без Poller и таймера: принять пришедшее, сроки QUIC, запросы, отправить. Для тестов и своих циклов. *)
	BEGIN
		IF ~s.running THEN RETURN END;
		s.Pump;
		s.ep.OnTimer(Services.Ticks());
		s.acc.Tick;
		s.Flush
	END Step;

	PROCEDURE (w: Waiter) Ready* (events: SET);
	BEGIN
		IF w.s.running THEN
			w.s.Pump;
			Poller.Add(w.s.fd, Poller.In, w)
		END
	END Ready;

	PROCEDURE (t: Tick) Do;
		VAR s: Server; next: LONGINT;
	BEGIN
		s := t.s;
		IF ~s.running THEN RETURN END;
		s.ep.OnTimer(Services.Ticks());
		s.acc.Tick;
		s.Flush;
		(* следующий шаг — к ближайшему сроку QUIC (пейсинг, ACK, потери), но не позже tickMs *)
		next := s.ep.NextTimer();
		IF next < 0 THEN next := tickMs ELSE next := next - Services.Ticks() END;
		IF next < 1 THEN next := 1 ELSIF next > tickMs THEN next := tickMs END;
		Services.DoLater(t, Services.Ticks() + next * Services.resolution DIV 1000)
	END Do;

	(** То же с расширением HTTP/3 (WebH3.Ext: WebTransport — WebH3Transport.NewExt) и датаграммами QUIC размером dgram (0 — без). *)
	PROCEDURE StartExt* (srv: WebServer.Server; ctx: CryptoTLS.Context; ip, port: INTEGER; dgram: INTEGER; ext: H3.Ext;
			OUT s: Server): BOOLEAN;
		VAR cfg: Q.Config; w: Waiter; t: Tick; bound: INTEGER;
	BEGIN
		NEW(s);
		s.fd := Os.hook.UdpOpen(ip, port, bound);
		IF s.fd < 0 THEN s := NIL; RETURN FALSE END;
		s.port := bound; s.srv := srv;
		Q.DefaultConfig(cfg);
		IF dgram > 0 THEN cfg.dgram := dgram END;
		s.acc := H3.NewAcceptor(srv);
		IF ext # NIL THEN s.acc.SetExt(ext) END;
		s.ep := Q.NewEndpoint(cfg, ctx, s.acc);
		s.running := TRUE;
		srv.AdvertiseH3(bound);	(* ответы HTTP/1.1 и HTTP/2 этого сервера зовут на h3 (Alt-Svc, ADR 0171) *)
		NEW(w); w.s := s; s.w := w;
		Poller.Add(s.fd, Poller.In, w);
		NEW(t); t.s := s; s.tick := t;
		Services.DoLater(t, Services.Ticks() + tickMs * Services.resolution DIV 1000);
		RETURN TRUE
	END StartExt;

	(** Запустить: ip — адрес привязки (Ip, 0 — любой), port 0 — любой (занятый — в поле port). FALSE — сокет не открылся. *)
	PROCEDURE Start* (srv: WebServer.Server; ctx: CryptoTLS.Context; ip, port: INTEGER; OUT s: Server): BOOLEAN;
	BEGIN
		RETURN StartExt(srv, ctx, ip, port, 0, NIL, s)
	END Start;

	(** Требовать проверку адреса (Retry) до создания соединения. *)
	PROCEDURE (s: Server) RequireRetry* (on: BOOLEAN), NEW;
	BEGIN
		s.ep.retry := on
	END RequireRetry;

	(** Число открытых соединений QUIC. *)
	PROCEDURE (s: Server) Count* (): INTEGER, NEW;
	BEGIN
		RETURN s.ep.Count()
	END Count;

	(** Плавная остановка (GOAWAY, WebH3.Acceptor.Shutdown): Alt-Svc на h3 снимается, новые запросы отвергаются, начатые
		доживают, соединения закрываются по мере окончания; Count() = 0 — можно Stop. *)
	PROCEDURE (s: Server) Drain* (), NEW;
	BEGIN
		IF ~s.running THEN RETURN END;
		s.srv.AdvertiseH3(0);
		s.acc.Shutdown
	END Drain;

	(** Остановить: соединения закрываются, сокет закрывается, Alt-Svc на h3 снимается. *)
	PROCEDURE (s: Server) Stop* (), NEW;
	BEGIN
		IF ~s.running THEN RETURN END;
		s.running := FALSE;
		s.srv.AdvertiseH3(0);
		Poller.Remove(s.w);
		s.ep.Close;
		s.acc.Close;	(* сторож выгрузки WebH3 больше не держит слушателей приёмщика *)
		s.Flush;
		Services.RemoveAction(s.tick);	(* таймер сервера снимает тот, кто его ставил (ADR 0167) *)
		Os.hook.NetClose(s.fd); s.fd := -1
	END Stop;

END WebQuicServer.
