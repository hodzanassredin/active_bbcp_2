MODULE LinQuicUdp;
(** UDP-сокет без блокировки для QUIC (ADR 0127). Адрес второй стороны — одно число LONGINT: IPv4 в сетевом порядке байт,
	умноженный на 65536, плюс порт. Приём и отправка не выделяют память. Сокет регистрируется в Poller, как остальные. *)

	IMPORT S := SYSTEM, Libc := LinLibc, Net := LinNet;

	TYPE
		Socket* = POINTER TO RECORD
			fd-: INTEGER;
			port-: INTEGER
		END;

	PROCEDURE Signed (ip: LONGINT): INTEGER;
	BEGIN
		IF ip >= 2147483648 THEN ip := ip - 4294967296 END;
		RETURN SHORT(ip)
	END Signed;

	PROCEDURE Port16 (p: SHORTINT): INTEGER;
	BEGIN
		IF p < 0 THEN RETURN p + 65536 ELSE RETURN p END
	END Port16;

	PROCEDURE Peer* (a, b, c, d, port: INTEGER): LONGINT;
		(** Адрес a.b.c.d:port. *)
	BEGIN
		RETURN (((LONG(d) * 256 + c) * 256 + b) * 256 + a) * 65536 + port
	END Peer;

	PROCEDURE Port* (peer: LONGINT): INTEGER;
	BEGIN
		RETURN SHORT(peer MOD 65536)
	END Port;

	PROCEDURE Open* (ip: LONGINT; port: INTEGER; OUT s: Socket): BOOLEAN;
		(** Привязать сокет к ip:port (ip — как в Peer без порта: делите Peer на 65536; 0 — любой адрес, port 0 — любой порт). *)
		VAR fd, res, len: INTEGER; adr: Net.sockaddr_in; one: INTEGER;
	BEGIN
		s := NIL;
		fd := Net.socket(Net.PF_INET, Net.SOCK_DGRAM + Net.SOCK_NONBLOCK, Net.IPPROTO_UDP);
		IF fd < 0 THEN RETURN FALSE END;
		one := 1;
		res := Net.setsockopt(fd, Net.SOL_SOCKET, Net.SO_REUSEADDR, S.ADR(one), SIZE(INTEGER));
		adr.sin_family := Net.PF_INET;
		adr.sin_port := Net.htons(SHORT(port - 65536 * (port DIV 32768)));
		adr.sin_addr.S_un.S_addr := Signed(ip);
		res := Net.bind(fd, S.VAL(Net.sockaddr, adr), SIZE(Net.sockaddr_in));
		IF res # 0 THEN res := Libc.close(fd); RETURN FALSE END;
		len := SIZE(Net.sockaddr_in);
		res := Net.getsockname(fd, S.VAL(Net.sockaddr, adr), len);
		NEW(s); s.fd := fd; s.port := Port16(Net.htons(adr.sin_port));
		RETURN TRUE
	END Open;

	PROCEDURE (s: Socket) Recv* (VAR b: ARRAY OF BYTE; OUT from: LONGINT): INTEGER, NEW;
		(** Одна датаграмма в b: длина; 0 — ничего нет. from — адрес отправителя. *)
		VAR adr: Net.sockaddr_in; alen, n: INTEGER; long: Net.ssize_t; ip: LONGINT;
	BEGIN
		from := 0;
		alen := SIZE(Net.sockaddr_in);
		long := Net.recvfrom(s.fd, S.VAL(Net.PtrVoid, S.ADR(b)), LEN(b), {}, S.VAL(Net.sockaddr, adr), alen);
		n := SHORT(long);
		IF n <= 0 THEN RETURN 0 END;
		ip := adr.sin_addr.S_un.S_addr; IF ip < 0 THEN ip := ip + 4294967296 END;
		from := ip * 65536 + Port16(Net.htons(adr.sin_port));
		RETURN n
	END Recv;

	PROCEDURE (s: Socket) Send* (IN b: ARRAY OF BYTE; n: INTEGER; to: LONGINT): BOOLEAN, NEW;
		VAR adr: Net.sockaddr_in; long: Net.ssize_t; ip: LONGINT;
	BEGIN
		adr.sin_family := Net.PF_INET;
		adr.sin_port := Net.htons(SHORT(Port(to) - 65536 * ((Port(to) DIV 32768))));
		ip := to DIV 65536;
		adr.sin_addr.S_un.S_addr := Signed(ip);
		long := Net.sendto(s.fd, S.VAL(Net.PtrVoid, S.ADR(b)), n, {}, S.VAL(Net.sockaddr, adr), SIZE(Net.sockaddr_in));
		RETURN SHORT(long) = n
	END Send;

	PROCEDURE (s: Socket) Close*, NEW;
		VAR res: INTEGER;
	BEGIN
		IF s.fd >= 0 THEN res := Libc.close(s.fd); s.fd := -1 END
	END Close;

END LinQuicUdp.
