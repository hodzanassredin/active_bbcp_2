MODULE LinQuicServer;
(** Сервер HTTP/3 на UDP-сокете (ADR 0132): LinQuicUdp + WebQuic.Endpoint + приёмщик WebH3. Сокет ждёт Poller, сроки
	QUIC и продвижение запросов идёт по таймеру Services (каждые 10 мс). Одна нить. Контекст TLS обязан быть с ALPN "h3". *)

	IMPORT Services, Poller, LinQuicUdp, Q := WebQuic, H3 := WebH3, WebServer, CryptoTLS;

	CONST tickMs = 10;

	TYPE
		Server* = POINTER TO RECORD
			ep: Q.Endpoint;
			acc: H3.Acceptor;
			sock: LinQuicUdp.Socket;
			w: Waiter; tick: Tick;
			running: BOOLEAN;
			buf: ARRAY 2048 OF BYTE;
			port-: INTEGER;
			received-, sent-: LONGINT
		END;

		Waiter = POINTER TO RECORD (Poller.Waiter) s: Server END;
		Tick = POINTER TO RECORD (Services.Action) s: Server END;

	PROCEDURE (s: Server) Flush (), NEW;
		(* отправить всё, что накопили соединения *)
		VAR n, k: INTEGER; to: LONGINT;
	BEGIN
		k := 0;
		LOOP
			n := s.ep.Poll(s.buf, to, Services.Ticks());
			IF (n = 0) OR (k > 4096) THEN EXIT END;
			IF s.sock.Send(s.buf, n, to) THEN INC(s.sent) END;
			INC(k)
		END
	END Flush;

	PROCEDURE (s: Server) Pump (), NEW;
		VAR n, k: INTEGER; from: LONGINT;
	BEGIN
		k := 0;
		LOOP
			n := s.sock.Recv(s.buf, from);
			IF (n = 0) OR (k > 256) THEN EXIT END;
			INC(s.received);
			s.ep.Datagram(s.buf, 0, n, from, Services.Ticks());
			INC(k)
		END;
		s.Flush
	END Pump;

	PROCEDURE (w: Waiter) Ready* (events: SET);
	BEGIN
		IF w.s.running THEN
			w.s.Pump;
			Poller.Add(w.s.sock.fd, Poller.In, w)
		END
	END Ready;

	PROCEDURE (t: Tick) Do;
		VAR s: Server;
	BEGIN
		s := t.s;
		IF ~s.running THEN RETURN END;
		s.ep.OnTimer(Services.Ticks());
		s.acc.Tick;
		s.Flush;
		Services.DoLater(t, Services.Ticks() + tickMs * Services.resolution DIV 1000)
	END Do;

	(** То же с расширением HTTP/3 (WebH3.Ext: WebTransport — WebH3Transport.NewExt) и датаграммами QUIC размером dgram (0 — без). *)
	PROCEDURE StartExt* (srv: WebServer.Server; ctx: CryptoTLS.Context; ip: LONGINT; port: INTEGER; dgram: INTEGER; ext: H3.Ext;
			OUT s: Server): BOOLEAN;
		VAR cfg: Q.Config; w: Waiter; t: Tick;
	BEGIN
		NEW(s);
		IF ~LinQuicUdp.Open(ip, port, s.sock) THEN s := NIL; RETURN FALSE END;
		s.port := s.sock.port;
		Q.DefaultConfig(cfg);
		IF dgram > 0 THEN cfg.dgram := dgram END;
		s.acc := H3.NewAcceptor(srv);
		IF ext # NIL THEN s.acc.SetExt(ext) END;
		s.ep := Q.NewEndpoint(cfg, ctx, s.acc);
		s.running := TRUE;
		NEW(w); w.s := s; s.w := w;
		Poller.Add(s.sock.fd, Poller.In, w);
		NEW(t); t.s := s; s.tick := t;
		Services.DoLater(t, Services.Ticks() + tickMs * Services.resolution DIV 1000);
		RETURN TRUE
	END StartExt;

	(** Запустить: ip — адрес привязки (LinQuicUdp.Peer без порта, 0 — любой), port 0 — любой. FALSE — сокет не открылся. *)
	PROCEDURE Start* (srv: WebServer.Server; ctx: CryptoTLS.Context; ip: LONGINT; port: INTEGER; OUT s: Server): BOOLEAN;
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

	(** Остановить: соединения закрываются, сокет закрывается. *)
	PROCEDURE (s: Server) Stop* (), NEW;
	BEGIN
		IF ~s.running THEN RETURN END;
		s.running := FALSE;
		Poller.Remove(s.w);
		s.ep.Close;
		s.Flush;
		s.sock.Close
	END Stop;

END LinQuicServer.
