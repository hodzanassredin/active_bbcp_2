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
	сессии остаются за ней (CryptoTLSPush.Keep) и растут до наибольшей пачки.

	Смена сертификата и ключа без перезапуска (Rotate, RotatePem; ADR 0101): Config собирает новый контекст из тех же
	файлов и подставляет его; новые соединения идут с новым сертификатом, а соединения, уже открытые, держат прежний
	контекст и доживают с ним. Смена проверяется до подстановки: корень, сертификат и ключ должны читаться, а открытый
	ключ ключа — совпадать с сертификатом; иначе (res # ok) прежний контекст остаётся на месте. Без этой проверки
	узел, сменивший сертификат на ключ не от него, не смог бы открыть ни одного нового соединения.

	Отзыв (Revoke, RevokeFile, Rescan; ADR 0101): список отозванных серийных номеров сертификатов — файл, по строке
	на номер (шестнадцатеричный, как печатает `openssl x509 -serial`; `#` — комментарий). Сертификат второй стороны с
	номером из списка отвергается при рукопожатии (счётчик revoked), а при смене списка каждое живое соединение
	сверяется заново при следующем обращении провода (Failed, Recv): соединение отозванного рвётся. Список
	перечитывает Rescan; Signal делает это и Rotate по сигналу — меняющемуся содержимому файла-сигнала. В рабочем
	режиме (Write, Flush, Recv) сверка не выделяет память. *)

	IMPORT S := SYSTEM, Os, CryptoTLS, CryptoTLSPush, CryptoX509, CryptoEC, ActorVSec;

	CONST
		ioCap = 32768;
		nameLen = 64;
		(** коды Load и LoadPem *)
		ok* = 0; badRoot* = 1; badCertificate* = 2; badKey* = 3;
		noFiles* = 4;	(** Rotate: Config загружен не из файлов *)
		badList* = 5;	(** RevokeFile, Rescan: список не читается или в нём не шестнадцатеричный номер *)
		pathLen = 512;
		maxSerial = 32;	(* байт номера; номер сертификата — до 20 *)
		maxList = 1048576;
		signalMs = 100;	(* как часто Signal смотрит файл *)
		(** порчи для тестов *)
		mutNoNameCheck* = 0;	(** имя в сертификате сервера не сверяется (ни здесь, ни через SNI в CryptoX509) *)
		mutNoKeep* = 1;	(** очереди сессии отпускаются, когда пусты (выделение на каждую пачку) *)
		mutNoSwap* = 2;	(** Rotate читает новые файлы, но прежний контекст остаётся: новые соединения со старым сертификатом *)
		mutNoRevoke* = 3;	(** отзыв не проверяется: сертификат из списка принимается *)
		mutNoLiveRevoke* = 4;	(** список сверяется только при рукопожатии: живое соединение отозванного не рвётся *)

	TYPE
		Serial = RECORD n: INTEGER; b: ARRAY maxSerial OF SHORTCHAR END;
		List = POINTER TO ARRAY OF Serial;

		Config* = POINTER TO LIMITED RECORD (ActorVSec.Config)
			cnsa-: BOOLEAN;
			handshakeMs*: INTEGER;	(** срок рукопожатия; по умолчанию 10000 *)
			ready-, failed-: LONGINT;	(** рукопожатий прошло; каналов отвергнуто (рукопожатие, проверка, срок, запись) *)
			rotations-, rotateFailed-: LONGINT;	(** смен сертификата и ключа удалось; не удалось *)
			revoked-: LONGINT;	(** каналов отвергнуто отзывом: при рукопожатии и живых, порванных сменой списка (входят в failed) *)
			listed-: INTEGER;	(** номеров в списке отозванных *)
			ctx: CryptoTLS.Context;
			pq, pqSet: BOOLEAN;
			files: BOOLEAN; root, cert, key, revFile: ARRAY pathLen OF CHAR;
			rev: List; gen: INTEGER;	(* список и его поколение; живое соединение сверяется, когда поколение сменилось *)
			sigSeen: ARRAY 32 OF SHORTCHAR; sigAt: LONGINT
		END;

		Link = POINTER TO RECORD (ActorVSec.Link)
			c: Config;
			s: CryptoTLSPush.Session;
			client, verified, failed, eof: BOOLEAN;
			expect, peer: ARRAY nameLen OF CHAR;
			serial: Serial; seen: INTEGER;
			born: LONGINT;
			io: ARRAY ioCap OF BYTE
		END;

	VAR
		mutations*: SET;

	(* --- настройка --------------------------------------------------------------------- *)

	PROCEDURE NewCtx (c: Config): CryptoTLS.Context;
		VAR ctx: CryptoTLS.Context;
	BEGIN
		ctx := CryptoTLS.NewContext();
		IF c.cnsa THEN ctx.SetCnsa(TRUE) END;
		IF c.pqSet THEN ctx.SetPqHybrid(c.pq) END;
		ctx.RequireClientCertificate(TRUE);
		RETURN ctx
	END NewCtx;

	PROCEDURE Fresh (cnsa: BOOLEAN): Config;
		VAR c: Config;
	BEGIN
		NEW(c); c.cnsa := cnsa; c.handshakeMs := 10000; c.ctx := NewCtx(c);
		RETURN c
	END Fresh;

	PROCEDURE FillFiles (ctx: CryptoTLS.Context; IN root, cert, key: ARRAY OF CHAR): INTEGER;
	BEGIN
		IF ~ctx.AddTrustedFile(root) THEN RETURN badRoot
		ELSIF ~ctx.LoadCertificateFile(cert) OR ~ctx.LoadClientCertificateFile(cert) THEN RETURN badCertificate
		ELSIF ~ctx.LoadEcPrivateKeyFile(key) OR ~ctx.LoadClientEcPrivateKeyFile(key) THEN RETURN badKey
		END;
		RETURN ok
	END FillFiles;

	PROCEDURE FillPem (ctx: CryptoTLS.Context; IN root, cert, key: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		IF ~ctx.AddTrustedPem(root) THEN RETURN badRoot
		ELSIF ~ctx.LoadCertificatePem(cert) OR ~ctx.LoadClientCertificatePem(cert) THEN RETURN badCertificate
		ELSIF ~ctx.LoadEcPrivateKeyPem(key) OR ~ctx.LoadClientEcPrivateKeyPem(key) THEN RETURN badKey
		END;
		RETURN ok
	END FillPem;

	PROCEDURE Load* (IN root, cert, key: ARRAY OF CHAR; cnsa: BOOLEAN; OUT c: Config; OUT res: INTEGER);
	(** Корень кластера, сертификат и ключ узла (PEM; ключ ECDSA, SEC1 или PKCS#8) из файлов; cnsa — режим CNSA.
		Имена файлов запоминаются для Rotate. Пост: res = ok — c готов; иначе c = NIL, res — badRoot,
		badCertificate или badKey. *)
	BEGIN
		c := Fresh(cnsa); res := FillFiles(c.ctx, root, cert, key);
		IF res # ok THEN c := NIL
		ELSIF (LEN(root$) < pathLen) & (LEN(cert$) < pathLen) & (LEN(key$) < pathLen) THEN
			c.files := TRUE; c.root := root$; c.cert := cert$; c.key := key$
		END
	END Load;

	PROCEDURE LoadPem* (IN root, cert, key: ARRAY OF SHORTCHAR; cnsa: BOOLEAN; OUT c: Config; OUT res: INTEGER);
	(** Как Load, но корень, сертификат и ключ — текст PEM (Rotate недоступен, есть RotatePem). *)
	BEGIN
		c := Fresh(cnsa); res := FillPem(c.ctx, root, cert, key);
		IF res # ok THEN c := NIL END
	END LoadPem;

	PROCEDURE Match (IN certPem, keyPem: ARRAY OF SHORTCHAR): BOOLEAN;
	(* ключ keyPem — от сертификата certPem: тот же эллиптический ключ (d*G совпадает с открытым ключом сертификата) *)
		VAR cert: CryptoX509.Certificate; curve: CryptoEC.Curve; d, x, y: CryptoEC.BigInt; res: INTEGER;
			ok, same: BOOLEAN; i: INTEGER;
	BEGIN
		cert := CryptoX509.ReadPemChain(certPem, res);
		IF (cert = NIL) OR (cert.ecCurve = NIL) THEN RETURN FALSE END;
		IF ~CryptoX509.ReadPemEcPrivateKey(keyPem, curve, d, res) OR (curve = NIL) THEN RETURN FALSE END;
		IF curve.nbits # cert.ecCurve.nbits THEN RETURN FALSE END;
		CryptoEC.ScalarMulBase(curve, d, x, y, ok);
		IF ~ok THEN RETURN FALSE END;
		same := TRUE;
		FOR i := 0 TO LEN(x) - 1 DO IF (x[i] # cert.ecX[i]) OR (y[i] # cert.ecY[i]) THEN same := FALSE END END;
		RETURN same
	END Match;

	PROCEDURE Slurp (IN path: ARRAY OF CHAR; OUT b: POINTER TO ARRAY OF SHORTCHAR): BOOLEAN;
		VAR fd, n: INTEGER; len: LONGINT;
	BEGIN
		b := NIL; fd := Os.hook.FOpenRead(path);
		IF fd < 0 THEN RETURN FALSE END;
		len := Os.hook.FLength(fd);
		IF (len <= 0) OR (len > 65536) THEN Os.hook.FClose(fd); RETURN FALSE END;
		n := SHORT(len); NEW(b, n + 1);
		n := Os.hook.FReadAt(fd, 0, S.ADR(b[0]), n); Os.hook.FClose(fd);
		IF n < 0 THEN RETURN FALSE END;
		b[n] := 0X;
		RETURN TRUE
	END Slurp;

	PROCEDURE Install (c: Config; ctx: CryptoTLS.Context; res: INTEGER);
	BEGIN
		IF res # ok THEN INC(c.rotateFailed)
		ELSE
			IF ~(mutNoSwap IN mutations) THEN c.ctx := ctx END;
			INC(c.rotations)
		END
	END Install;

	PROCEDURE Rotate* (c: Config; OUT res: INTEGER);
	(** Сменить сертификат и ключ без перезапуска: корень, сертификат и ключ перечитываются из файлов Load.
		Новые соединения идут с новыми, открытые доживают со старыми. Ключ обязан быть от нового сертификата.
		Выделяет память: не из рабочего цикла письма. Пост: res = ok — смена сделана (rotations + 1); иначе (noFiles,
		badRoot, badCertificate, badKey) прежний контекст на месте (rotateFailed + 1). *)
		VAR ctx: CryptoTLS.Context; cert, key: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		IF ~c.files THEN res := noFiles; INC(c.rotateFailed); RETURN END;
		ctx := NewCtx(c); res := FillFiles(ctx, c.root, c.cert, c.key);
		IF (res = ok) & (~Slurp(c.cert, cert) OR ~Slurp(c.key, key) OR ~Match(cert^, key^)) THEN res := badKey END;
		Install(c, ctx, res)
	END Rotate;

	PROCEDURE RotatePem* (c: Config; IN root, cert, key: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Как Rotate, но корень, сертификат и ключ — текст PEM. Пост: как у Rotate. *)
		VAR ctx: CryptoTLS.Context;
	BEGIN
		ctx := NewCtx(c); res := FillPem(ctx, root, cert, key);
		IF (res = ok) & ~Match(cert, key) THEN res := badKey END;
		Install(c, ctx, res)
	END RotatePem;

	PROCEDURE SetPqHybrid* (c: Config; on: BOOLEAN);
	(** Гибрид X25519MLKEM768 вне режима CNSA: по умолчанию включён; выключенный — X25519. До первого соединения. *)
	BEGIN
		c.pq := on; c.pqSet := TRUE; c.ctx.SetPqHybrid(on)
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

	(* --- отзыв --------------------------------------------------------------------------- *)

	PROCEDURE Hdr (IN d: ARRAY OF SHORTCHAR; end: INTEGER; VAR p: INTEGER; OUT tag, len: INTEGER): BOOLEAN;
	(* заголовок DER в d[p ..]: тег и длина; p — на начало содержимого *)
		VAR k, nb: INTEGER;
	BEGIN
		tag := 0; len := 0;
		IF p + 2 > end THEN RETURN FALSE END;
		tag := ORD(d[p]) MOD 256; k := ORD(d[p + 1]) MOD 256; INC(p, 2);
		IF k >= 128 THEN
			nb := k - 128;
			IF (nb = 0) OR (nb > 3) OR (p + nb > end) THEN RETURN FALSE END;
			k := 0; WHILE nb > 0 DO k := k * 256 + ORD(d[p]) MOD 256; INC(p); DEC(nb) END
		END;
		len := k;
		RETURN p + len <= end
	END Hdr;

	PROCEDURE Trim (VAR s: Serial);
	(* без ведущих нулевых байтов (DER добавляет 00 перед старшим битом); хотя бы один байт остаётся *)
		VAR i, k: INTEGER;
	BEGIN
		k := 0; WHILE (k < s.n - 1) & (s.b[k] = 0X) DO INC(k) END;
		IF k > 0 THEN FOR i := 0 TO s.n - k - 1 DO s.b[i] := s.b[i + k] END; DEC(s.n, k) END
	END Trim;

	PROCEDURE SerialOf (cert: CryptoX509.Certificate; OUT s: Serial): BOOLEAN;
	(* номер сертификата из DER его подписанной части: SEQUENCE { [0] версия, INTEGER номер, ... } *)
		VAR p, end, tag, len, i: INTEGER;
	BEGIN
		s.n := 0;
		IF (cert.tbs = NIL) OR (cert.tbsLen <= 0) OR (cert.tbsLen > LEN(cert.tbs^)) THEN RETURN FALSE END;
		end := cert.tbsLen; p := 0;
		IF ~Hdr(cert.tbs^, end, p, tag, len) OR (tag # 30H) THEN RETURN FALSE END;
		IF ~Hdr(cert.tbs^, end, p, tag, len) THEN RETURN FALSE END;
		IF tag = 0A0H THEN INC(p, len); IF ~Hdr(cert.tbs^, end, p, tag, len) THEN RETURN FALSE END END;
		IF (tag # 2) OR (len < 1) OR (len > maxSerial) THEN RETURN FALSE END;
		s.n := len; FOR i := 0 TO len - 1 DO s.b[i] := cert.tbs[p + i] END;
		Trim(s);
		RETURN TRUE
	END SerialOf;

	PROCEDURE Same (IN a, b: Serial): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF a.n # b.n THEN RETURN FALSE END;
		FOR i := 0 TO a.n - 1 DO IF a.b[i] # b.b[i] THEN RETURN FALSE END END;
		RETURN TRUE
	END Same;

	PROCEDURE Listed (c: Config; IN s: Serial): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO c.listed - 1 DO IF Same(c.rev[i], s) THEN RETURN TRUE END END;
		RETURN FALSE
	END Listed;

	PROCEDURE Nibble (ch: SHORTCHAR): INTEGER;
	BEGIN
		IF (ch >= "0") & (ch <= "9") THEN RETURN ORD(ch) - ORD("0")
		ELSIF (ch >= "A") & (ch <= "F") THEN RETURN ORD(ch) - ORD("A") + 10
		ELSIF (ch >= "a") & (ch <= "f") THEN RETURN ORD(ch) - ORD("a") + 10
		END;
		RETURN -1
	END Nibble;

	PROCEDURE ParseLine (IN t: ARRAY OF SHORTCHAR; from, to: INTEGER; OUT s: Serial; OUT got: BOOLEAN): BOOLEAN;
	(* строка t[from .. to-1]: номер (got) или пусто/комментарий (~got); FALSE — не номер *)
		VAR i, k, v, nn: INTEGER; nib: ARRAY 2 * maxSerial OF INTEGER;
	BEGIN
		got := FALSE; s.n := 0; i := from;
		WHILE (i < to) & ((t[i] = " ") OR (t[i] = 9X)) DO INC(i) END;
		IF (i >= to) OR (t[i] = "#") THEN RETURN TRUE END;
		IF (i + 7 <= to) & (CAP(t[i]) = "S") & (CAP(t[i + 1]) = "E") & (CAP(t[i + 2]) = "R") & (CAP(t[i + 3]) = "I")
			& (CAP(t[i + 4]) = "A") & (CAP(t[i + 5]) = "L") & (t[i + 6] = "=") THEN INC(i, 7) END;
		nn := 0;
		WHILE i < to DO
			v := Nibble(t[i]);
			IF v >= 0 THEN
				IF nn >= LEN(nib) THEN RETURN FALSE END;
				nib[nn] := v; INC(nn)
			ELSIF (t[i] # ":") & (t[i] # " ") & (t[i] # 9X) & (t[i] # 0DX) THEN RETURN FALSE
			END;
			INC(i)
		END;
		IF nn = 0 THEN RETURN TRUE END;
		s.n := (nn + 1) DIV 2; k := s.n - 1;
		FOR i := nn - 1 TO 0 BY -1 DO	(* с младшей цифры; нечётное число цифр — старшая половина первого байта 0 *)
			IF (nn - 1 - i) MOD 2 = 0 THEN s.b[k] := SHORT(CHR(nib[i])) ELSE s.b[k] := SHORT(CHR(ORD(s.b[k]) + 16 * nib[i])); DEC(k) END
		END;
		Trim(s); got := TRUE;
		RETURN TRUE
	END ParseLine;

	PROCEDURE Append (VAR l: List; VAR n: INTEGER; IN s: Serial);
		VAR g: List; i: INTEGER;
	BEGIN
		IF (l = NIL) OR (n >= LEN(l^)) THEN
			NEW(g, 2 * n + 16);
			FOR i := 0 TO n - 1 DO g[i] := l[i] END;
			l := g
		END;
		l[n] := s; INC(n)
	END Append;

	PROCEDURE Revoke* (c: Config; IN serial: ARRAY OF CHAR): BOOLEAN;
	(** Добавить в список отозванных номер serial (шестнадцатеричный; как строка файла). Выделяет память.
		Пост: TRUE — добавлен; FALSE — не номер. Живые соединения с этим номером порвутся при следующем обращении. *)
		VAR t: ARRAY 2 * maxSerial + 16 OF SHORTCHAR; s: Serial; got: BOOLEAN; n: INTEGER; l: List;
	BEGIN
		IF LEN(serial$) >= LEN(t) THEN RETURN FALSE END;
		t := SHORT(serial$);
		IF ~ParseLine(t, 0, LEN(t$), s, got) OR ~got THEN RETURN FALSE END;
		n := c.listed; l := c.rev; Append(l, n, s);
		c.rev := l; c.listed := n; INC(c.gen);
		RETURN TRUE
	END Revoke;

	PROCEDURE ReadList (IN path: ARRAY OF CHAR; OUT l: List; OUT n: INTEGER): BOOLEAN;
	(* список из файла; нет файла — пустой; FALSE — не читается как список *)
		VAR fd, k, i, from: INTEGER; len: LONGINT; b: POINTER TO ARRAY OF SHORTCHAR; s: Serial; got: BOOLEAN;
	BEGIN
		l := NIL; n := 0;
		fd := Os.hook.FOpenRead(path);
		IF fd < 0 THEN RETURN TRUE END;
		len := Os.hook.FLength(fd);
		IF (len < 0) OR (len > maxList) THEN Os.hook.FClose(fd); RETURN FALSE END;
		k := SHORT(len); NEW(b, k + 1);
		IF k > 0 THEN k := Os.hook.FReadAt(fd, 0, S.ADR(b[0]), k) END;
		Os.hook.FClose(fd);
		IF k < 0 THEN RETURN FALSE END;
		b[k] := 0X; from := 0; i := 0;
		WHILE i <= k DO
			IF (i = k) OR (b[i] = 0AX) THEN
				IF ~ParseLine(b^, from, i, s, got) THEN RETURN FALSE END;
				IF got THEN Append(l, n, s) END;
				from := i + 1
			END;
			INC(i)
		END;
		RETURN TRUE
	END ReadList;

	PROCEDURE Rescan* (c: Config; OUT res: INTEGER);
	(** Перечитать файл списка отозванных (RevokeFile). Выделяет память. Пост: res = ok — список заменён (поколение
		сменилось: живые соединения сверятся при следующем обращении); badList — файл не прочитан, список прежний;
		noFiles — файл не задан. *)
		VAR l: List; n: INTEGER;
	BEGIN
		IF c.revFile = "" THEN res := noFiles; RETURN END;
		IF ReadList(c.revFile, l, n) THEN c.rev := l; c.listed := n; INC(c.gen); res := ok ELSE res := badList END
	END Rescan;

	PROCEDURE RevokeFile* (c: Config; IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Список отозванных — файл path (по номеру в строке; нет файла — список пуст); запоминается для Rescan.
		Пост: res = ok — список прочитан; badList — в файле не номер (прежний список на месте). *)
	BEGIN
		IF LEN(path$) >= pathLen THEN res := badList; RETURN END;
		c.revFile := path$; Rescan(c, res)
	END RevokeFile;

	(* --- канал --------------------------------------------------------------------------- *)

	PROCEDURE Fail (l: Link);
	BEGIN
		IF ~l.failed THEN l.failed := TRUE; INC(l.c.failed) END
	END Fail;

	PROCEDURE Reject (l: Link);
	(* отвергнут отзывом *)
	BEGIN
		IF ~l.failed THEN INC(l.c.revoked) END;
		Fail(l)
	END Reject;

	PROCEDURE Check (l: Link);
	(* рукопожатие завершено — проверить вторую сторону один раз; у проверенного — заново, когда сменился список *)
		VAR cert: CryptoX509.Certificate;
	BEGIN
		IF l.failed THEN RETURN END;
		IF l.verified THEN
			IF l.seen # l.c.gen THEN
				l.seen := l.c.gen;
				IF ~(mutNoLiveRevoke IN mutations) & ~(mutNoRevoke IN mutations) & Listed(l.c, l.serial) THEN Reject(l) END
			END;
			RETURN
		END;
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
		IF ~SerialOf(cert, l.serial) THEN Fail(l); RETURN END;
		IF ~(mutNoRevoke IN mutations) & Listed(l.c, l.serial) THEN Reject(l); RETURN END;
		l.seen := l.c.gen; l.verified := TRUE; INC(l.c.ready)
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
		Check(l);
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

	PROCEDURE HexOf (IN s: Serial; OUT hex: ARRAY OF CHAR);
	(* шестнадцатеричный, прописные, без ведущих нулей (как в списке отозванных); хотя бы одна цифра *)
		VAR i, k: INTEGER; d: ARRAY 17 OF CHAR;
	BEGIN
		hex := ""; d := "0123456789ABCDEF";
		IF 2 * s.n >= LEN(hex) THEN RETURN END;
		k := 0;
		FOR i := 0 TO s.n - 1 DO
			hex[k] := d[ORD(s.b[i]) DIV 16]; hex[k + 1] := d[ORD(s.b[i]) MOD 16]; INC(k, 2)
		END;
		i := 0; WHILE (i < k - 1) & (hex[i] = "0") DO INC(i) END;
		IF i > 0 THEN FOR k := 0 TO 2 * s.n - i - 1 DO hex[k] := hex[k + i] END END;
		hex[2 * s.n - i] := 0X
	END HexOf;

	PROCEDURE PeerSerial* (l: ActorVSec.Link; OUT hex: ARRAY OF CHAR);
	(** Серийный номер сертификата второй стороны канала l, шестнадцатеричный, прописные, без ведущих нулей (как в
		списке отозванных); "" — рукопожатие не завершено или канала нет (l = NIL). *)
	BEGIN
		hex := "";
		IF l = NIL THEN RETURN END;
		WITH l: Link DO IF l.verified THEN HexOf(l.serial, hex) END ELSE END
	END PeerSerial;

	PROCEDURE SerialOfPem* (IN pem: ARRAY OF SHORTCHAR; OUT hex: ARRAY OF CHAR): BOOLEAN;
	(** Серийный номер первого сертификата текста PEM (шестнадцатеричный, как в списке отозванных) — по нему строку
		списка и пишут. Пост: FALSE — текст не сертификат или номер длиннее 31 байта. *)
		VAR cert: CryptoX509.Certificate; res: INTEGER; s: Serial;
	BEGIN
		hex := "";
		cert := CryptoX509.ReadPemChain(pem, res);
		IF (cert = NIL) OR ~SerialOf(cert, s) THEN RETURN FALSE END;
		HexOf(s, hex);
		RETURN hex # ""
	END SerialOfPem;

	PROCEDURE SerialOfFile* (IN path: ARRAY OF CHAR; OUT hex: ARRAY OF CHAR): BOOLEAN;
	(** Как SerialOfPem, но сертификат — из файла path. *)
		VAR fd, n: INTEGER; len: LONGINT; b: POINTER TO ARRAY OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		hex := "";
		fd := Os.hook.FOpenRead(path);
		IF fd < 0 THEN RETURN FALSE END;
		len := Os.hook.FLength(fd);
		IF (len <= 0) OR (len > 65536) THEN Os.hook.FClose(fd); RETURN FALSE END;
		n := SHORT(len); NEW(b, n + 1);
		n := Os.hook.FReadAt(fd, 0, S.ADR(b[0]), n); Os.hook.FClose(fd);
		IF n < 0 THEN RETURN FALSE END;
		b[n] := 0X;
		ok := SerialOfPem(b^, hex);
		RETURN ok
	END SerialOfFile;

	PROCEDURE Signal* (c: Config; IN path: ARRAY OF CHAR; OUT acted: BOOLEAN);
	(** Сигнал — файл path: когда его содержимое (до 31 знака) стало другим, сделать Rotate (если Config из файлов) и
		Rescan (если задан файл списка). Смотрит файл не чаще раза в 100 мс; без перемен не выделяет память.
		Пост: acted — сигнал принят (итоги — rotations, rotateFailed, revoked, listed). *)
		VAR now: LONGINT; fd, n, res: INTEGER; t: ARRAY 32 OF SHORTCHAR;
	BEGIN
		acted := FALSE; now := Os.hook.NowMs();
		IF now - c.sigAt < signalMs THEN RETURN END;
		c.sigAt := now;
		fd := Os.hook.FOpenRead(path);
		IF fd < 0 THEN RETURN END;
		n := Os.hook.FReadAt(fd, 0, S.ADR(t[0]), LEN(t) - 1); Os.hook.FClose(fd);
		IF n < 0 THEN n := 0 END;
		t[n] := 0X;
		IF t = c.sigSeen THEN RETURN END;
		FOR n := 0 TO LEN(t) - 1 DO c.sigSeen[n] := t[n] END;
		IF c.files THEN Rotate(c, res) END;
		IF c.revFile # "" THEN Rescan(c, res) END;
		acted := TRUE
	END Signal;

	PROCEDURE Negotiated* (l: ActorVSec.Link; OUT suite, group: INTEGER);
	(** Набор шифров и группа обмена ключами канала l (коды RFC); 0 — рукопожатие не завершено. *)
	BEGIN
		suite := 0; group := 0;
		WITH l: Link DO IF l.verified THEN l.s.Negotiated(suite, group) END ELSE END
	END Negotiated;

END ActorVTls.
