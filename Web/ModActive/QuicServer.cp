MODULE WebQuicServer;
(** Сервер HTTP/3 на UDP-сокете Os (ADR 0132, 0147): Os.UdpOpen + WebQuic.Endpoint + приёмщик WebH3. Один исходник для Linux
	(amd64, i386) и Windows: сокет ждёт Poller (хук консоли: poll или WSAPoll), сроки QUIC и продвижение запросов идут по
	таймеру Services (каждые 10 мс). Одна нить. Контекст TLS обязан быть с ALPN "h3".

	Адрес второй стороны для WebQuic — одно число LONGINT: IPv4 Os (байты в порядке сети, первый — младший) без знака,
	умноженный на 65536, плюс порт. Приём и отправка не выделяют память: датаграмма — в буфере сервера.

	Prefer — второй сокет предпочтительного адреса (preferred_address, ADR 0186): клиенты переходят на него после рукопожатия;
	ответ уходит с того сокета, на который пришла датаграмма пути (WebQuic.Endpoint.DatagramAt, Poll). DisableMigration —
	параметр disable_active_migration.

	Сервер на 0.0.0.0 (ADR 0188), основной сокет: адрес, на который пришла датаграмма (Os.UdpRecvTo, IP_PKTINFO), запоминается для её
	отправителя в таблице постоянного размера, и ответ ему уходит с этого адреса (Os.UdpSendFrom). Иначе ОС выбрала бы
	источник по маршруту, и клиент, спросивший другой адрес машины, отбросил бы ответ. Запись вытесняется по кругу в
	своей группе гнёзд; нет записи — источник выбирает ОС. *)

	IMPORT S := SYSTEM, Services, Poller, Os, Q := WebQuic, H3 := WebH3, WebServer, CryptoTLS;

	CONST
		tickMs = 10;
		maxRecv = 256;		(* датаграмм за один приём *)
		maxSend = 4096;	(* датаграмм за одну отправку *)
		slots = 1024;		(* таблица «отправитель -> наш адрес» сервера на 0.0.0.0 *)
		probe = 8;		(* гнёзд в группе *)

	TYPE
		Server* = POINTER TO RECORD
			ep: Q.Endpoint;
			srv: WebServer.Server;
			acc: H3.Acceptor;
			fd, fd2: INTEGER;					(* основной сокет и сокет предпочтительного адреса (-1 — нет) *)
			w, w2: Waiter; tick: Tick;
			running: BOOLEAN;
			buf: ARRAY 2048 OF BYTE;
			any: BOOLEAN;	(* привязан к 0.0.0.0: ответ с адреса назначения *)
			peers: ARRAY slots OF LONGINT;	(* отправитель; 0 — пусто *)
			locals: ARRAY slots OF INTEGER;	(* адрес, на который он прислал *)
			evict: INTEGER;
			port-, port2-: INTEGER;
			received-, sent-: LONGINT
		END;

		Waiter = POINTER TO RECORD (Poller.Waiter) s: Server; local: INTEGER END;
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

	PROCEDURE Slot (peer: LONGINT): INTEGER;
	BEGIN
		RETURN SHORT((peer * 40503 + peer DIV 65536 * 2654435) MOD (slots DIV probe)) * probe
	END Slot;

	PROCEDURE (s: Server) Remember (peer: LONGINT; local: INTEGER), NEW;
		VAR b, i: INTEGER;
	BEGIN
		b := Slot(peer); i := 0;
		WHILE (i < probe) & (s.peers[b + i] # peer) & (s.peers[b + i] # 0) DO INC(i) END;
		IF i = probe THEN i := s.evict; s.evict := (s.evict + 1) MOD probe END;
		s.peers[b + i] := peer; s.locals[b + i] := local
	END Remember;

	PROCEDURE (s: Server) Local (peer: LONGINT): INTEGER, NEW;
		VAR b, i: INTEGER;
	BEGIN
		b := Slot(peer);
		FOR i := 0 TO probe - 1 DO IF s.peers[b + i] = peer THEN RETURN s.locals[b + i] END END;
		RETURN 0
	END Local;

	PROCEDURE (s: Server) Flush (), NEW;
		(* отправить всё, что накопили соединения *)
		VAR n, k, fd, src: INTEGER; to: LONGINT;
	BEGIN
		k := 0;
		LOOP
			n := s.ep.Poll(s.buf, to, Services.Ticks());
			IF (n = 0) OR (k > maxSend) THEN EXIT END;
			fd := s.fd; IF (s.ep.local = 1) & (s.fd2 >= 0) THEN fd := s.fd2 END;
			IF s.any & (fd = s.fd) THEN src := s.Local(to) ELSE src := 0 END;
			IF Os.hook.UdpSendFrom(fd, S.ADR(s.buf[0]), n, PeerIp(to), PeerPort(to), src) = n THEN INC(s.sent) END;
			INC(k)
		END
	END Flush;

	PROCEDURE (s: Server) Pump (local: INTEGER), NEW;
		(* принять с сокета local (0 — основной, 1 — предпочтительного адреса) *)
		VAR n, k, ip, port, fd, dst: INTEGER; peer: LONGINT;
	BEGIN
		k := 0;
		IF local = 1 THEN fd := s.fd2 ELSE fd := s.fd END;
		LOOP
			n := Os.hook.UdpRecvTo(fd, S.ADR(s.buf[0]), LEN(s.buf), ip, port, dst);
			IF (n <= 0) OR (k > maxRecv) THEN EXIT END;
			INC(s.received);
			peer := Peer(ip, port);
			IF s.any & (local = 0) & (dst # 0) & (s.Local(peer) # dst) THEN s.Remember(peer, dst) END;
			s.ep.DatagramAt(s.buf, 0, n, peer, local, Services.Ticks());
			INC(k)
		END;
		s.Flush
	END Pump;

	PROCEDURE (s: Server) Step* (), NEW;
		(** Один шаг без Poller и таймера: принять пришедшее, сроки QUIC, запросы, отправить. Для тестов и своих циклов. *)
	BEGIN
		IF ~s.running THEN RETURN END;
		s.Pump(0);
		IF s.fd2 >= 0 THEN s.Pump(1) END;
		s.ep.OnTimer(Services.Ticks());
		s.acc.Tick;
		s.Flush
	END Step;

	PROCEDURE (w: Waiter) Ready* (events: SET);
	BEGIN
		IF w.s.running THEN
			w.s.Pump(w.local);
			IF w.local = 1 THEN Poller.Add(w.s.fd2, Poller.In, w) ELSE Poller.Add(w.s.fd, Poller.In, w) END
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

	(** То же с расширением HTTP/3 (WebH3.Ext: WebTransport — WebH3Transport.NewExt) и датаграммами QUIC размером dgram (0 — без);
		с расширением объявляется reset_stream_at (RESET_STREAM_AT). *)
	PROCEDURE StartExt* (srv: WebServer.Server; ctx: CryptoTLS.Context; ip, port: INTEGER; dgram: INTEGER; ext: H3.Ext;
			OUT s: Server): BOOLEAN;
		VAR cfg: Q.Config; w: Waiter; t: Tick; bound: INTEGER;
	BEGIN
		NEW(s);
		s.fd := Os.hook.UdpOpen(ip, port, bound);
		IF s.fd < 0 THEN s := NIL; RETURN FALSE END;
		s.port := bound; s.srv := srv; s.fd2 := -1; s.any := ip = 0;
		Q.DefaultConfig(cfg);
		IF dgram > 0 THEN cfg.dgram := dgram END;
		cfg.resetAt := ext # NIL;	(* расширение (WebTransport) сбрасывает потоки с надёжным заголовком: RESET_STREAM_AT принимаем *)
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

	(** Второй сокет ip:port (port 0 — любой, занятый — в port2) — предпочтительный адрес сервера (preferred_address) для
		соединений, принятых после вызова. ip — конкретный адрес (Ip), не 0. FALSE — сокет не открылся. *)
	PROCEDURE (s: Server) Prefer* (ip, port: INTEGER): BOOLEAN, NEW;
		VAR bound: INTEGER; w: Waiter;
	BEGIN
		IF ~s.running OR (s.fd2 >= 0) OR (ip = 0) THEN RETURN FALSE END;
		s.fd2 := Os.hook.UdpOpen(ip, port, bound);
		IF s.fd2 < 0 THEN RETURN FALSE END;
		s.port2 := bound;
		s.ep.cfg.prefAddr := Peer(ip, bound);
		NEW(w); w.s := s; w.local := 1; s.w2 := w;
		Poller.Add(s.fd2, Poller.In, w);
		RETURN TRUE
	END Prefer;

	(** Объявлять disable_active_migration соединениям, принятым после вызова: клиенты не меняют свой адрес сами. *)
	PROCEDURE (s: Server) DisableMigration* (), NEW;
	BEGIN
		s.ep.cfg.noMigration := TRUE
	END DisableMigration;

	(** Число открытых соединений QUIC. *)
	PROCEDURE (s: Server) Count* (): INTEGER, NEW;
	BEGIN
		RETURN s.ep.Count()
	END Count;

	(** 0-RTT на сервере: conns — рукопожатий с принятыми ранними данными, pkts — разобранных в них пакетов 0-RTT. *)
	PROCEDURE (s: Server) Early* (OUT conns, pkts: LONGINT), NEW;
	BEGIN
		conns := s.ep.early; pkts := s.ep.earlyPkts
	END Early;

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
		IF s.fd2 >= 0 THEN Poller.Remove(s.w2) END;
		s.ep.Close;
		s.acc.Close;	(* сторож выгрузки WebH3 больше не держит слушателей приёмщика *)
		s.Flush;
		Services.RemoveAction(s.tick);	(* таймер сервера снимает тот, кто его ставил (ADR 0167) *)
		Os.hook.NetClose(s.fd); s.fd := -1;
		IF s.fd2 >= 0 THEN Os.hook.NetClose(s.fd2); s.fd2 := -1 END
	END Stop;

END WebQuicServer.
