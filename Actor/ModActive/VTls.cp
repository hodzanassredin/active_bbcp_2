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
	режиме (Write, Flush, Recv) сверка не выделяет память.

	Срок сертификата (ADR 0104): CryptoTLS проверяет notBefore и notAfter каждого сертификата цепочки второй стороны
	при рукопожатии (CryptoX509.VerifyChain); рукопожатие с истёкшим или ещё не начавшимся сертификатом обрывается
	(failed), канал не открывается. Срок собственного сертификата узла — ниже (ADR 0118); Rotate подставляет новый.

	Срок на живом соединении (ADR 0111): проверенное соединение раз в expiryMs сверяет срок цепочки второй стороны
	с часами хоста (CryptoX509.ChainDates, без подписей и выделений); истёкший сертификат рвёт соединение (счётчик
	expired, входит в failed).

	Срок собственного сертификата (ADR 0118): узел сверяет срок своей цепочки (лист и центры из файла) тем же
	ChainDates при открытии канала (Client, Server) и раз в expiryMs на живом. Вышел срок — канал не открывается или
	рвётся (ownExpired, входит в failed; why называет причину): вторая сторона отказала бы так же, а узел с часами,
	ушедшими вперёд, иначе не знал бы, почему соседи его не принимают. Открытый канал держит сертификат, с которым
	открыт; Rotate подставляет новый для новых каналов. Порча mutNoOwnExpiry (11).

	Центры цепочки (ADR 0118): отзыв сверяется у каждого звена проверенного пути второй стороны (лист и все
	промежуточные центры, CryptoX509.ChainPath), а не только у листа: номер центра в CRL его издателя (корня или
	вышестоящего центра) отвергает всю цепочку под ним, при рукопожатии и на живом соединении. Глубина — SetMaxDepth
	(по умолчанию 8 центров между листом и корнем, предел CryptoX509); глубже — отказ tooDeep. Подпись, срок и pathLen
	каждого звена проверяет CryptoX509.VerifyChain. Порчи mutNoCaRevoke (9), mutNoDepthLimit (10).

	CRL (RevokeCrl, RevokeCrlFile; ADR 0104, 0111): список отзыва (PEM, RFC 5280) разбирается CryptoX509, проверяется —
	издатель среди корней Config или промежуточных центров (AddIssuers; цепочка собственного сертификата узла в Load,
	LoadPem, Rotate учитывается сама), центр может подписывать списки (CA, cRLSign), подпись (ECDSA, RSA), срок
	(thisUpdate, nextUpdate) — и его номера входят в список отозванных вместе с именем издателя: номер из списка
	издателя X отзывает только сертификат, выданный X. Один текст или файл может нести списки нескольких издателей
	подряд; он заменяет прежние CRL целиком (RevokeFile и Revoke не меняются, Rescan перечитывает оба файла).
	Непроверенный CRL (любой из блоков) не принимается, прежние остаются.

	Отозванный центр снят из набора (ADR 0134): центр, чей номер (или номер центра над ним на пути до корня) в списке
	отозванных или в CRL своего издателя, не издатель CRL; его список из текста отбрасывается (crlDropped), единственный
	в тексте — crlUntrusted. Прежние CRL издателей, которых в новом тексте нет, при этой проверке учитываются: иначе
	держатель ключа отозванного центра заменил бы список корня своим и вернул бы себе доверие. Набор не изменяется —
	issuerCount и issuerRevoked пересчитываются после каждой смены списков (Refresh, в потоке администратора), а
	каналы читают только списки: рукопожатие, начатое во время смены, сверяется по списку, чьё поколение прочитано до
	сверки (Check). Порчи mutNoIssuerDrop (12), mutNoCarry (13). *)

	IMPORT S := SYSTEM, Os, VOs := ActorVOs, Dates := CryptoAosDates, CryptoTLS, CryptoTLSPush, CryptoX509, CryptoEC, ActorVSec;

	CONST
		ioCap = 32768;
		nameLen = 64;
		(** коды Load и LoadPem *)
		ok* = 0; badRoot* = 1; badCertificate* = 2; badKey* = 3;
		noFiles* = 4;	(** Rotate: Config загружен не из файлов *)
		badList* = 5;	(** RevokeFile, Rescan: список не читается или в нём не шестнадцатеричный номер *)
		badCrl* = 6;	(** RevokeCrl, RevokeCrlFile, Rescan: нет CRL в тексте или файле, он не разбирается или не читается файл *)
		crlUntrusted* = 7;	(** CRL: издатель не из корней Config, корень не может подписывать списки или подпись не сходится *)
		crlStale* = 8;	(** CRL: срок списка вышел (nextUpdate) или ещё не начался (thisUpdate) *)
		badIssuer* = 9;	(** AddIssuers: в тексте нет сертификата центра или центр не ведёт к корню Config *)
		pathLen = 512;
		maxSerial = 32;	(* байт номера; номер сертификата — до 20 *)
		maxList = 1048576;
		maxIssuers = 16;	(* промежуточных центров Config *)
		maxPath = 10;	(* звеньев пути проверенной цепочки: лист и до девяти центров (предел CryptoX509 — восемь центров между листом и корнем) *)
		defDepth = 8;	(* промежуточных центров в цепочке второй стороны по умолчанию (SetMaxDepth) *)
		expiryMs = 250;	(* как часто живое соединение сверяет срок цепочки *)
		signalMs = 100;	(* как часто Signal смотрит файл *)
		(** порчи для тестов *)
		mutNoNameCheck* = 0;	(** имя в сертификате сервера не сверяется (ни здесь, ни через SNI в CryptoX509) *)
		mutNoKeep* = 1;	(** очереди сессии отпускаются, когда пусты (выделение на каждую пачку) *)
		mutNoSwap* = 2;	(** Rotate читает новые файлы, но прежний контекст остаётся: новые соединения со старым сертификатом *)
		mutNoRevoke* = 3;	(** отзыв не проверяется: сертификат из списка принимается *)
		mutNoLiveRevoke* = 4;	(** список сверяется только при рукопожатии: живое соединение отозванного не рвётся *)
		mutNoExpiry* = 5;	(** CryptoTLS не проверяет срок сертификатов второй стороны (AllowOutdated) *)
		mutNoCrlCheck* = 6;	(** CRL принимается без проверки подписи и срока *)
		mutNoLiveExpiry* = 7;	(** срок проверяется только при рукопожатии: живое соединение с истёкшим сертификатом не рвётся *)
		mutCrlAnyIssuer* = 8;	(** номер из CRL отзывает сертификат любого издателя, а не только выданный этим издателем *)
		mutNoCaRevoke* = 9;	(** отзыв проверяется только у листа: отозванный промежуточный центр цепочки не мешает *)
		mutNoDepthLimit* = 10;	(** SetMaxDepth не действует: глубина цепочки второй стороны ограничена только CryptoX509 *)
		mutNoOwnExpiry* = 11;	(** срок собственного сертификата узла не сверяется (ни при открытии, ни на живом соединении) *)
		mutNoIssuerDrop* = 12;	(** отозванный центр остаётся в наборе: его CRL принимается (ADR 0134) *)
		mutNoCarry* = 13;	(** при проверке центров прежние CRL других издателей не учитываются (ADR 0134) *)
		mutNoAdminLock* = 14;	(** вызовы администратора из разных потоков не сериализуются (ADR 0146) *)
		mutGenLate* = 15;	(** Check читает поколение списков после сверки: смена списка посреди сверки теряется (ADR 0134, 0159) *)

	TYPE
		Serial = RECORD n: INTEGER; b: ARRAY maxSerial OF SHORTCHAR END;
		List = POINTER TO ARRAY OF Serial;
		Name = POINTER TO ARRAY OF SHORTCHAR;
		CrlSet = RECORD issuer: Name; iLen, n: INTEGER; s: List; by: CryptoX509.Certificate END;	(* принятый CRL одного издателя; by — центр, подписавший его (NIL — корень) *)
		CrlSets = POINTER TO ARRAY OF CrlSet;

		Config* = POINTER TO LIMITED RECORD (ActorVSec.Config)
			cnsa-: BOOLEAN;
			handshakeMs*: INTEGER;	(** срок рукопожатия; по умолчанию 10000 *)
			ready-, failed-: LONGINT;	(** рукопожатий прошло; каналов отвергнуто (рукопожатие, проверка, срок, запись) *)
			rotations-, rotateFailed-: LONGINT;	(** смен сертификата и ключа удалось; не удалось *)
			revoked-: LONGINT;	(** каналов отвергнуто отзывом: при рукопожатии и живых, порванных сменой списка (входят в failed) *)
			listed-: INTEGER;	(** номеров в списке отозванных (файл и Revoke) *)
			crlListed-: INTEGER;	(** номеров, пришедших из CRL (сверх listed; по всем издателям) *)
			expired-: LONGINT;	(** живых каналов, порванных истёкшим сроком сертификата (входят в failed) *)
			ownExpired-, tooDeep-: LONGINT;	(** каналов не открыто или порвано: собственный сертификат вышел из срока; цепочка второй стороны глубже предела (входят в failed) *)
			why-: ARRAY 64 OF CHAR;	(** причина последнего отказа из ownExpired, expired, revoked, tooDeep *)
			skewDays*: INTEGER;	(** только для тестов: сдвиг часов этого узла в днях *)
			maxDepth: INTEGER;
			issuerCount-: INTEGER;	(** промежуточных центров, которым верит Config (AddIssuers), без отозванных *)
			issuerRevoked-: INTEGER;	(** известных центров, снятых из набора: сам центр или центр над ним в списке отозванных (ADR 0134) *)
			crlDropped-: LONGINT;	(** CRL, не принятых из присланного текста: его издатель отозван (ADR 0134) *)
			issuerTotal: INTEGER;
			crlUpdates-, crlFailed-: LONGINT;	(** CRL принято; отвергнуто *)
			ctx: CryptoTLS.Context;
			roots, issuers: CryptoX509.Certificate;	(* корни Config и промежуточные центры: ими проверяется CRL *)
			own: CryptoX509.Certificate;	(* собственный сертификат узла с цепочкой из файла: лист, затем центры *)
			crls: CrlSets; crlFile: ARRAY pathLen OF CHAR;
			pq, pqSet: BOOLEAN;
			files: BOOLEAN; root, cert, key, revFile: ARRAY pathLen OF CHAR;
			rev: List; gen: INTEGER;	(* список и его поколение; живое соединение сверяется, когда поколение сменилось *)
			sigSeen: ARRAY 32 OF SHORTCHAR; sigAt: LONGINT;
			adm: VOs.Mutex; admOk: BOOLEAN	(* замок вызовов администратора (ADR 0146); admOk = FALSE — платформа без нитей *)
		END;

		Link = POINTER TO RECORD (ActorVSec.Link)
			c: Config;
			s: CryptoTLSPush.Session;
			client, verified, failed, eof: BOOLEAN;
			expect, peer: ARRAY nameLen OF CHAR;
			serial: Serial; seen: INTEGER;
			path: ARRAY maxPath OF CryptoX509.Certificate; ser: ARRAY maxPath OF Serial; pathN: INTEGER;	(* проверенный путь второй стороны *)
			own: CryptoX509.Certificate;	(* собственный сертификат на момент открытия *)
			peerCert: CryptoX509.Certificate; lookAt: LONGINT;
			born: LONGINT;
			io: ARRAY ioCap OF BYTE
		END;

	VAR
		mutations*: SET;
		clockSkewDays*: INTEGER;	(** только для тестов: сдвиг часов хоста в днях при проверке срока живого соединения *)
		testPause*: PROCEDURE;	(** только для тестов: зовётся в AddIssuers между поиском известного центра и вставкой *)
		testCheckPause*: PROCEDURE (c: Config);	(** только для тестов: зовётся в Check между сверкой нового канала и отметкой поколения *)

	(* --- настройка --------------------------------------------------------------------- *)

	PROCEDURE NewCtx (c: Config): CryptoTLS.Context;
		VAR ctx: CryptoTLS.Context;
	BEGIN
		ctx := CryptoTLS.NewContext();
		IF c.cnsa THEN ctx.SetCnsa(TRUE) END;
		IF c.pqSet THEN ctx.SetPqHybrid(c.pq) END;
		ctx.RequireClientCertificate(TRUE);
		IF mutNoExpiry IN mutations THEN ctx.AllowOutdated(TRUE) END;
		RETURN ctx
	END NewCtx;

	PROCEDURE Fresh (cnsa: BOOLEAN): Config;
		VAR c: Config;
	BEGIN
		NEW(c); c.cnsa := cnsa; c.handshakeMs := 10000; c.maxDepth := defDepth; c.ctx := NewCtx(c);
		c.admOk := (VOs.hook # NIL) & VOs.hook.MutexInit(c.adm);
		RETURN c
	END Fresh;

	PROCEDURE FillFiles (ctx: CryptoTLS.Context; IN root, cert, key: ARRAY OF CHAR): INTEGER;
	BEGIN
		IF ~ctx.AddTrustedFile(root) THEN RETURN badRoot
		ELSIF ~ctx.LoadCertificateFile(cert) OR ~ctx.LoadClientCertificateFile(cert) THEN RETURN badCertificate
		ELSIF ~(ctx.LoadEcPrivateKeyFile(key) & ctx.LoadClientEcPrivateKeyFile(key))
				& ~(ctx.LoadSlhDsaPrivateKeyFile(key, "") & ctx.LoadClientSlhDsaPrivateKeyFile(key, "")) THEN RETURN badKey
		END;
		RETURN ok
	END FillFiles;

	PROCEDURE FillPem (ctx: CryptoTLS.Context; IN root, cert, key: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		IF ~ctx.AddTrustedPem(root) THEN RETURN badRoot
		ELSIF ~ctx.LoadCertificatePem(cert) OR ~ctx.LoadClientCertificatePem(cert) THEN RETURN badCertificate
		ELSIF ~(ctx.LoadEcPrivateKeyPem(key) & ctx.LoadClientEcPrivateKeyPem(key))
				& ~(ctx.LoadSlhDsaPrivateKeyPem(key, "") & ctx.LoadClientSlhDsaPrivateKeyPem(key, "")) THEN RETURN badKey
		END;
		RETURN ok
	END FillPem;

	PROCEDURE Current (IN certPem: ARRAY OF SHORTCHAR): BOOLEAN;
	(* сертификат читается и сейчас в сроке (notBefore <= сейчас <= notAfter) *)
		VAR cert: CryptoX509.Certificate; res: INTEGER;
	BEGIN
		cert := CryptoX509.ReadPemChain(certPem, res);
		RETURN (cert # NIL) & CryptoX509.Verify(cert, {})
	END Current;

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

	(* --- промежуточные центры -------------------------------------------------------------- *)

	PROCEDURE SameRaw (a, b: CryptoX509.Certificate): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF (a.raw = NIL) OR (b.raw = NIL) OR (a.rawLen # b.rawLen) THEN RETURN FALSE END;
		FOR i := 0 TO a.rawLen - 1 DO IF a.raw[i] # b.raw[i] THEN RETURN FALSE END END;
		RETURN TRUE
	END SameRaw;

	PROCEDURE ^ Refresh (c: Config);

	PROCEDURE DoAddIssuers (c: Config; IN pem: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Верить промежуточным центрам из текста PEM как издателям CRL: каждый сертификат центра (basicConstraints CA) должен
		вести к корню Config по цепочке из того же текста (подписи, сроки, pathLen — CryptoX509.VerifyChain); прочие
		сертификаты текста (лист узла) пропускаются. Центр, которому Config уже верит, не удваивается. Выделяет память.
		Пост: res = ok — принят хотя бы один центр или все уже известны; badIssuer — в тексте нет сертификата центра,
		ведущего к корню; прежние центры на месте. *)
		VAR chain, x, nx: CryptoX509.Certificate; r, err: INTEGER; known, took: BOOLEAN; y: CryptoX509.Certificate;
			add: ARRAY maxIssuers OF CryptoX509.Certificate; n, i: INTEGER;
	BEGIN
		res := badIssuer; n := 0; took := FALSE;
		chain := CryptoX509.ReadPemChain(pem, r);
		x := chain;
		WHILE (x # NIL) & (n < maxIssuers) DO
			IF x.isCA & CryptoX509.VerifyChain(x, chain, c.roots, "", {}, err) THEN
				known := FALSE; y := c.issuers;
				WHILE (y # NIL) & ~known DO known := (y.rawLen = x.rawLen) & SameRaw(y, x); y := y.next END;
				IF known THEN took := TRUE ELSE add[n] := x; INC(n) END
			END;
			x := x.next
		END;
		IF testPause # NIL THEN testPause END;
		FOR i := 0 TO n - 1 DO
			IF c.issuerTotal < maxIssuers THEN
				add[i].next := c.issuers; c.issuers := add[i]; INC(c.issuerTotal); took := TRUE
			END
		END;
		Refresh(c);
		IF took THEN res := ok END
	END DoAddIssuers;

	PROCEDURE Learn (c: Config; IN certPem: ARRAY OF SHORTCHAR);
	(* промежуточные центры из цепочки собственного сертификата узла; неудача не ошибка: центров может не быть *)
		VAR res: INTEGER;
	BEGIN
		DoAddIssuers(c, certPem, res)
	END Learn;

	PROCEDURE RootsOf (IN pem: ARRAY OF SHORTCHAR): CryptoX509.Certificate;
		VAR res: INTEGER;
	BEGIN
		RETURN CryptoX509.ReadPemChain(pem, res)
	END RootsOf;

	PROCEDURE RootsOfFile (IN path: ARRAY OF CHAR): CryptoX509.Certificate;
		VAR b: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		IF Slurp(path, b) THEN RETURN RootsOf(b^) END;
		RETURN NIL
	END RootsOfFile;

	PROCEDURE Load* (IN root, cert, key: ARRAY OF CHAR; cnsa: BOOLEAN; OUT c: Config; OUT res: INTEGER);
	(** Корень кластера, сертификат и ключ узла (PEM; ключ ECDSA, SEC1 или PKCS#8, либо SLH-DSA, PKCS#8) из файлов; cnsa — режим CNSA.
		Имена файлов запоминаются для Rotate. Пост: res = ok — c готов; иначе c = NIL, res — badRoot,
		badCertificate или badKey. *)
		VAR b: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		c := Fresh(cnsa); res := FillFiles(c.ctx, root, cert, key);
		IF res = ok THEN
			c.roots := RootsOfFile(root);
			IF Slurp(cert, b) THEN Learn(c, b^); c.own := RootsOf(b^) END
		END;
		IF res # ok THEN c := NIL
		ELSIF (LEN(root$) < pathLen) & (LEN(cert$) < pathLen) & (LEN(key$) < pathLen) THEN
			c.files := TRUE; c.root := root$; c.cert := cert$; c.key := key$
		END
	END Load;

	PROCEDURE LoadPem* (IN root, cert, key: ARRAY OF SHORTCHAR; cnsa: BOOLEAN; OUT c: Config; OUT res: INTEGER);
	(** Как Load, но корень, сертификат и ключ — текст PEM (Rotate недоступен, есть RotatePem). *)
	BEGIN
		c := Fresh(cnsa); res := FillPem(c.ctx, root, cert, key);
		IF res # ok THEN c := NIL ELSE c.roots := RootsOf(root); Learn(c, cert); c.own := RootsOf(cert) END
	END LoadPem;

	PROCEDURE Match (IN certPem, keyPem: ARRAY OF SHORTCHAR): BOOLEAN;
	(* ключ keyPem — от сертификата certPem: тот же эллиптический ключ (d*G совпадает с открытым ключом сертификата) или
	   тот же ключ SLH-DSA (PK.seed || PK.root закрытого ключа равно открытому ключу сертификата) *)
		VAR cert: CryptoX509.Certificate; curve: CryptoEC.Curve; d, x, y: CryptoEC.BigInt; res: INTEGER;
			ok, same: BOOLEAN; i: INTEGER; slh: CryptoX509.SlhDsaKey; slhSet: INTEGER;
	BEGIN
		cert := CryptoX509.ReadPemChain(certPem, res);
		IF (cert # NIL) & (cert.keyType = CryptoX509.KeySlhDsa) THEN
			IF ~CryptoX509.ReadPemSlhDsaPrivateKey(keyPem, slhSet, slh, res) OR (slhSet # cert.slhdsaSet) THEN RETURN FALSE END;
			same := TRUE;
			FOR i := 0 TO LEN(cert.slhdsaKey^) - 1 DO
				IF slh[LEN(slh^) DIV 2 + i] # cert.slhdsaKey[i] THEN same := FALSE END
			END;
			RETURN same
		END;
		IF (cert = NIL) OR (cert.ecCurve = NIL) THEN RETURN FALSE END;
		IF ~CryptoX509.ReadPemEcPrivateKey(keyPem, curve, d, res) OR (curve = NIL) THEN RETURN FALSE END;
		IF curve.nbits # cert.ecCurve.nbits THEN RETURN FALSE END;
		CryptoEC.ScalarMulBase(curve, d, x, y, ok);
		IF ~ok THEN RETURN FALSE END;
		same := TRUE;
		FOR i := 0 TO LEN(x) - 1 DO IF (x[i] # cert.ecX[i]) OR (y[i] # cert.ecY[i]) THEN same := FALSE END END;
		RETURN same
	END Match;

	PROCEDURE Install (c: Config; ctx: CryptoTLS.Context; roots: CryptoX509.Certificate; IN cert: ARRAY OF SHORTCHAR;
			res: INTEGER);
	BEGIN
		IF res # ok THEN INC(c.rotateFailed)
		ELSE
			IF ~(mutNoSwap IN mutations) THEN c.ctx := ctx; c.roots := roots; Learn(c, cert); c.own := RootsOf(cert); Refresh(c) END;
			INC(c.rotations)
		END
	END Install;

	PROCEDURE DoRotate (c: Config; OUT res: INTEGER);
	(** Сменить сертификат и ключ без перезапуска: корень, сертификат и ключ перечитываются из файлов Load.
		Новые соединения идут с новыми, открытые доживают со старыми. Новый сертификат обязан быть в сроке (иначе
		badCertificate: узел, сменивший сертификат на просроченный, не открыл бы ни одного соединения), ключ — от него.
		Выделяет память: не из рабочего цикла письма. Пост: res = ok — смена сделана (rotations + 1); иначе (noFiles,
		badRoot, badCertificate, badKey) прежний контекст на месте (rotateFailed + 1). *)
		VAR ctx: CryptoTLS.Context; cert, key: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		IF ~c.files THEN res := noFiles; INC(c.rotateFailed); RETURN END;
		ctx := NewCtx(c); res := FillFiles(ctx, c.root, c.cert, c.key);
		IF (res = ok) & ~Slurp(c.cert, cert) THEN res := badCertificate END;
		IF (res = ok) & ~Current(cert^) THEN res := badCertificate END;
		IF (res = ok) & (~Slurp(c.key, key) OR ~Match(cert^, key^)) THEN res := badKey END;
		IF cert = NIL THEN Install(c, ctx, RootsOfFile(c.root), "", res) ELSE Install(c, ctx, RootsOfFile(c.root), cert^, res) END
	END DoRotate;

	PROCEDURE DoRotatePem (c: Config; IN root, cert, key: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Как Rotate, но корень, сертификат и ключ — текст PEM. Пост: как у Rotate. *)
		VAR ctx: CryptoTLS.Context;
	BEGIN
		ctx := NewCtx(c); res := FillPem(ctx, root, cert, key);
		IF (res = ok) & ~Current(cert) THEN res := badCertificate END;
		IF (res = ok) & ~Match(cert, key) THEN res := badKey END;
		Install(c, ctx, RootsOf(root), cert, res)
	END DoRotatePem;

	PROCEDURE DoSetMaxDepth (c: Config; n: INTEGER);
	(** Предел глубины цепочки второй стороны: не больше n промежуточных центров между листом и корнем Config (0 — только
		сертификаты, выданные корнем). По умолчанию 8 — предел CryptoX509; больше 8 не задать (n ограничивается 0..8).
		Цепочка глубже отвергается после рукопожатия (tooDeep, failed). Действует на соединения, у которых рукопожатие ещё не
		проверено. *)
	BEGIN
		IF n < 0 THEN n := 0 ELSIF n > defDepth THEN n := defDepth END;
		c.maxDepth := n
	END DoSetMaxDepth;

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

	PROCEDURE SameName (a: Name; aLen: INTEGER; b: Name; bLen: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF (a = NIL) OR (b = NIL) OR (aLen # bLen) OR (aLen > LEN(a^)) OR (bLen > LEN(b^)) THEN RETURN FALSE END;
		FOR i := 0 TO aLen - 1 DO IF a[i] # b[i] THEN RETURN FALSE END END;
		RETURN TRUE
	END SameName;

	PROCEDURE ListedIn (c: Config; sets: CrlSets; IN s: Serial; iss: Name; issLen: INTEGER): BOOLEAN;
	(* номер в списке отозванных (любой издатель) или в CRL издателя iss из sets (с mutCrlAnyIssuer — в любом CRL).
	   Список и счётчик читаются снимком: Rescan и Revoke подменяют их из другого потока; хвост снимка пуст (n = 0) *)
		VAR i, k, cnt: INTEGER; rv: List;
	BEGIN
		rv := c.rev; cnt := c.listed;
		IF rv = NIL THEN cnt := 0 ELSIF cnt > LEN(rv^) THEN cnt := LEN(rv^) END;
		FOR i := 0 TO cnt - 1 DO IF Same(rv[i], s) THEN RETURN TRUE END END;
		IF sets # NIL THEN
			FOR k := 0 TO LEN(sets^) - 1 DO
				IF (mutCrlAnyIssuer IN mutations) OR SameName(sets[k].issuer, sets[k].iLen, iss, issLen) THEN
					FOR i := 0 TO sets[k].n - 1 DO IF Same(sets[k].s[i], s) THEN RETURN TRUE END END
				END
			END
		END;
		RETURN FALSE
	END ListedIn;

	PROCEDURE Listed (c: Config; IN s: Serial; iss: Name; issLen: INTEGER): BOOLEAN;
	BEGIN
		RETURN ListedIn(c, c.crls, s, iss, issLen)
	END Listed;

	PROCEDURE IsDead (c: Config; view: CrlSets; x: CryptoX509.Certificate): BOOLEAN;
	(* центр x снят из набора: он сам или любой центр его пути до корня (по центрам Config) в списке отозванных или в
	   CRL своего издателя из view; путь не собирается — не отозван (как раньше). Без этого CRL, подписанный отозванным
	   центром, принимался бы: тот, кто держит его ключ, вернул бы себе доверие, заменив список корня своим *)
		VAR p: ARRAY maxPath OF CryptoX509.Certificate; n, i: INTEGER; s: Serial;
	BEGIN
		IF mutNoIssuerDrop IN mutations THEN RETURN FALSE END;
		IF ~CryptoX509.ChainPath(x, c.issuers, c.roots, p, n) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO
			IF SerialOf(p[i], s) & ListedIn(c, view, s, p[i].issuerRaw, p[i].issuerLen) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END IsDead;

	PROCEDURE Refresh (c: Config);
	(* issuerCount и issuerRevoked по нынешним спискам (c.rev, c.crls) *)
		VAR y: CryptoX509.Certificate; live, dead: INTEGER;
	BEGIN
		live := 0; dead := 0; y := c.issuers;
		WHILE y # NIL DO
			IF IsDead(c, c.crls, y) THEN INC(dead) ELSE INC(live) END;
			y := y.next
		END;
		c.issuerCount := live; c.issuerRevoked := dead
	END Refresh;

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

	PROCEDURE DoRevoke (c: Config; IN serial: ARRAY OF CHAR): BOOLEAN;
	(** Добавить в список отозванных номер serial (шестнадцатеричный; как строка файла). Выделяет память.
		Пост: TRUE — добавлен; FALSE — не номер. Живые соединения с этим номером порвутся при следующем обращении. *)
		VAR t: ARRAY 2 * maxSerial + 16 OF SHORTCHAR; s: Serial; got: BOOLEAN; n: INTEGER; l: List;
	BEGIN
		IF LEN(serial$) >= LEN(t) THEN RETURN FALSE END;
		t := SHORT(serial$);
		IF ~ParseLine(t, 0, LEN(t$), s, got) OR ~got THEN RETURN FALSE END;
		n := c.listed; l := c.rev; Append(l, n, s);
		c.rev := l; c.listed := n; INC(c.gen); Refresh(c);
		RETURN TRUE
	END DoRevoke;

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

	PROCEDURE CheckIssuers (c: Config; k: CryptoX509.Crl; OUT by: CryptoX509.Certificate): INTEGER;
	(* CRL выдан одним из корней или промежуточных центров Config: Ok (by — центр; NIL — корень) или код CryptoX509
	   самой близкой неудачи *)
		VAR r: CryptoX509.Certificate; e, best, pass: INTEGER;
	BEGIN
		best := CryptoX509.ErrUntrusted; e := CryptoX509.ErrUntrusted; by := NIL;
		FOR pass := 0 TO 1 DO
			IF pass = 0 THEN r := c.roots ELSE r := c.issuers END;
			WHILE (r # NIL) & (e # CryptoX509.Ok) DO
				e := CryptoX509.CheckCrl(k, r, {});
				IF (e # CryptoX509.Ok) & (e # CryptoX509.ErrUntrusted) THEN best := e END;
				IF (e = CryptoX509.Ok) & (pass = 1) THEN by := r END;
				r := r.next
			END
		END;
		IF e # CryptoX509.Ok THEN e := best END;
		RETURN e
	END CheckIssuers;

	PROCEDURE View (old, new: CrlSets): CrlSets;
	(* новые CRL и прежние CRL тех издателей, чьих списков в новом тексте нет: так видно, кто отозван на самом деле,
	   если новый текст заменит прежние списки целиком *)
		VAR v, w: CrlSets; i, k, n: INTEGER; found: BOOLEAN;
	BEGIN
		n := LEN(new^);
		IF (old # NIL) & ~(mutNoCarry IN mutations) THEN INC(n, LEN(old^)) END;
		NEW(v, n); n := 0;
		FOR i := 0 TO LEN(new^) - 1 DO v[n] := new[i]; INC(n) END;
		IF (old # NIL) & ~(mutNoCarry IN mutations) THEN
			FOR i := 0 TO LEN(old^) - 1 DO
				found := FALSE;
				FOR k := 0 TO LEN(new^) - 1 DO
					IF SameName(old[i].issuer, old[i].iLen, new[k].issuer, new[k].iLen) THEN found := TRUE END
				END;
				IF ~found THEN v[n] := old[i]; INC(n) END
			END
		END;
		IF n < LEN(v^) THEN
			NEW(w, n); FOR i := 0 TO n - 1 DO w[i] := v[i] END; v := w
		END;
		RETURN v
	END View;

	PROCEDURE Judge (c: Config; VAR sets: CrlSets; VAR total: INTEGER): BOOLEAN;
	(* из разобранных CRL убрать подписанные отозванным центром (ADR 0134): центр отозван в списке отозванных или в CRL
	   своего издателя — из нового текста либо из прежних списков издателей, которых в тексте нет. FALSE — ничего не
	   осталось *)
		VAR view, kept: CrlSets; i, j, n: INTEGER;
	BEGIN
		view := View(c.crls, sets); n := 0;
		FOR i := 0 TO LEN(sets^) - 1 DO
			IF (sets[i].by = NIL) OR ~IsDead(c, view, sets[i].by) THEN INC(n) ELSE INC(c.crlDropped) END
		END;
		IF n = 0 THEN RETURN FALSE END;
		IF n < LEN(sets^) THEN
			NEW(kept, n); j := 0; total := 0;
			FOR i := 0 TO LEN(sets^) - 1 DO
				IF (sets[i].by = NIL) OR ~IsDead(c, view, sets[i].by) THEN kept[j] := sets[i]; INC(j); INC(total, sets[i].n) END
			END;
			sets := kept
		END;
		RETURN TRUE
	END Judge;

	PROCEDURE ParseCrl (c: Config; IN pem: ARRAY OF SHORTCHAR; OUT sets: CrlSets; OUT total: INTEGER): INTEGER;
	(* все CRL текста PEM: разобраны, выданы корнем или центром Config и в силе — по записи на CRL; иначе код ошибки *)
		VAR k: CryptoX509.Crl; res, e, n, from, i, j: INTEGER; s: Serial; one: CrlSet; zero: CrlSet;
			acc, g: CrlSets; cnt: INTEGER; by: CryptoX509.Certificate;
	BEGIN
		sets := NIL; total := 0; cnt := 0; from := 0; acc := NIL;
		LOOP
			k := CryptoX509.ReadPemCrlFrom(pem, from, res);
			IF k = NIL THEN IF cnt = 0 THEN RETURN badCrl ELSE EXIT END END;
			by := NIL;
			IF mutNoCrlCheck IN mutations THEN e := CryptoX509.Ok ELSE e := CheckIssuers(c, k, by) END;
			IF e = CryptoX509.Ok THEN
				one := zero; one.iLen := k.issuerLen; one.by := by; n := 0;
				NEW(one.issuer, k.issuerLen + 1);
				FOR j := 0 TO k.issuerLen - 1 DO one.issuer[j] := k.issuerRaw[j] END;
				FOR i := 0 TO k.count - 1 DO
					s.n := LEN(k.serials[i]^);
					IF s.n > maxSerial THEN RETURN badCrl END;
					FOR j := 0 TO s.n - 1 DO s.b[j] := k.serials[i][j] END;
					Trim(s); Append(one.s, n, s)
				END;
				one.n := n; INC(total, n);
				IF (acc = NIL) OR (cnt >= LEN(acc^)) THEN
					NEW(g, 2 * cnt + 2);
					FOR i := 0 TO cnt - 1 DO g[i] := acc[i] END;
					acc := g
				END;
				acc[cnt] := one; INC(cnt)
			ELSIF (e = CryptoX509.ErrExpired) OR (e = CryptoX509.ErrNotYetValid) THEN RETURN crlStale
			ELSIF e = CryptoX509.ErrMalformed THEN RETURN badCrl
			ELSE RETURN crlUntrusted
			END
		END;
		NEW(sets, cnt);
		FOR i := 0 TO cnt - 1 DO sets[i] := acc[i] END;
		IF ~Judge(c, sets, total) THEN sets := NIL; total := 0; RETURN crlUntrusted END;
		RETURN ok
	END ParseCrl;

	PROCEDURE DoRevokeCrl (c: Config; IN pem: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Принять CRL (PEM): его номера заменяют номера прежних CRL (список RevokeFile и Revoke не меняется). В тексте
		может быть несколько CRL подряд (по одному на издателя: корень и промежуточные центры); принимаются все или
		ни одного. Выделяет память. Пост: res = ok — принят (crlUpdates + 1, поколение сменилось: живые соединения
		сверятся при следующем обращении); badCrl, crlUntrusted, crlStale — отвергнут (crlFailed + 1), прежние CRL на
		месте. *)
		VAR sets: CrlSets; n: INTEGER;
	BEGIN
		res := ParseCrl(c, pem, sets, n);
		IF res = ok THEN c.crls := sets; c.crlListed := n; INC(c.gen); INC(c.crlUpdates); Refresh(c) ELSE INC(c.crlFailed) END
	END DoRevokeCrl;

	PROCEDURE DoRevokeCrlFile (c: Config; IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Как RevokeCrl, но CRL — файл path (PEM); путь запоминается для Rescan. Пост: как у RevokeCrl; badCrl — и когда
		файл не читается (путь запоминается и тогда: файл может появиться к Rescan). *)
		VAR b: POINTER TO ARRAY OF SHORTCHAR; fd: INTEGER; len: LONGINT; n: INTEGER;
	BEGIN
		IF LEN(path$) >= pathLen THEN res := badCrl; INC(c.crlFailed); RETURN END;
		c.crlFile := path$;
		res := badCrl; fd := Os.hook.FOpenRead(path);
		IF fd >= 0 THEN
			len := Os.hook.FLength(fd);
			IF (len > 0) & (len <= maxList) THEN
				n := SHORT(len); NEW(b, n + 1);
				n := Os.hook.FReadAt(fd, 0, S.ADR(b[0]), n);
				IF n >= 0 THEN b[n] := 0X; Os.hook.FClose(fd); DoRevokeCrl(c, b^, res); RETURN END
			END;
			Os.hook.FClose(fd)
		END;
		INC(c.crlFailed)
	END DoRevokeCrlFile;

	PROCEDURE DoRescan (c: Config; OUT res: INTEGER);
	(** Перечитать файл списка отозванных (RevokeFile) и файл CRL (RevokeCrlFile), какие заданы. Выделяет память.
		Пост: res = ok — списки заменены (поколение сменилось: живые соединения сверятся при следующем обращении);
		badList — файл списка не прочитан, список прежний; badCrl, crlUntrusted, crlStale — как у RevokeCrl, CRL
		прежний (файл списка при этом уже заменён); noFiles — ни один файл не задан. *)
		VAR l: List; n: INTEGER;
	BEGIN
		IF (c.revFile = "") & (c.crlFile = "") THEN res := noFiles; RETURN END;
		res := ok;
		IF c.revFile # "" THEN
			IF ReadList(c.revFile, l, n) THEN c.rev := l; c.listed := n; INC(c.gen); Refresh(c) ELSE res := badList END
		END;
		IF (c.crlFile # "") & (res = ok) THEN DoRevokeCrlFile(c, c.crlFile, res) END
	END DoRescan;

	PROCEDURE DoRevokeFile (c: Config; IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Список отозванных — файл path (по номеру в строке; нет файла — список пуст); запоминается для Rescan.
		Пост: res = ok — список прочитан; badList — в файле не номер (прежний список на месте). *)
	BEGIN
		IF LEN(path$) >= pathLen THEN res := badList; RETURN END;
		c.revFile := path$; DoRescan(c, res)
	END DoRevokeFile;

	(* --- канал --------------------------------------------------------------------------- *)

	PROCEDURE Fail (l: Link);
	BEGIN
		IF ~l.failed THEN l.failed := TRUE; INC(l.c.failed) END
	END Fail;

	PROCEDURE Reject (l: Link);
	(* отвергнут отзывом (сертификат второй стороны или центр её цепочки) *)
	BEGIN
		IF ~l.failed THEN INC(l.c.revoked); l.c.why := "сертификат второй стороны или её центра отозван" END;
		Fail(l)
	END Reject;

	PROCEDURE Today (c: Config; OUT d: Dates.DateTime);
	(* часы хоста; только для тестов — сдвиг clockSkewDays на всех узлах и skewDays на этом; без выделений *)
	BEGIN
		Dates.NowInto(d);
		IF clockSkewDays # 0 THEN Dates.AddDays(d, clockSkewDays) END;
		IF c.skewDays # 0 THEN Dates.AddDays(d, c.skewDays) END
	END Today;

	PROCEDURE OwnExpired (c: Config; own: CryptoX509.Certificate): BOOLEAN;
	(* собственный сертификат узла с цепочкой из его файла вышел из срока (или ещё не начался) *)
		VAR d: Dates.DateTime;
	BEGIN
		IF (own = NIL) OR (mutNoOwnExpiry IN mutations) THEN RETURN FALSE END;
		Today(c, d);
		RETURN CryptoX509.ChainDates(own, own, c.roots, d, {}) # CryptoX509.Ok
	END OwnExpired;

	PROCEDURE FailOwn (l: Link);
	(* канал рвётся или не открывается: срок собственного сертификата узла вышел; вторая сторона отказала бы так же *)
	BEGIN
		IF ~l.failed THEN
			INC(l.c.ownExpired); l.c.why := "срок собственного сертификата узла вышел"
		END;
		Fail(l)
	END FailOwn;

	PROCEDURE Trace (l: Link; cert: CryptoX509.Certificate): BOOLEAN;
	(* путь проверенной цепочки второй стороны (лист и промежуточные центры до корня Config) с номерами сертификатов и
	   проверка предела глубины; FALSE — канал отвергнут (причина учтена) *)
		VAR i, n: INTEGER;
	BEGIN
		IF ~CryptoX509.ChainPath(cert, cert, l.c.roots, l.path, n) THEN
			IF n >= LEN(l.path) THEN INC(l.c.tooDeep); l.c.why := "цепочка второй стороны слишком глубока" END;
			Fail(l); RETURN FALSE
		END;
		IF n = 0 THEN l.path[0] := cert; n := 1 END;
		IF (n - 1 > l.c.maxDepth) & ~(mutNoDepthLimit IN mutations) THEN
			INC(l.c.tooDeep); l.c.why := "цепочка второй стороны глубже предела"; Fail(l); RETURN FALSE
		END;
		FOR i := 0 TO n - 1 DO
			IF ~SerialOf(l.path[i], l.ser[i]) THEN Fail(l); RETURN FALSE END
		END;
		l.pathN := n; l.serial := l.ser[0];
		RETURN TRUE
	END Trace;

	PROCEDURE PathListed (l: Link): BOOLEAN;
	(* номер сертификата второй стороны или любого центра её цепочки в списке отозванных или в CRL своего издателя *)
		VAR i, last: INTEGER;
	BEGIN
		last := l.pathN - 1;
		IF mutNoCaRevoke IN mutations THEN last := 0 END;
		FOR i := 0 TO last DO
			IF Listed(l.c, l.ser[i], l.path[i].issuerRaw, l.path[i].issuerLen) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END PathListed;

	PROCEDURE LiveExpiry (l: Link);
	(* проверенное соединение: раз в expiryMs срок цепочки второй стороны и собственной цепочки узла сверяется с часами
	   хоста; без выделений *)
		VAR now: LONGINT; d: Dates.DateTime;
	BEGIN
		now := Os.hook.NowMs();
		IF now - l.lookAt < expiryMs THEN RETURN END;
		l.lookAt := now;
		Today(l.c, d);
		IF CryptoX509.ChainDates(l.peerCert, l.peerCert, l.c.roots, d, {}) # CryptoX509.Ok THEN
			INC(l.c.expired); l.c.why := "срок сертификата второй стороны вышел"; Fail(l)
		ELSIF OwnExpired(l.c, l.own) THEN FailOwn(l)
		END
	END LiveExpiry;

	PROCEDURE Check (l: Link);
	(* рукопожатие завершено — проверить вторую сторону один раз; у проверенного — заново, когда сменился список, и по
	   сроку цепочки раз в expiryMs *)
		VAR cert: CryptoX509.Certificate; g: INTEGER;
	BEGIN
		IF l.failed THEN RETURN END;
		IF l.verified THEN
			IF l.seen # l.c.gen THEN
				l.seen := l.c.gen;
				IF ~(mutNoLiveRevoke IN mutations) & ~(mutNoRevoke IN mutations) & PathListed(l) THEN
					Reject(l)
				END
			END;
			IF ~l.failed & ~(mutNoLiveExpiry IN mutations) THEN LiveExpiry(l) END;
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
		IF ~Trace(l, cert) THEN RETURN END;
		g := l.c.gen;	(* поколение до сверки: список, сменившийся во время сверки, будет сверен на следующем обращении *)
		IF ~(mutNoRevoke IN mutations) & PathListed(l) THEN Reject(l); RETURN END;
		IF testCheckPause # NIL THEN testCheckPause(l.c) END;
		IF mutGenLate IN mutations THEN g := l.c.gen END;
		l.peerCert := cert; l.lookAt := Os.hook.NowMs();
		l.seen := g; l.verified := TRUE; INC(l.c.ready)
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
		NEW(l); l.c := c; l.client := client; l.born := Os.hook.NowMs(); l.own := c.own;
		IF OwnExpired(c, l.own) THEN FailOwn(l) END;	(* свой срок вышел: соединение не открывается, вторая сторона всё равно откажет *)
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

	PROCEDURE DoSignal (c: Config; IN path: ARRAY OF CHAR; OUT acted: BOOLEAN);
	(** Сигнал — файл path: когда его содержимое (до 31 знака) стало другим, сделать Rotate (если Config из файлов) и
		Rescan (если задан файл списка или CRL). Смотрит файл не чаще раза в 100 мс; без перемен не выделяет память.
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
		IF c.files THEN DoRotate(c, res) END;
		IF (c.revFile # "") OR (c.crlFile # "") THEN DoRescan(c, res) END;
		acted := TRUE
	END DoSignal;

	(* --- вызовы администратора: по одному на Config (ADR 0146) ------------------------------- *)

	PROCEDURE Enter (c: Config): BOOLEAN;
	(* взять замок администратора; FALSE — замка нет (платформа без нитей) или порча mutNoAdminLock *)
	BEGIN
		IF ~c.admOk OR (mutNoAdminLock IN mutations) THEN RETURN FALSE END;
		VOs.hook.Lock(c.adm);
		RETURN TRUE
	END Enter;

	PROCEDURE Leave (c: Config; held: BOOLEAN);
	BEGIN
		IF held THEN VOs.hook.Unlock(c.adm) END
	END Leave;

	PROCEDURE AddIssuers* (c: Config; IN pem: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Как DoAddIssuers, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoAddIssuers(c, pem, res); Leave(c, held)
	END AddIssuers;

	PROCEDURE Rotate* (c: Config; OUT res: INTEGER);
	(** Как DoRotate, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoRotate(c, res); Leave(c, held)
	END Rotate;

	PROCEDURE RotatePem* (c: Config; IN root, cert, key: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Как DoRotatePem, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoRotatePem(c, root, cert, key, res); Leave(c, held)
	END RotatePem;

	PROCEDURE Revoke* (c: Config; IN serial: ARRAY OF CHAR): BOOLEAN;
	(** Как DoRevoke, под замком администратора Config. *)
		VAR held, r: BOOLEAN;
	BEGIN
		held := Enter(c); r := DoRevoke(c, serial); Leave(c, held);
		RETURN r
	END Revoke;

	PROCEDURE RevokeCrl* (c: Config; IN pem: ARRAY OF SHORTCHAR; OUT res: INTEGER);
	(** Как DoRevokeCrl, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoRevokeCrl(c, pem, res); Leave(c, held)
	END RevokeCrl;

	PROCEDURE RevokeCrlFile* (c: Config; IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Как DoRevokeCrlFile, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoRevokeCrlFile(c, path, res); Leave(c, held)
	END RevokeCrlFile;

	PROCEDURE Rescan* (c: Config; OUT res: INTEGER);
	(** Как DoRescan, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoRescan(c, res); Leave(c, held)
	END Rescan;

	PROCEDURE RevokeFile* (c: Config; IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Как DoRevokeFile, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoRevokeFile(c, path, res); Leave(c, held)
	END RevokeFile;

	PROCEDURE Signal* (c: Config; IN path: ARRAY OF CHAR; OUT acted: BOOLEAN);
	(** Как DoSignal, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoSignal(c, path, acted); Leave(c, held)
	END Signal;

	PROCEDURE SetMaxDepth* (c: Config; n: INTEGER);
	(** Как DoSetMaxDepth, под замком администратора Config. *)
		VAR held: BOOLEAN;
	BEGIN
		held := Enter(c); DoSetMaxDepth(c, n); Leave(c, held)
	END SetMaxDepth;

	PROCEDURE Negotiated* (l: ActorVSec.Link; OUT suite, group: INTEGER);
	(** Набор шифров и группа обмена ключами канала l (коды RFC); 0 — рукопожатие не завершено. *)
	BEGIN
		suite := 0; group := 0;
		WITH l: Link DO IF l.verified THEN l.s.Negotiated(suite, group) END ELSE END
	END Negotiated;

END ActorVTls.
