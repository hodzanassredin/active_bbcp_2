MODULE ActorVTls;
(** Канал ActorVSec на TLS 1.3 со взаимной проверкой (ADR 0100) для проводов ActorVNetTcp и RaftVNodeTcp.

	Рукопожатие и записи ведёт автомат CryptoTLSPush поверх сокета провода: принятые байты кладутся в сессию,
	шифрованный вывод уходит в сокет без ожидания. У каждого узла свой сертификат, выданный корнем кластера; имя
	узла — DNS-имя в SAN. Обе стороны предъявляют сертификат и проверяют цепочку до корня кластера (сервер требует
	клиентский сертификат). Исходящее соединение к узлу X принимается, только если сертификат сервера несёт имя X
	(имя идёт в SNI и сверяется CryptoX509 и ещё раз здесь); у принятого соединения имя второй стороны — первое
	DNS-имя SAN её сертификата (Peer): провод сверяет его с именем, которое узел называет о себе сам.

	Обмен ключами по умолчанию — гибрид X25519MLKEM768 (ML-KEM-768 вместе с X25519, CryptoTLS); режим CNSA (SetCnsa,
	ADR 0082) — только TLS_AES_256_GCM_SHA384, SecP384r1MLKEM1024 или MLKEM1024 и подписи P-384: сертификаты узлов —
	P-384 (tools/vtls-certs.sh --cnsa), соединение не из списка CNSA отвергается и здесь.

	Без выделений в рабочем режиме: Link и его буфер ввода-вывода выделяются при открытии соединения, очереди
	сессии остаются за ней (CryptoTLSPush.Keep) и растут до наибольшей пачки. *)

	IMPORT S := SYSTEM, Os, CryptoTLS, CryptoTLSPush, CryptoX509, ActorVSec;

	CONST
		ioCap = 32768;
		nameLen = 64;
		(** коды Load и LoadPem *)
		ok* = 0; badRoot* = 1; badCertificate* = 2; badKey* = 3;
		(** порчи для тестов *)
		mutNoNameCheck* = 0;	(** имя в сертификате сервера не сверяется (ни здесь, ни через SNI в CryptoX509) *)
		mutNoKeep* = 1;	(** очереди сессии отпускаются, когда пусты (выделение на каждую пачку) *)

	TYPE
		Config* = POINTER TO LIMITED RECORD (ActorVSec.Config)
			cnsa-: BOOLEAN;
			handshakeMs*: INTEGER;	(** срок рукопожатия; по умолчанию 10000 *)
			ready-, failed-: LONGINT;	(** рукопожатий прошло; каналов отвергнуто (рукопожатие, проверка, срок, запись) *)
			ctx: CryptoTLS.Context
		END;

		Link = POINTER TO RECORD (ActorVSec.Link)
			c: Config;
			s: CryptoTLSPush.Session;
			client, verified, failed, eof: BOOLEAN;
			expect, peer: ARRAY nameLen OF CHAR;
			born: LONGINT;
			io: ARRAY ioCap OF BYTE
		END;

	VAR
		mutations*: SET;

	(* --- настройка --------------------------------------------------------------------- *)

	PROCEDURE Fresh (cnsa: BOOLEAN): Config;
		VAR c: Config;
	BEGIN
		NEW(c); c.ctx := CryptoTLS.NewContext(); c.cnsa := cnsa; c.handshakeMs := 10000;
		IF cnsa THEN c.ctx.SetCnsa(TRUE) END;
		c.ctx.RequireClientCertificate(TRUE);
		RETURN c
	END Fresh;

	PROCEDURE Load* (IN root, cert, key: ARRAY OF CHAR; cnsa: BOOLEAN; OUT c: Config; OUT res: INTEGER);
	(** Корень кластера, сертификат и ключ узла (PEM; ключ ECDSA, SEC1 или PKCS#8) из файлов; cnsa — режим CNSA.
		Пост: res = ok — c готов; иначе c = NIL, res — badRoot, badCertificate или badKey. *)
	BEGIN
		c := Fresh(cnsa); res := ok;
		IF ~c.ctx.AddTrustedFile(root) THEN res := badRoot
		ELSIF ~c.ctx.LoadCertificateFile(cert) OR ~c.ctx.LoadClientCertificateFile(cert) THEN res := badCertificate
		ELSIF ~c.ctx.LoadEcPrivateKeyFile(key) OR ~c.ctx.LoadClientEcPrivateKeyFile(key) THEN res := badKey
		END;
		IF res # ok THEN c := NIL END
	END Load;

	PROCEDURE LoadPem* (IN root, cert, key: ARRAY OF SHORTCHAR; cnsa: BOOLEAN; OUT c: Config; OUT res: INTEGER);
	(** Как Load, но корень, сертификат и ключ — текст PEM. *)
	BEGIN
		c := Fresh(cnsa); res := ok;
		IF ~c.ctx.AddTrustedPem(root) THEN res := badRoot
		ELSIF ~c.ctx.LoadCertificatePem(cert) OR ~c.ctx.LoadClientCertificatePem(cert) THEN res := badCertificate
		ELSIF ~c.ctx.LoadEcPrivateKeyPem(key) OR ~c.ctx.LoadClientEcPrivateKeyPem(key) THEN res := badKey
		END;
		IF res # ok THEN c := NIL END
	END LoadPem;

	PROCEDURE SetPqHybrid* (c: Config; on: BOOLEAN);
	(** Гибрид X25519MLKEM768 вне режима CNSA: по умолчанию включён; выключенный — X25519. До первого соединения. *)
	BEGIN
		c.ctx.SetPqHybrid(on)
	END SetPqHybrid;

	(* --- имена из сертификата ---------------------------------------------------------- *)

	PROCEDURE SanName (cert: CryptoX509.Certificate; i: INTEGER; OUT name: ARRAY OF CHAR): BOOLEAN;
		VAR j, n: INTEGER;
	BEGIN
		name := "";
		IF cert.sanIsIP[i] OR (cert.sanValue[i] = NIL) THEN RETURN FALSE END;
		n := cert.sanLen[i];
		IF (n <= 0) OR (n >= LEN(name)) THEN RETURN FALSE END;
		FOR j := 0 TO n - 1 DO name[j] := CHR(ORD(cert.sanValue[i][j]) MOD 256) END;
		name[n] := 0X;
		RETURN TRUE
	END SanName;

	PROCEDURE HasName (cert: CryptoX509.Certificate; IN name: ARRAY OF CHAR): BOOLEAN;
		VAR i: INTEGER; t: ARRAY nameLen OF CHAR;
	BEGIN
		FOR i := 0 TO cert.sanCount - 1 DO
			IF SanName(cert, i, t) & (t = name) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END HasName;

	PROCEDURE FirstName (cert: CryptoX509.Certificate; OUT name: ARRAY OF CHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		name := "";
		FOR i := 0 TO cert.sanCount - 1 DO
			IF SanName(cert, i, name) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END FirstName;

	(* --- канал --------------------------------------------------------------------------- *)

	PROCEDURE Fail (l: Link);
	BEGIN
		IF ~l.failed THEN l.failed := TRUE; INC(l.c.failed) END
	END Fail;

	PROCEDURE Check (l: Link);
	(* рукопожатие завершено — проверить вторую сторону один раз *)
		VAR cert: CryptoX509.Certificate;
	BEGIN
		IF l.verified OR l.failed THEN RETURN END;
		IF l.s.dead THEN Fail(l); RETURN END;
		IF ~l.s.Established() THEN
			IF Os.hook.NowMs() - l.born > l.c.handshakeMs THEN Fail(l) END;
			RETURN
		END;
		cert := l.s.PeerCertificate();
		IF cert = NIL THEN Fail(l); RETURN END;
		IF l.client THEN
			IF ~HasName(cert, l.expect) & ~(mutNoNameCheck IN mutations) THEN Fail(l); RETURN END;
			l.peer := l.expect$
		ELSIF ~FirstName(cert, l.peer) THEN Fail(l); RETURN
		END;
		IF l.c.cnsa & ~l.s.Cnsa() THEN Fail(l); RETURN END;
		l.verified := TRUE; INC(l.c.ready)
	END Check;

	PROCEDURE (l: Link) Ready* (): BOOLEAN;
	BEGIN
		RETURN l.verified & ~l.failed
	END Ready;

	PROCEDURE (l: Link) Failed* (): BOOLEAN;
	BEGIN
		Check(l);
		RETURN l.failed
	END Failed;

	PROCEDURE (l: Link) Peer* (OUT name: ARRAY OF CHAR);
	BEGIN
		IF l.verified THEN name := l.peer$ ELSE name := "" END
	END Peer;

	PROCEDURE (l: Link) Write* (IN b: ARRAY OF BYTE; at, len: INTEGER): BOOLEAN;
	BEGIN
		IF ~l.verified OR l.failed THEN RETURN FALSE END;
		RETURN (len <= 0) OR l.s.Write(b, at, len)
	END Write;

	PROCEDURE (l: Link) Pending* (): INTEGER;
	BEGIN
		RETURN l.s.Pending()
	END Pending;

	PROCEDURE (l: Link) Flush* (fd: INTEGER): INTEGER;
		VAR n, k: INTEGER;
	BEGIN
		IF l.failed THEN RETURN -2 END;
		WHILE l.s.Pending() > 0 DO
			l.s.Output(l.io, 0, ioCap, n);
			k := Os.hook.NetSend(fd, S.ADR(l.io[0]), n);
			IF k > 0 THEN l.s.Consumed(k)
			ELSIF k < 0 THEN Fail(l); RETURN -2
			ELSE RETURN l.s.Pending()
			END
		END;
		RETURN 0
	END Flush;

	PROCEDURE (l: Link) Recv* (fd: INTEGER; VAR b: ARRAY OF BYTE; at, cap: INTEGER): INTEGER;
		VAR k, n: INTEGER;
	BEGIN
		IF l.failed THEN RETURN -2 END;
		IF ~l.eof THEN
			k := Os.hook.NetRecv(fd, S.ADR(l.io[0]), ioCap);
			IF k > 0 THEN l.s.Feed(l.io, 0, k)
			ELSIF k = 0 THEN l.eof := TRUE
			ELSIF k = -2 THEN Fail(l); RETURN -2
			END
		END;
		l.s.Step;
		Check(l);
		IF l.failed OR (l.Flush(fd) = -2) THEN RETURN -2 END;
		n := 0;
		IF l.verified & (cap > 0) THEN l.s.ReadPlain(b, at, cap, n) END;
		IF n > 0 THEN RETURN n END;
		IF l.eof & ~l.s.Buffered() THEN RETURN 0 END;
		RETURN -1
	END Recv;

	PROCEDURE (l: Link) Buffered* (): BOOLEAN;
	BEGIN
		RETURN ~l.failed & l.s.Buffered()
	END Buffered;

	PROCEDURE NewLink (c: Config; client: BOOLEAN): Link;
		VAR l: Link;
	BEGIN
		NEW(l); l.c := c; l.client := client; l.born := Os.hook.NowMs();
		RETURN l
	END NewLink;

	PROCEDURE (c: Config) Client* (IN expect: ARRAY OF CHAR): ActorVSec.Link;
		VAR l: Link; sni: ARRAY nameLen OF SHORTCHAR;
	BEGIN
		l := NewLink(c, TRUE); l.expect := expect$;
		IF mutNoNameCheck IN mutations THEN sni := "" ELSE sni := SHORT(expect$) END;
		l.s := CryptoTLSPush.NewClient(c.ctx, sni); IF ~(mutNoKeep IN mutations) THEN l.s.Keep END;
		RETURN l
	END Client;

	PROCEDURE (c: Config) Server* (): ActorVSec.Link;
		VAR l: Link;
	BEGIN
		l := NewLink(c, FALSE);
		l.s := CryptoTLSPush.NewServer(c.ctx); IF ~(mutNoKeep IN mutations) THEN l.s.Keep END;
		RETURN l
	END Server;

	PROCEDURE Negotiated* (l: ActorVSec.Link; OUT suite, group: INTEGER);
	(** Набор шифров и группа обмена ключами канала l (коды RFC); 0 — рукопожатие не завершено. *)
	BEGIN
		suite := 0; group := 0;
		WITH l: Link DO IF l.verified THEN l.s.Negotiated(suite, group) END ELSE END
	END Negotiated;

END ActorVTls.
