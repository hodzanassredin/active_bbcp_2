MODULE Actor_devVTls;
(** Провод ActorVNetTcp с каналом ActorVTls (TLS 1.3, ADR 0100) внутри одного процесса: два провода на 127.0.0.1.
	Кадр доходит до Deliver по гибриду X25519MLKEM768 и в режиме CNSA (SecP384r1MLKEM1024, AES-256-GCM); рабочий
	обмен не выделяет; отвергаются чужой корень, чужой ключ к сертификату узла, сервер с сертификатом другого
	узла и узел, назвавшийся в рукопожатии провода не тем именем, что в сертификате.

	Смена сертификата и ключа без перезапуска (ADR 0103): новое соединение идёт с новым сертификатом, открытое
	доживает со старым; неудачная смена оставляет прежний. Отзыв: номер из списка отвергается при рукопожатии и
	рвёт живое соединение; список — файл, перечитывается по сигналу (Signal). Срок сертификата (ADR 0104):
	истёкший и ещё не начавшийся сертификат любой из сторон обрывает рукопожатие, Rotate не принимает сертификат вне
	срока. CRL: разбор, проверка издателя, подписи и срока, отзыв по CRL при рукопожатии и на живом соединении,
	отказ от поддельного, чужого и просроченного CRL. Срок на живом соединении, CRL промежуточного центра (подписи
	ECDSA P-256, RSA и ECDSA P-384 в режиме CNSA) и несколько CRL в одном тексте (ADR 0111). Отзыв самого промежуточного центра, цепочки корень, центр, центр, лист (подпись, срок, pathLen
	звена, предел глубины), срок собственного сертификата при открытии и на живом соединении (ADR 0118). Порчи — переменные среды VTLS_MUT (ActorVTls.mutations) и
	VNETTCP_MUT (ActorVNetTcp.mutations). *)

	IMPORT SYSTEM, Kernel, Os, Strings, Dates := CryptoAosDates, ActorVNet, ActorVNetTcp, ActorVTls, VOs := ActorVOs, CryptoX509, CryptoSLHDSA,
		D := Actor_devVTlsData, SD := Crypto_devX509SlhData, SH := Crypto_devSlhCerts, UnitAssert;

	CONST
		hybrid = 4588; p384kem = 4589; mlkem1024 = 514;	(* группы TLS *)
		aes256 = 4866;	(* TLS_AES_256_GCM_SHA384 *)

	VAR wa, wb: ActorVNetTcp.Wire;
		adm: ActorVTls.Config; admT: VOs.Thread; admDone, admStarted: INTEGER;	(* TestProcAdminTwoThreads *)
		genCfg: ActorVTls.Config; genHex: ARRAY 64 OF CHAR; genHits: INTEGER;	(* TestProcGenDuringCheck *)

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
	(* Через Os.hook, а не LinLibc.getenv: тест собирается и под Windows (tests-win.txt). *)
		VAR n: LONGINT;
	BEGIN
		n := Os.hook.EnvInt(name);
		IF (n < 0) OR (n >= 32) THEN RETURN {} END;
		RETURN {SHORT(n)}
	END EnvMut;

	PROCEDURE Setup*;
	BEGIN
		ActorVTls.mutations := EnvMut("VTLS_MUT"); ActorVNetTcp.mutations := EnvMut("VNETTCP_MUT")
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF wa # NIL THEN ActorVNetTcp.Shutdown(wa); wa := NIL END;
		IF wb # NIL THEN ActorVNetTcp.Shutdown(wb); wb := NIL END;
		ActorVNet.Leave;
		ActorVTls.mutations := {}; ActorVNetTcp.mutations := {}; ActorVTls.clockSkewDays := 0; ActorVTls.testPause := NIL;
		ActorVTls.testCheckPause := NIL; genCfg := NIL
	END Teardown;

	PROCEDURE Adr (x: INTEGER; OUT adr: ARRAY OF CHAR);
		VAR i, j: INTEGER; t: ARRAY 12 OF CHAR;
	BEGIN
		adr := "127.0.0.1:"; j := 10;
		i := 0; REPEAT t[i] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(i) UNTIL x = 0;
		WHILE i > 0 DO DEC(i); adr[j] := t[i]; INC(j) END; adr[j] := 0X
	END Adr;

	PROCEDURE Open (OUT w: ActorVNetTcp.Wire; OUT adr: ARRAY OF CHAR);
		VAR port, res: INTEGER;
	BEGIN
		port := 38600; res := 3; w := NIL;
		WHILE (res = 3) & (port < 38700) DO
			Adr(port, adr);
			ActorVNetTcp.New(adr, w, res);
			IF res = 3 THEN INC(port) END
		END;
		UnitAssert.EqualInt(0, res, "провод слушает")
	END Open;

	PROCEDURE Cfg (IN root, cert, key: ARRAY OF SHORTCHAR; cnsa: BOOLEAN): ActorVTls.Config;
		VAR c: ActorVTls.Config; res: INTEGER;
	BEGIN
		ActorVTls.LoadPem(root, cert, key, cnsa, c, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "корень, сертификат и ключ загружены");
		RETURN c
	END Cfg;

	PROCEDURE PollBoth (rounds: INTEGER);
		VAR i, r: INTEGER;
	BEGIN
		FOR i := 1 TO rounds DO r := ActorVNetTcp.Poll(wa, 5); r := ActorVNetTcp.Poll(wb, 5) END
	END PollBoth;

	PROCEDURE Pair (ca, cb: ActorVTls.Config; IN bName: ARRAY OF CHAR);
	(* провод a (узел "a", канал ca) знает узел bName по адресу провода b (канал cb) *)
		VAR aa, ab: ARRAY 32 OF CHAR;
	BEGIN
		Open(wa, aa); Open(wb, ab);
		ActorVNetTcp.Secure(wa, ca); ActorVNetTcp.Secure(wb, cb);
		ActorVNet.Join("a", wa);
		ActorVNetTcp.Peer(wa, bName, ab)
	END Pair;

	PROCEDURE Deliver (IN to: ARRAY OF CHAR; n: INTEGER): INTEGER;
	(* n коротких кадров (Deliver учтёт их потерянными); пост: сколько дошло *)
		VAR f: ARRAY 16 OF BYTE; i: INTEGER; before: LONGINT;
	BEGIN
		FOR i := 0 TO 15 DO f[i] := 0 END;
		before := ActorVNet.dropped;
		FOR i := 1 TO n DO UnitAssert.True(wa.Send(to, f, 8), "кадр принят в буфер") END;
		PollBoth(60);
		RETURN SHORT(ActorVNet.dropped - before)
	END Deliver;

	PROCEDURE Good (cnsa: BOOLEAN; group: INTEGER; IN what: ARRAY OF CHAR);
		VAR ca, cb: ActorVTls.Config; suite, g: INTEGER;
	BEGIN
		IF cnsa THEN ca := Cfg(D.Root384, D.ACert384, D.AKey384, TRUE); cb := Cfg(D.Root384, D.BCert384, D.BKey384, TRUE)
		ELSE ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE)
		END;
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(3, Deliver("b", 3), what + ": кадры дошли до Deliver");
		UnitAssert.EqualInt(1, SHORT(wb.accepted), what + ": соединение принято");
		UnitAssert.EqualInt(0, SHORT(wb.refused + wb.forged), what + ": не отвергнуто");
		UnitAssert.EqualInt(1, SHORT(ca.ready), what + ": клиент проверил сервер");
		UnitAssert.EqualInt(1, SHORT(cb.ready), what + ": сервер проверил клиента");
		UnitAssert.EqualInt(0, ActorVNetTcp.Pending(wa), what + ": исходящее ушло");
		ActorVTls.Negotiated(ActorVNetTcp.PeerLink(wa, "b"), suite, g);
		UnitAssert.EqualInt(group, g, what + ": группа обмена ключами");
		IF cnsa THEN UnitAssert.EqualInt(aes256, suite, what + ": набор AES-256-GCM") END
	END Good;

	PROCEDURE TestProcHybrid*;
	BEGIN
		Good(FALSE, hybrid, "гибрид X25519MLKEM768")
	END TestProcHybrid;

	PROCEDURE TestProcCnsa*;
	BEGIN
		Good(TRUE, p384kem, "CNSA")
	END TestProcCnsa;

	PROCEDURE TestProcNoAllocations*;
	(* после рукопожатия кадры туда и сюда не выделяют памяти *)
		VAR ca, cb: ActorVTls.Config; a0, a1: LONGINT; f: ARRAY 4096 OF BYTE; i, r: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "разогрев");
		FOR i := 0 TO LEN(f) - 1 DO f[i] := 0 END;
		FOR i := 1 TO 20 DO UnitAssert.True(wa.Send("b", f, LEN(f)), "кадр в буфер"); r := ActorVNetTcp.Poll(wa, 0); r := ActorVNetTcp.Poll(wb, 1) END;
		PollBoth(10);
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 200 DO
			UnitAssert.True(wa.Send("b", f, 8 + i MOD 4000), "кадр в буфер");
			r := ActorVNetTcp.Poll(wa, 0); r := ActorVNetTcp.Poll(wb, 1)
		END;
		PollBoth(10);
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, ActorVNetTcp.Pending(wa), "всё ушло");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "200 кадров по TLS без выделений")
	END TestProcNoAllocations;

	PROCEDURE Refused (ca, cb: ActorVTls.Config; IN bName, what: ARRAY OF CHAR);
	BEGIN
		Pair(ca, cb, bName);
		UnitAssert.EqualInt(0, Deliver(bName, 2), what + ": кадр не доставлен");
		UnitAssert.True(ca.failed + cb.failed + wb.forged > 0, what + ": канал отвергнут")
	END Refused;

	PROCEDURE SlhNode (IN name: ARRAY OF SHORTCHAR; seed: INTEGER; root: SH.Bytes; rootSk: SH.Bytes;
			VAR certPem, keyPem: POINTER TO ARRAY OF SHORTCHAR);
	(* узел кластера с ключом SLH-DSA-SHA2-128s: сертификат (SAN — name) подписан ключом корня; ключ — PKCS#8 *)
		VAR a, b, c: ARRAY 16 OF SHORTCHAR; pk, sk, der, cert: SH.Bytes; i: INTEGER; wr: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO 15 DO a[i] := SHORT(CHR(i + seed)); b[i] := SHORT(CHR(i * 3 + seed)); c[i] := SHORT(CHR(i * 5 + seed)) END;
		NEW(pk, 32); NEW(sk, 64);
		UnitAssert.True(CryptoSLHDSA.KeyGenDet(0, a, b, c, pk^, sk^), "ключ узла создан");
		cert := SH.Cert(name, "Cluster Root", name, 10 + seed, FALSE, SH.SpkiSlh(0, pk), 0, rootSk);
		CryptoX509.DerToPem(cert^, LEN(cert^), "CERTIFICATE", certPem);
		UnitAssert.True(CryptoX509.WriteDerSlhDsaPrivateKey(0, sk^, wr), "запись ключа узла");
		NEW(der, LEN(wr^)); FOR i := 0 TO LEN(wr^) - 1 DO der[i] := wr[i] END;
		CryptoX509.DerToPem(der^, LEN(der^), "PRIVATE KEY", keyPem)
	END SlhNode;

	PROCEDURE TestProcSlhDsa*;
	(* узлы с сертификатами и ключами SLH-DSA-SHA2-128s под корнем на ключе RFC 9909: взаимная проверка по TLS 1.3,
	   CertificateVerify подписан SLH-DSA с обеих сторон (ADR 0109); подпись в ПО занимает секунды, срок рукопожатия поднят *)
		VAR der, spki, rootPk, rootSk, rootCert: SH.Bytes; set, res, i: INTEGER; sk: CryptoX509.SlhDsaKey;
			aCert, aKey, bCert, bKey, rootPem: POINTER TO ARRAY OF SHORTCHAR; ca, cb: ActorVTls.Config; suite, g: INTEGER;
	BEGIN
		der := SH.Hex(SD.RfcKey); spki := SH.Hex(SD.RfcSpki);
		UnitAssert.True(CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^), set, sk, res), "ключ корня");
		NEW(rootSk, LEN(sk^)); FOR i := 0 TO LEN(sk^) - 1 DO rootSk[i] := sk[i] END;
		NEW(rootPk, 32); FOR i := 0 TO 31 DO rootPk[i] := spki[18 + i] END;
		rootCert := SH.Cert("Cluster Root", "Cluster Root", "root", 1, TRUE, SH.SpkiSlh(0, rootPk), 0, rootSk);
		CryptoX509.DerToPem(rootCert^, LEN(rootCert^), "CERTIFICATE", rootPem);
		SlhNode("a", 1, rootPk, rootSk, aCert, aKey); SlhNode("b", 2, rootPk, rootSk, bCert, bKey);
		ca := Cfg(rootPem^, aCert^, aKey^, FALSE); cb := Cfg(rootPem^, bCert^, bKey^, FALSE);
		ca.handshakeMs := 180000; cb.handshakeMs := 180000;
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(3, Deliver("b", 3), "SLH-DSA: кадры дошли до Deliver");
		UnitAssert.EqualInt(1, SHORT(wb.accepted), "SLH-DSA: соединение принято");
		UnitAssert.EqualInt(0, SHORT(wb.refused + wb.forged), "SLH-DSA: не отвергнуто");
		UnitAssert.EqualInt(1, SHORT(ca.ready), "SLH-DSA: клиент проверил сервер");
		UnitAssert.EqualInt(1, SHORT(cb.ready), "SLH-DSA: сервер проверил клиента");
		ActorVTls.Negotiated(ActorVNetTcp.PeerLink(wa, "b"), suite, g);
		UnitAssert.EqualInt(hybrid, g, "SLH-DSA: гибрид X25519MLKEM768")
	END TestProcSlhDsa;

	PROCEDURE TestProcForeignRoot*;
	(* клиент с сертификатом чужого корня: сервер его не принимает *)
	BEGIN
		Refused(Cfg(D.Root, D.ForeignACert, D.ForeignAKey, FALSE), Cfg(D.Root, D.BCert, D.BKey, FALSE), "b", "чужой корень");
		UnitAssert.EqualInt(0, SHORT(wb.accepted - wb.refused), "сервер отверг соединение")
	END TestProcForeignRoot;

	PROCEDURE TestProcStolenKey*;
	(* сертификат узла a с чужим ключом: подпись рукопожатия не сходится *)
	BEGIN
		Refused(Cfg(D.Root, D.ACert, D.StolenAKey, FALSE), Cfg(D.Root, D.BCert, D.BKey, FALSE), "b", "чужой ключ клиента")
	END TestProcStolenKey;

	PROCEDURE TestProcStolenServerKey*;
		VAR ca: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Refused(ca, Cfg(D.Root, D.BCert, D.StolenAKey, FALSE), "b", "чужой ключ сервера");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "клиент не принял сервер")
	END TestProcStolenServerKey;

	PROCEDURE TestProcWrongServer*;
	(* по адресу узла c отвечает узел b со своим верным сертификатом: клиент ждал имени c *)
		VAR ca: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Refused(ca, Cfg(D.Root, D.BCert, D.BKey, FALSE), "c", "подмена сервера");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "клиент не принял чужое имя")
	END TestProcWrongServer;

	PROCEDURE TestProcForgedName*;
	(* узел с верным сертификатом b называет себя в рукопожатии провода именем a *)
		VAR cb: ActorVTls.Config;
	BEGIN
		cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Refused(Cfg(D.Root, D.BCert, D.BKey, FALSE), cb, "b", "чужое имя");
		UnitAssert.EqualInt(1, SHORT(wb.forged), "сервер заметил подмену имени")
	END TestProcForgedName;

	PROCEDURE TestProcMixedRefused*;
	(* узел без TLS к узлу с TLS: соединение не складывается, кадров нет *)
		VAR aa, ab: ARRAY 32 OF CHAR;
	BEGIN
		Open(wa, aa); Open(wb, ab);
		ActorVNetTcp.Secure(wb, Cfg(D.Root, D.BCert, D.BKey, FALSE));
		ActorVNet.Join("a", wa); ActorVNetTcp.Peer(wa, "b", ab);
		UnitAssert.EqualInt(0, Deliver("b", 2), "открытый текст к TLS не доходит")
	END TestProcMixedRefused;

	PROCEDURE TestProcCnsaRefusesP256*;
	(* узел в режиме CNSA не принимает собеседника с ключом P-256 *)
	BEGIN
		Refused(Cfg(D.Root, D.ACert, D.AKey, FALSE), Cfg(D.Root, D.BCert, D.BKey, TRUE), "b", "CNSA и P-256")
	END TestProcCnsaRefusesP256;

	PROCEDURE Reopen (ca, cb: ActorVTls.Config; IN bName: ARRAY OF CHAR);
	(* закрыть оба провода и открыть заново: следующее соединение будет новым (порчи среды не трогаем) *)
	BEGIN
		ActorVNetTcp.Shutdown(wa); wa := NIL; ActorVNetTcp.Shutdown(wb); wb := NIL; ActorVNet.Leave;
		Pair(ca, cb, bName)
	END Reopen;

	PROCEDURE ServerSerial (OUT hex: ARRAY OF CHAR);
	(* номер сертификата, который узел b показал клиенту a *)
	BEGIN
		ActorVTls.PeerSerial(ActorVNetTcp.PeerLink(wa, "b"), hex);
		UnitAssert.True(hex # "", "клиент видит сертификат сервера")
	END ServerSerial;

	PROCEDURE TestProcRotate*;
	(* смена сертификата и ключа узла b: открытое соединение доживает, новое идёт с новым сертификатом *)
		VAR ca, cb: ActorVTls.Config; hex0, hex1: ARRAY 64 OF CHAR; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "смена: кадры дошли");
		ServerSerial(hex0);
		ActorVTls.RotatePem(cb, D.Root, D.BNextCert, D.BNextKey, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "смена: новый сертификат и ключ приняты");
		UnitAssert.EqualInt(1, SHORT(cb.rotations), "смена: одна удачная смена");
		UnitAssert.EqualInt(2, Deliver("b", 2), "смена: открытое соединение доживает");
		ServerSerial(hex1);
		UnitAssert.True(hex1 = hex0, "смена: открытое соединение осталось прежним");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "смена: новое соединение работает");
		ServerSerial(hex1);
		UnitAssert.True(hex1 # hex0, "смена: новое соединение идёт с новым сертификатом");
		UnitAssert.EqualInt(0, SHORT(ca.failed + cb.failed), "смена: каналы не отвергнуты")
	END TestProcRotate;

	PROCEDURE TestProcRotateBadKey*;
	(* смена с чужим ключом: смены нет, прежний сертификат и ключ на месте *)
		VAR ca, cb: ActorVTls.Config; hex0, hex1: ARRAY 64 OF CHAR; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "плохая смена: кадры дошли");
		ServerSerial(hex0);
		ActorVTls.RotatePem(cb, D.Root, D.BNextCert, D.StolenAKey, res);
		UnitAssert.EqualInt(ActorVTls.badKey, res, "плохая смена: чужой ключ не принят");
		UnitAssert.EqualInt(0, SHORT(cb.rotations), "плохая смена: смены нет");
		UnitAssert.EqualInt(1, SHORT(cb.rotateFailed), "плохая смена: отказ учтён");
		ActorVTls.Rotate(cb, res);
		UnitAssert.EqualInt(ActorVTls.noFiles, res, "плохая смена: конфигурация не из файлов — Rotate недоступен");
		UnitAssert.EqualInt(2, SHORT(cb.rotateFailed), "плохая смена: второй отказ учтён");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "плохая смена: новое соединение работает");
		ServerSerial(hex1);
		UnitAssert.True(hex1 = hex0, "плохая смена: сертификат остался прежним")
	END TestProcRotateBadKey;

	PROCEDURE TestProcRevokeHandshake*;
	(* сертификат сервера в списке отозванных: рукопожатие отвергнуто *)
		VAR ca, cb: ActorVTls.Config; hex: ARRAY 64 OF CHAR;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "отзыв: до отзыва кадры доходят");
		ServerSerial(hex);
		Reopen(ca, cb, "b");
		UnitAssert.True(ActorVTls.Revoke(ca, hex), "отзыв: номер принят в список");
		UnitAssert.EqualInt(1, ca.listed, "отзыв: один номер в списке");
		UnitAssert.EqualInt(0, Deliver("b", 2), "отзыв: отозванный сервер не принят");
		UnitAssert.EqualInt(1, SHORT(ca.ready), "отзыв: рукопожатие не прошло (проверенных каналов не прибавилось)");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "отзыв: отказ учтён");
		UnitAssert.True(ca.failed > 0, "отзыв: канал отвергнут")
	END TestProcRevokeHandshake;

	PROCEDURE TestProcRevokeClient*;
	(* сертификат клиента в списке отозванных у сервера: рукопожатие отвергнуто *)
		VAR ca, cb: ActorVTls.Config; hex: ARRAY 64 OF CHAR;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		UnitAssert.True(ActorVTls.SerialOfPem(D.ACert, hex), "отзыв клиента: номер сертификата a");
		UnitAssert.True(ActorVTls.Revoke(cb, "serial=" + hex), "отзыв клиента: строка serial= принята");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "отзыв клиента: отозванный клиент не принят");
		UnitAssert.EqualInt(0, SHORT(cb.ready), "отзыв клиента: сервер не проверил клиента");
		UnitAssert.EqualInt(1, SHORT(cb.revoked), "отзыв клиента: отказ учтён")
	END TestProcRevokeClient;

	PROCEDURE TestProcRevokeLive*;
	(* номер в списке отозванных появился после рукопожатия: живое соединение рвётся *)
		VAR ca, cb: ActorVTls.Config; hex: ARRAY 64 OF CHAR;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "живой отзыв: кадры дошли");
		ServerSerial(hex);
		UnitAssert.True(ActorVTls.Revoke(ca, hex), "живой отзыв: номер принят в список");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "живой отзыв: живое соединение отозвано");
		UnitAssert.EqualInt(1, SHORT(wa.lost), "живой отзыв: соединение закрыто");
		UnitAssert.EqualInt(0, Deliver("b", 2), "живой отзыв: и новое рукопожатие отвергнуто");
		UnitAssert.EqualInt(2, SHORT(ca.revoked), "живой отзыв: отказ при рукопожатии учтён")
	END TestProcRevokeLive;

	(* --- файлы: смена из файлов, список отозванных, сигнал -------------------------------- *)

	PROCEDURE Write (IN path: ARRAY OF CHAR; IN text: ARRAY OF SHORTCHAR);
		VAR fd: INTEGER; ok: BOOLEAN;
	BEGIN
		fd := Os.hook.FOpen(path, TRUE);
		UnitAssert.True(fd >= 0, "файл открыт: " + path);
		ok := (LEN(text$) = 0) OR Os.hook.FWriteAt(fd, 0, SYSTEM.ADR(text[0]), LEN(text$));
		Os.hook.FClose(fd);
		UnitAssert.True(ok, "файл записан: " + path)
	END Write;

	PROCEDURE WriteText (IN path: ARRAY OF CHAR; IN text: ARRAY OF CHAR);
		VAR b: ARRAY 256 OF SHORTCHAR; i, n: INTEGER;
	BEGIN
		n := LEN(text$); IF n >= LEN(b) THEN n := LEN(b) - 1 END;
		FOR i := 0 TO n - 1 DO b[i] := SHORT(text[i]) END;
		b[n] := 0X;
		Write(path, b)
	END WriteText;

	PROCEDURE Tmp (IN name: ARRAY OF CHAR; OUT d: ARRAY OF CHAR);
		VAR t: ARRAY 256 OF CHAR; n: ARRAY 24 OF CHAR;
	BEGIN
		Os.hook.TempDir(t); Strings.IntToString(Os.hook.NowMs(), n);
		d := t + "/vtls-" + name + "-" + n;
		Os.hook.MakeDir(d)
	END Tmp;

	PROCEDURE Certs (IN d: ARRAY OF CHAR);
	(* каталог с корнем и узлом b: старый сертификат и ключ, затем новый *)
	BEGIN
		Write(d + "/ca.pem", D.Root); Write(d + "/b.pem", D.BCert); Write(d + "/b.key", D.BKey)
	END Certs;

	PROCEDURE TestProcRotateFiles*;
	(* смена из файлов: Rotate перечитывает сертификат и ключ узла, новое соединение идёт с новым *)
		VAR ca, cb: ActorVTls.Config; d: ARRAY 512 OF CHAR; hex0, hex1: ARRAY 64 OF CHAR; res: INTEGER;
	BEGIN
		Tmp("rot", d); Certs(d);
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		ActorVTls.Load(d + "/ca.pem", d + "/b.pem", d + "/b.key", FALSE, cb, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "файлы: конфигурация загружена");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "файлы: кадры дошли");
		ServerSerial(hex0);
		Write(d + "/b.pem", D.BNextCert); Write(d + "/b.key", D.BNextKey);
		ActorVTls.Rotate(cb, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "файлы: смена принята");
		UnitAssert.EqualInt(2, Deliver("b", 2), "файлы: открытое соединение доживает");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "файлы: новое соединение работает");
		ServerSerial(hex1);
		UnitAssert.True(hex1 # hex0, "файлы: новое соединение идёт с новым сертификатом")
	END TestProcRotateFiles;

	PROCEDURE TestProcRevokeFile*;
	(* список отозванных — файл; сигнал перечитывает его и рвёт живое соединение; без файла список пуст *)
		VAR ca, cb: ActorVTls.Config; d: ARRAY 512 OF CHAR; hex: ARRAY 64 OF CHAR; res: INTEGER; acted: BOOLEAN;
			lf: ARRAY 2 OF CHAR;
	BEGIN
		Tmp("rev", d); Certs(d);
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeFile(ca, d + "/revoked.txt", res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "список: файла нет — список пуст");
		UnitAssert.EqualInt(0, ca.listed, "список: пуст");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "список: кадры дошли");
		ServerSerial(hex);
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(~acted, "сигнал: файла нет — ничего не сделано");
		Write(d + "/signal", "1"); Os.hook.SleepUs(200000);
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(acted, "сигнал: первое содержимое — список перечитан");
		UnitAssert.EqualInt(0, ca.listed, "список: файла ещё нет — список пуст");
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(~acted, "сигнал: то же содержимое — ничего не сделано");
		lf[0] := 0AX; lf[1] := 0X;
		WriteText(d + "/revoked.txt", "# отозванные" + lf + hex + lf);
		Write(d + "/signal", "2"); Os.hook.SleepUs(200000);
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(acted, "сигнал: содержимое изменилось — список перечитан");
		UnitAssert.EqualInt(1, ca.listed, "список: один номер");
		Write(d + "/signal", "3");
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(~acted, "сигнал: чаще 100 мс не смотрим");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "список: живое соединение отозвано");
		WriteText(d + "/revoked.txt", "не номер" + lf);
		ActorVTls.Rescan(ca, res);
		UnitAssert.EqualInt(ActorVTls.badList, res, "список: строка не номер — список прежний");
		UnitAssert.EqualInt(1, ca.listed, "список: остался прежним");
		Os.hook.FRemove(d + "/revoked.txt");
		ActorVTls.Rescan(ca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "список: файла нет — список пуст");
		UnitAssert.EqualInt(0, ca.listed, "список: пуст");
		UnitAssert.EqualInt(2, Deliver("b", 2), "список: после отмены отзыва кадры доходят")
	END TestProcRevokeFile;

	(* --- срок сертификата (ADR 0104) ----------------------------------------------------- *)

	PROCEDURE TestProcExpiredServer*;
	(* сертификат сервера b с истёкшим сроком: клиент обрывает рукопожатие *)
		VAR ca: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Refused(ca, Cfg(D.Root, D.BExpiredCert, D.BExpiredKey, FALSE), "b", "срок сервера истёк");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "срок сервера истёк: клиент не принял сервер")
	END TestProcExpiredServer;

	PROCEDURE TestProcExpiredClient*;
	(* сертификат клиента a с истёкшим сроком: сервер обрывает рукопожатие *)
		VAR cb: ActorVTls.Config;
	BEGIN
		cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Refused(Cfg(D.Root, D.AExpiredCert, D.AExpiredKey, FALSE), cb, "b", "срок клиента истёк");
		UnitAssert.EqualInt(0, SHORT(cb.ready), "срок клиента истёк: сервер не принял клиента")
	END TestProcExpiredClient;

	PROCEDURE TestProcNotYetValidServer*;
	(* сертификат сервера, срок которого ещё не начался (notBefore в 2099): клиент отвергает *)
		VAR ca: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Refused(ca, Cfg(D.Root, D.BFutureCert, D.BFutureKey, FALSE), "b", "сервер из будущего");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "сервер из будущего: клиент не принял сервер")
	END TestProcNotYetValidServer;

	PROCEDURE TestProcNotYetValidClient*;
	(* сертификат клиента из будущего: сервер отвергает *)
		VAR cb: ActorVTls.Config;
	BEGIN
		cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Refused(Cfg(D.Root, D.AFutureCert, D.AFutureKey, FALSE), cb, "b", "клиент из будущего");
		UnitAssert.EqualInt(0, SHORT(cb.ready), "клиент из будущего: сервер не принял клиента")
	END TestProcNotYetValidClient;

	PROCEDURE SkewTo (y, m: INTEGER): INTEGER;
	(* сдвиг часов узла в днях, чтобы его часы показывали примерно 1-е число месяца m года y (ошибка — дни; окна
	   сертификатов в тестах — год и больше) *)
		VAR d: Dates.DateTime;
	BEGIN
		Dates.NowInto(d);
		RETURN (y - d.year) * 365 + (y - d.year) DIV 4 + (m - d.month) * 30 + 1 - d.day
	END SkewTo;

	PROCEDURE PeerDated (ca, cb: ActorVTls.Config; x: ActorVTls.Config; skew: INTEGER; IN what: ARRAY OF CHAR);
	(* сертификат узла x вне срока, но часы x сдвинуты внутрь срока: своя проверка срока (ADR 0118) x не останавливает, и
	   отказ даёт только проверка срока второй стороны в рукопожатии CryptoTLS (её снимает порча mutNoExpiry, ADR 0176) *)
		VAR v: ActorVTls.Config;
	BEGIN
		IF x = ca THEN v := cb ELSE v := ca END;
		x.skewDays := skew;
		Refused(ca, cb, "b", what);
		UnitAssert.EqualInt(0, SHORT(x.ownExpired), what + ": свой срок узла в порядке по его часам");
		UnitAssert.EqualInt(0, SHORT(v.ready), what + ": вторая сторона отвергла сертификат при рукопожатии")
	END PeerDated;

	PROCEDURE TestProcPeerExpiredServer*;
	(* истёкший сертификат сервера b при часах b внутри срока: клиент a отвергает его в рукопожатии *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BExpiredCert, D.BExpiredKey, FALSE);
		PeerDated(ca, cb, cb, SkewTo(2020, 7), "срок сервера истёк, часы b в 2020")
	END TestProcPeerExpiredServer;

	PROCEDURE TestProcPeerExpiredClient*;
	(* истёкший сертификат клиента a при часах a внутри срока: сервер b отвергает его в рукопожатии *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.AExpiredCert, D.AExpiredKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		PeerDated(ca, cb, ca, SkewTo(2020, 7), "срок клиента истёк, часы a в 2020")
	END TestProcPeerExpiredClient;

	PROCEDURE TestProcPeerFutureServer*;
	(* сертификат сервера b из будущего при часах b в 2099: клиент a отвергает его в рукопожатии *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BFutureCert, D.BFutureKey, FALSE);
		PeerDated(ca, cb, cb, SkewTo(2099, 7), "сервер из будущего, часы b в 2099")
	END TestProcPeerFutureServer;

	PROCEDURE TestProcPeerFutureClient*;
	(* сертификат клиента a из будущего при часах a в 2099: сервер b отвергает его в рукопожатии *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.AFutureCert, D.AFutureKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		PeerDated(ca, cb, ca, SkewTo(2099, 7), "клиент из будущего, часы a в 2099")
	END TestProcPeerFutureClient;

	PROCEDURE TestProcRotateExpired*;
	(* смена на сертификат с истёкшим сроком не принимается: прежний контекст остаётся, узел работает *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RotatePem(cb, D.Root, D.BExpiredCert, D.BExpiredKey, res);
		UnitAssert.EqualInt(ActorVTls.badCertificate, res, "смена на истёкший: не принята");
		ActorVTls.RotatePem(cb, D.Root, D.BFutureCert, D.BFutureKey, res);
		UnitAssert.EqualInt(ActorVTls.badCertificate, res, "смена на будущий: не принята");
		UnitAssert.EqualInt(2, SHORT(cb.rotateFailed), "смена вне срока: два отказа учтены");
		UnitAssert.EqualInt(0, SHORT(cb.rotations), "смена вне срока: смен нет");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "смена вне срока: прежний сертификат работает")
	END TestProcRotateExpired;

	(* --- CRL (ADR 0104) --------------------------------------------------------------------- *)

	PROCEDURE TestCrlParse*;
	(* разбор CRL и его проверка на уровне CryptoX509 *)
		VAR k, e: CryptoX509.Crl; root, foreign: CryptoX509.Certificate; res: INTEGER; full: ARRAY 4096 OF SHORTCHAR;
	BEGIN
		root := CryptoX509.ReadPemChain(D.Root, res); foreign := CryptoX509.ReadPemChain(D.ForeignRoot, res);
		UnitAssert.True(root.crlSign & root.isCA, "корень: CA и cRLSign");
		k := CryptoX509.ReadPemCrl(D.CrlB, res);
		UnitAssert.True(k # NIL, "CRL разобран");
		UnitAssert.EqualInt(2, k.version, "CRL: версия 2");
		UnitAssert.EqualInt(1, k.count, "CRL: одна запись");
		UnitAssert.True(k.hasNext, "CRL: есть nextUpdate");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.CheckCrl(k, root, {}), "CRL: корень кластера принимает");
		UnitAssert.EqualInt(CryptoX509.ErrUntrusted, CryptoX509.CheckCrl(k, foreign, {}), "CRL: чужой корень — другой издатель");
		e := CryptoX509.ReadPemCrl(D.CrlEmpty, res);
		UnitAssert.True(e # NIL, "CRL: пустой список разобран");
		UnitAssert.EqualInt(0, e.count, "CRL: пустой список");
		e := CryptoX509.ReadPemCrl(D.CrlExpired, res);
		UnitAssert.EqualInt(CryptoX509.ErrExpired, CryptoX509.CheckCrl(e, root, {}), "CRL: nextUpdate вышел");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.CheckCrl(e, root, {CryptoX509.AllowOutdated}), "CRL: AllowOutdated снимает срок");
		e := CryptoX509.ReadPemCrl(D.CrlForged, res);
		UnitAssert.EqualInt(CryptoX509.ErrBadSignature, CryptoX509.CheckCrl(e, root, {}), "CRL: подпись другого ключа");
		UnitAssert.True(CryptoX509.ReadPemCrl(D.Root, res) = NIL, "CRL: сертификат — не CRL");
		UnitAssert.True(CryptoX509.ReadPemCrl("", res) = NIL, "CRL: пустой текст");
		full := D.CrlB; full[150] := 0X;
		UnitAssert.True(CryptoX509.ReadPemCrl(full, res) = NIL, "CRL: обрезанный текст не разбирается");
		UnitAssert.EqualInt(CryptoX509.ErrMalformed, res, "CRL: обрезанный — ErrMalformed")
	END TestCrlParse;

	PROCEDURE TestProcCrlHandshake*;
	(* CRL корня отзывает сертификат сервера b: рукопожатие отвергнуто; CRL — отдельная часть списка *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER; hex: ARRAY 64 OF CHAR;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CRL: принят");
		UnitAssert.EqualInt(1, ca.crlListed, "CRL: один номер");
		UnitAssert.EqualInt(0, ca.listed, "CRL: список RevokeFile не тронут");
		UnitAssert.EqualInt(1, SHORT(ca.crlUpdates), "CRL: обновление учтено");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "CRL: отозванный сервер не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "CRL: отказ учтён как отзыв");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "CRL: проверенных каналов нет");
		UnitAssert.True(ActorVTls.SerialOfPem(D.BCert, hex), "CRL: номер сертификата b");
		ActorVTls.RevokeCrl(ca, D.CrlEmpty, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CRL: пустой список принят");
		UnitAssert.EqualInt(0, ca.crlListed, "CRL: новый CRL заменил прежний");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "CRL: после замены на пустой сервер принят")
	END TestProcCrlHandshake;

	PROCEDURE TestProcCrlLive*;
	(* CRL пришёл после рукопожатия: живое соединение отозванного рвётся *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "живой CRL: кадры дошли");
		ActorVTls.RevokeCrl(ca, D.CrlB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "живой CRL: принят");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "живой CRL: живое соединение отозвано");
		UnitAssert.EqualInt(1, SHORT(wa.lost), "живой CRL: соединение закрыто");
		UnitAssert.EqualInt(0, Deliver("b", 2), "живой CRL: и новое рукопожатие отвергнуто")
	END TestProcCrlLive;

	PROCEDURE TestProcCrlClient*;
	(* CRL у сервера отзывает сертификат клиента a *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeCrl(cb, D.CrlA, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CRL клиента: принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "CRL клиента: отозванный клиент не принят");
		UnitAssert.EqualInt(1, SHORT(cb.revoked), "CRL клиента: отказ учтён")
	END TestProcCrlClient;

	PROCEDURE TestProcCrlRejected*;
	(* поддельный, чужой, просроченный и мусорный CRL не принимаются: список остаётся прежним, узел работает *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlForged, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "CRL: подпись другого ключа");
		ActorVTls.RevokeCrl(ca, D.CrlForeign, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "CRL: чужой издатель");
		ActorVTls.RevokeCrl(ca, D.CrlExpired, res);
		UnitAssert.EqualInt(ActorVTls.crlStale, res, "CRL: срок вышел");
		ActorVTls.RevokeCrl(ca, "not a crl", res);
		UnitAssert.EqualInt(ActorVTls.badCrl, res, "CRL: не CRL");
		ActorVTls.RevokeCrl(ca, D.ACert, res);
		UnitAssert.EqualInt(ActorVTls.badCrl, res, "CRL: сертификат вместо CRL");
		UnitAssert.EqualInt(5, SHORT(ca.crlFailed), "CRL: пять отказов учтены");
		UnitAssert.EqualInt(0, SHORT(ca.crlUpdates), "CRL: ни одного принятого");
		UnitAssert.EqualInt(0, ca.crlListed, "CRL: список пуст");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "CRL: после отказов сервер b принят");
		UnitAssert.EqualInt(0, SHORT(ca.revoked), "CRL: отзывов нет")
	END TestProcCrlRejected;

	PROCEDURE TestProcCrlKeepsPrevious*;
	(* принятый CRL не заменяется отвергнутым *)
		VAR ca: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "прежний CRL: принят");
		ActorVTls.RevokeCrl(ca, D.CrlForged, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "прежний CRL: поддельный отвергнут");
		UnitAssert.EqualInt(1, ca.crlListed, "прежний CRL: остался на месте")
	END TestProcCrlKeepsPrevious;

	PROCEDURE TestProcCrlFile*;
	(* CRL — файл: RevokeCrlFile, Rescan и Signal перечитывают его; нет файла — badCrl, прежний остаётся *)
		VAR ca, cb: ActorVTls.Config; d: ARRAY 512 OF CHAR; res: INTEGER; acted: BOOLEAN;
	BEGIN
		Tmp("crl", d);
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeCrlFile(ca, d + "/crl.pem", res);
		UnitAssert.EqualInt(ActorVTls.badCrl, res, "файл CRL: файла нет");
		Write(d + "/crl.pem", D.CrlEmpty);
		ActorVTls.Rescan(ca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "файл CRL: пустой CRL прочитан");
		UnitAssert.EqualInt(0, ca.crlListed, "файл CRL: номеров нет");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "файл CRL: кадры дошли");
		Write(d + "/crl.pem", D.CrlB); Write(d + "/signal", "1"); Os.hook.SleepUs(200000);
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(acted, "файл CRL: сигнал принят");
		UnitAssert.EqualInt(1, ca.crlListed, "файл CRL: по сигналу прочитан отзыв b");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "файл CRL: живое соединение отозвано");
		Os.hook.FRemove(d + "/crl.pem");
		ActorVTls.Rescan(ca, res);
		UnitAssert.EqualInt(ActorVTls.badCrl, res, "файл CRL: файл исчез — badCrl");
		UnitAssert.EqualInt(1, ca.crlListed, "файл CRL: прежний CRL остался")
	END TestProcCrlFile;

	(* --- срок на живом соединении, промежуточные центры (ADR 0111) ----------------------------- *)

	PROCEDURE Later (days: INTEGER; OUT d: Dates.DateTime);
	BEGIN
		Dates.NowInto(d); Dates.AddDays(d, days)
	END Later;

	PROCEDURE TestChainDates*;
	(* срок цепочки по пути VerifyChain: лист и промежуточные центры, корень не сверяется; без подписей *)
		VAR root, leaf, short: CryptoX509.Certificate; res: INTEGER; d: Dates.DateTime;
	BEGIN
		root := CryptoX509.ReadPemChain(D.Root, res);
		leaf := CryptoX509.ReadPemChain(D.IBCert, res);
		short := CryptoX509.ReadPemChain(D.ISBCert, res);
		UnitAssert.True((leaf # NIL) & (leaf.next # NIL) & (short # NIL) & (short.next # NIL), "цепочки: лист и центр");
		Later(0, d);
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.ChainDates(leaf, leaf, root, d, {}), "срок: сегодня в сроке");
		Later(4000, d);
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.ChainDates(leaf, leaf, root, d, {}), "срок: через 11 лет центр на 100 лет в сроке");
		UnitAssert.EqualInt(CryptoX509.ErrExpired, CryptoX509.ChainDates(short, short, root, d, {}),
			"срок: центр на 10 лет вышел, хотя лист на 100 лет в сроке");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.ChainDates(short, short, root, d, {CryptoX509.AllowOutdated}), "срок: AllowOutdated");
		Later(40000, d);
		UnitAssert.EqualInt(CryptoX509.ErrExpired, CryptoX509.ChainDates(leaf, leaf, root, d, {}), "срок: через 110 лет лист вышел");
		Later(-3650, d);
		UnitAssert.EqualInt(CryptoX509.ErrNotYetValid, CryptoX509.ChainDates(leaf, leaf, root, d, {}), "срок: до выдачи");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.ChainDates(NIL, NIL, root, d, {}), "срок: нет сертификата")
	END TestChainDates;

	PROCEDURE ExpiryRun (ca, cb: ActorVTls.Config; days: INTEGER; IN what: ARRAY OF CHAR);
	(* соединение живо, часы хоста уходят на days дней вперёд: живое соединение рвётся (ca — клиент, видит сертификат b) *)
	BEGIN
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), what + ": кадры дошли");
		UnitAssert.EqualInt(0, SHORT(ca.expired + cb.expired), what + ": пока ничего не истекло");
		ActorVTls.clockSkewDays := days;
		Os.hook.SleepUs(400000);
		PollBoth(20)
	END ExpiryRun;

	PROCEDURE TestProcExpiryLive*;
	(* сертификат истёк на открытом соединении (часы хоста ушли вперёд): обе стороны рвут соединение; новое при тех же часах не
	   открывается, при верных часах — открывается *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ExpiryRun(ca, cb, 40000, "живой срок");
		UnitAssert.EqualInt(1, SHORT(ca.expired), "живой срок: клиент оборвал соединение по сроку сервера");
		UnitAssert.EqualInt(1, SHORT(cb.expired), "живой срок: сервер оборвал соединение по сроку клиента");
		UnitAssert.EqualInt(1, SHORT(wa.lost), "живой срок: соединение закрыто");
		UnitAssert.EqualInt(0, SHORT(ca.revoked + cb.revoked), "живой срок: это не отзыв");
		ActorVTls.clockSkewDays := 0;
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "живой срок: при верных часах новое соединение работает")
	END TestProcExpiryLive;

	PROCEDURE TestProcExpiryLiveIntermediate*;
	(* центр цепочки узла b истёк, лист ещё нет: клиент рвёт живое соединение, у сервера a срок в порядке *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.ISBCert, D.ISBKey, FALSE);
		ExpiryRun(ca, cb, 4000, "живой срок центра");
		UnitAssert.EqualInt(1, SHORT(ca.expired), "живой срок центра: клиент оборвал соединение");
		UnitAssert.EqualInt(0, SHORT(cb.expired), "живой срок центра: сертификат клиента a в сроке")
	END TestProcExpiryLiveIntermediate;

	PROCEDURE TestProcIcaChain*;
	(* узлы от промежуточного центра: в файле лист и центр; соединение с корнем кластера в доверенных; центр узнан из своей
	   цепочки *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.IBCert, D.IBKey, FALSE);
		UnitAssert.EqualInt(0, ca.issuerCount, "центр: у узла от корня центров нет");
		UnitAssert.EqualInt(1, cb.issuerCount, "центр: у узла от центра он узнан из цепочки");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "центр: кадры дошли");
		UnitAssert.EqualInt(1, SHORT(ca.ready), "центр: клиент проверил сервер с цепочкой")
	END TestProcIcaChain;

	PROCEDURE Ica (VAR ca, cb: ActorVTls.Config; IN what: ARRAY OF CHAR);
	(* ca — узел a от корня, знает центр (AddIssuers); cb — узел b от центра *)
		VAR res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.IBCert, D.IBKey, FALSE);
		ActorVTls.AddIssuers(ca, D.Ica, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, what + ": центр принят");
		UnitAssert.EqualInt(1, ca.issuerCount, what + ": один центр");
		ActorVTls.AddIssuers(ca, D.Ica, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, what + ": повтор не ошибка");
		UnitAssert.EqualInt(1, ca.issuerCount, what + ": центр не удвоился")
	END Ica;

	PROCEDURE TestProcCrlIca*;
	(* CRL центра отзывает сертификат узла b от центра: при рукопожатии; без центра CRL не принимается *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "CRL центра: центра Config не знает");
		Ica(ca, cb, "CRL центра");
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CRL центра: принят");
		UnitAssert.EqualInt(1, ca.crlListed, "CRL центра: один номер");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "CRL центра: отозванный сервер не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "CRL центра: отказ учтён как отзыв");
		ActorVTls.RevokeCrl(ca, D.CrlIcaEmpty, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CRL центра: пустой принят");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "CRL центра: после замены на пустой сервер принят")
	END TestProcCrlIca;

	PROCEDURE TestProcCrlIcaLive*;
	(* CRL центра пришёл после рукопожатия: живое соединение рвётся; CRL корня с тем же номером не нужен *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		Ica(ca, cb, "живой CRL центра");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "живой CRL центра: кадры дошли");
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "живой CRL центра: принят");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "живой CRL центра: соединение отозвано");
		UnitAssert.EqualInt(0, Deliver("b", 2), "живой CRL центра: новое рукопожатие отвергнуто")
	END TestProcCrlIcaLive;

	PROCEDURE TestProcCrlIcaScope*;
	(* номер сертификата, выданного корнем, в CRL центра ничего не отзывает: список издателя действует на его сертификаты *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.AddIssuers(ca, D.Ica, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "область CRL: центр принят");
		ActorVTls.RevokeCrl(cb, D.CrlIcaX, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "область CRL: центра узел b не знает");
		ActorVTls.AddIssuers(cb, D.Ica, res);
		ActorVTls.RevokeCrl(cb, D.CrlIcaX, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "область CRL: принят");
		UnitAssert.EqualInt(1, cb.crlListed, "область CRL: в списке номер узла a");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "область CRL: узел a от корня не отозван чужим списком");
		UnitAssert.EqualInt(0, SHORT(cb.revoked), "область CRL: отзывов нет")
	END TestProcCrlIcaScope;

	PROCEDURE TestProcCrlMany*;
	(* несколько CRL в одном тексте (корень и центр): принимаются все или ни одного *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER; two, bad: ARRAY 8192 OF SHORTCHAR;
	BEGIN
		Ica(ca, cb, "несколько CRL");
		two := D.CrlC + D.CrlIcaB;
		ActorVTls.RevokeCrl(ca, two, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "несколько CRL: приняты");
		UnitAssert.EqualInt(2, ca.crlListed, "несколько CRL: два номера, по одному от издателя");
		UnitAssert.EqualInt(1, SHORT(ca.crlUpdates), "несколько CRL: одно обновление");
		bad := D.CrlIcaEmpty + D.CrlForged;
		ActorVTls.RevokeCrl(ca, bad, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "несколько CRL: один поддельный — отвергнуты все");
		UnitAssert.EqualInt(2, ca.crlListed, "несколько CRL: прежние на месте");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "несколько CRL: узел b от центра отозван");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "несколько CRL: отказ учтён")
	END TestProcCrlMany;

	PROCEDURE TestProcCrlIcaRsa*;
	(* цепочка с RSA-подписями: CRL центра подписан RSA; поддельная подпись отвергается; CRL RSA-корня тоже принимается *)
		VAR ca, cb: ActorVTls.Config; res, p: INTEGER; forged: ARRAY 4096 OF SHORTCHAR;
	BEGIN
		ca := Cfg(D.RsaRoot, D.RsaACert, D.RsaAKey, FALSE); cb := Cfg(D.RsaRoot, D.RsaBCert, D.RsaBKey, FALSE);
		UnitAssert.EqualInt(1, ca.issuerCount, "RSA: центр узнан из цепочки");
		forged := D.CrlRsaB; p := LEN(forged$) - 22 - 20;
		IF forged[p] = "A" THEN forged[p] := "B" ELSE forged[p] := "A" END;
		ActorVTls.RevokeCrl(ca, forged, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "RSA: подпись испорчена");
		ActorVTls.RevokeCrl(ca, D.CrlRsaB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "RSA: CRL центра принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "RSA: отозванный сервер не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "RSA: отказ учтён как отзыв");
		ActorVTls.RevokeCrl(ca, D.CrlRsaIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "RSA: CRL RSA-корня принят");
		ActorVTls.RevokeCrl(ca, D.CrlRsaB, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "RSA: центр отозван корнем — его CRL больше не принимается");
		ActorVTls.RevokeCrl(cb, D.CrlRsaA, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "RSA: CRL с клиентом принят у сервера")
	END TestProcCrlIcaRsa;

	PROCEDURE TestProcCrlIcaCnsa*;
	(* режим CNSA: цепочка P-384, CRL центра подписан ECDSA P-384 (SHA-384) *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root384, D.IACert384, D.IAKey384, TRUE); cb := Cfg(D.Root384, D.IBCert384, D.IBKey384, TRUE);
		UnitAssert.EqualInt(1, ca.issuerCount, "CNSA: центр узнан из цепочки");
		ActorVTls.RevokeCrl(ca, D.CrlIcaB384, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CNSA: CRL центра принят");
		UnitAssert.EqualInt(1, ca.crlListed, "CNSA: один номер");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "CNSA: отозванный сервер не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "CNSA: отказ учтён как отзыв");
		ActorVTls.RevokeCrl(ca, D.CrlIcaEmpty384, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CNSA: пустой CRL принят");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "CNSA: после пустого CRL сервер принят");
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "CNSA: CRL чужой цепочки (P-256) не принят")
	END TestProcCrlIcaCnsa;

	PROCEDURE TestProcCrlIcaFile*;
	(* CRL центра — файл с несколькими CRL: Rescan и Signal перечитывают его, живое соединение рвётся *)
		VAR ca, cb: ActorVTls.Config; d: ARRAY 512 OF CHAR; res: INTEGER; acted: BOOLEAN; two: ARRAY 8192 OF SHORTCHAR;
	BEGIN
		Tmp("crlica", d);
		Ica(ca, cb, "файл CRL центра");
		ActorVTls.RevokeCrlFile(ca, d + "/crl.pem", res);
		UnitAssert.EqualInt(ActorVTls.badCrl, res, "файл CRL центра: файла нет");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "файл CRL центра: кадры дошли");
		two := D.CrlEmpty + D.CrlIcaB;
		Write(d + "/crl.pem", two); Write(d + "/signal", "1"); Os.hook.SleepUs(200000);
		ActorVTls.Signal(ca, d + "/signal", acted);
		UnitAssert.True(acted, "файл CRL центра: сигнал принят");
		UnitAssert.EqualInt(1, ca.crlListed, "файл CRL центра: отзыв b прочитан");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "файл CRL центра: живое соединение отозвано")
	END TestProcCrlIcaFile;

	(* --- отзыв промежуточного центра, глубокие цепочки, срок собственного сертификата (ADR 0118) ----------- *)

	PROCEDURE TestProcCrlRevokesIca*;
	(* CRL корня с номером самого центра: цепочки узлов от центра отвергаются при рукопожатии; пока список не заменён
	   пустым — и новые соединения; узлы, выданные корнем, не затронуты *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.IBCert, D.IBKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlRootIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр отозван: CRL корня принят");
		UnitAssert.EqualInt(1, ca.crlListed, "центр отозван: в списке один номер (центр)");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "центр отозван: узел от центра не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "центр отозван: отказ учтён как отзыв");
		ActorVTls.RevokeCrl(ca, D.CrlEmpty, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр отозван: пустой CRL корня принят");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "центр возвращён: узел от центра принят")
	END TestProcCrlRevokesIca;

	PROCEDURE TestProcCrlRevokesIcaOthers*;
	(* CRL корня с центром не трогает узлы, выданные самим корнем *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlRootIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр отозван, прочие целы: CRL принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "центр отозван, прочие целы: узел от корня принят");
		UnitAssert.EqualInt(0, SHORT(ca.revoked + cb.revoked), "центр отозван, прочие целы: отзывов нет")
	END TestProcCrlRevokesIcaOthers;

	PROCEDURE TestProcCrlRevokesIcaLive*;
	(* соединение с узлом от центра открыто; пришёл CRL корня с центром: соединение рвётся, новое не открывается *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.IBCert, D.IBKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "живой отзыв центра: кадры дошли");
		ActorVTls.RevokeCrl(ca, D.CrlRootIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "живой отзыв центра: CRL принят");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "живой отзыв центра: соединение отозвано");
		UnitAssert.EqualInt(0, Deliver("b", 2), "живой отзыв центра: новое соединение не открывается")
	END TestProcCrlRevokesIcaLive;

	PROCEDURE TestProcCrlRevokesIcaClient*;
	(* сервер b (от корня) получил CRL корня с центром; клиент a от центра отвергается на стороне сервера *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.IACert, D.IAKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		ActorVTls.RevokeCrl(cb, D.CrlRootIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр клиента отозван: CRL принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "центр клиента отозван: кадры не дошли");
		UnitAssert.EqualInt(1, SHORT(cb.revoked), "центр клиента отозван: сервер отверг клиента как отозванного")
	END TestProcCrlRevokesIcaClient;

	PROCEDURE TestProcCrlRevokesIcaCnsa*;
	(* то же в режиме CNSA: цепочка P-384, CRL корня подписан ECDSA P-384 *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root384, D.ACert384, D.AKey384, TRUE); cb := Cfg(D.Root384, D.IBCert384, D.IBKey384, TRUE);
		ActorVTls.RevokeCrl(ca, D.CrlRootIca384, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "CNSA, центр отозван: CRL принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "CNSA, центр отозван: узел от центра не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "CNSA, центр отозван: отказ учтён как отзыв")
	END TestProcCrlRevokesIcaCnsa;

	PROCEDURE TestProcCrlRevokesIcaRsa*;
	(* цепочка с RSA-подписями: CRL RSA-корня отзывает RSA-центр, узлы от него отвергаются *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.RsaRoot, D.RsaACert, D.RsaAKey, FALSE); cb := Cfg(D.RsaRoot, D.RsaBCert, D.RsaBKey, FALSE);
		ActorVTls.RevokeCrl(ca, D.CrlRsaIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "RSA, центр отозван: CRL принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "RSA, центр отозван: узел от центра не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "RSA, центр отозван: отказ учтён как отзыв")
	END TestProcCrlRevokesIcaRsa;

	PROCEDURE Deep (VAR ca, cb: ActorVTls.Config; IN what: ARRAY OF CHAR);
	(* ca — узел a от корня, знает оба центра цепочки (AddIssuers); cb — узел b: корень, IcaL1, IcaL2, лист *)
		VAR res: INTEGER; both: ARRAY 4096 OF SHORTCHAR;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.JBCert, D.JBKey, FALSE);
		UnitAssert.EqualInt(2, cb.issuerCount, what + ": узел b узнал оба центра из своей цепочки");
		both := D.IcaL2 + D.IcaL1;
		ActorVTls.AddIssuers(ca, both, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, what + ": центры приняты");
		UnitAssert.EqualInt(2, ca.issuerCount, what + ": два центра")
	END Deep;

	PROCEDURE TestProcIcaDeep*;
	(* корень, IcaL1, IcaL2, лист: рукопожатие в обе стороны, у узла b — сервер, затем клиент *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		Deep(ca, cb, "глубокая цепочка");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "глубокая цепочка: узел b как сервер");
		UnitAssert.EqualInt(1, SHORT(ca.ready), "глубокая цепочка: клиент проверил сервер");
		UnitAssert.EqualInt(1, SHORT(cb.ready), "глубокая цепочка: сервер проверил клиента");
		ca := Cfg(D.Root, D.JACert, D.JAKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "глубокая цепочка: узел a как клиент");
		UnitAssert.EqualInt(1, SHORT(cb.ready), "глубокая цепочка: сервер проверил клиента с глубокой цепочкой")
	END TestProcIcaDeep;

	PROCEDURE TestProcCrlDeepLeaf*;
	(* CRL нижнего центра (IcaL2) отзывает лист узла b *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		Deep(ca, cb, "лист глубокой цепочки");
		ActorVTls.RevokeCrl(ca, D.CrlL2B, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "лист глубокой цепочки: CRL нижнего центра принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "лист глубокой цепочки: отозванный узел не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "лист глубокой цепочки: отказ учтён как отзыв");
		ActorVTls.RevokeCrl(ca, D.CrlL2Empty, res);
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "лист глубокой цепочки: после пустого CRL принят")
	END TestProcCrlDeepLeaf;

	PROCEDURE TestProcCrlDeepMiddle*;
	(* CRL верхнего центра (IcaL1) отзывает нижний (IcaL2): узел b отвергается, при рукопожатии и на живом соединении;
	   новый CRL IcaL1 без IcaL2 возвращает ему доверие — и в одном тексте со списком самого IcaL2: прежний список IcaL1
	   заменён новым того же издателя, а не добавлен к нему (ADR 0134) *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER; two: ARRAY 8192 OF SHORTCHAR; before: LONGINT;
	BEGIN
		Deep(ca, cb, "средний центр");
		ActorVTls.RevokeCrl(ca, D.CrlL1L2, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "средний центр: CRL IcaL1 принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "средний центр: узел под отозванным IcaL2 не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "средний центр: отказ учтён как отзыв");
		ActorVTls.RevokeCrl(ca, D.CrlL2Empty, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "средний центр: список отозванного IcaL2 не возвращает ему доверие (ADR 0134)");
		before := ca.crlDropped;
		two := D.CrlL1Empty + D.CrlL2Empty;
		ActorVTls.RevokeCrl(ca, two, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "средний центр: CRL IcaL1 без IcaL2 вместе со списком IcaL2 принят");
		UnitAssert.EqualInt(SHORT(before), SHORT(ca.crlDropped), "средний центр: список IcaL2 не отброшен — прежний CRL IcaL1 заменён");
		UnitAssert.EqualInt(2, ca.issuerCount, "средний центр: IcaL2 снова в наборе");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "средний центр: после CRL IcaL1 без IcaL2 узел принят");
		ActorVTls.RevokeCrl(ca, D.CrlL1L2, res);
		PollBoth(20);
		UnitAssert.EqualInt(2, SHORT(ca.revoked), "средний центр: живое соединение отозвано (второй отзыв)")
	END TestProcCrlDeepMiddle;

	PROCEDURE TestProcCrlDeepTop*;
	(* CRL корня отзывает верхний центр (IcaL1): отвергается вся цепочка под ним *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		Deep(ca, cb, "верхний центр");
		ActorVTls.RevokeCrl(ca, D.CrlRootL1, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "верхний центр: CRL корня принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "верхний центр: узел под отозванным IcaL1 не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "верхний центр: отказ учтён как отзыв")
	END TestProcCrlDeepTop;

	PROCEDURE TestProcIcaDeepBadLinks*;
	(* звено цепочки не годится: нарушен pathlen, подпись чужого ключа, истёкший срок центра — рукопожатие обрывается *)
		VAR ca: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Refused(ca, Cfg(D.Root, D.PLBCert, D.PLBKey, FALSE), "b", "pathlen нарушен");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "pathlen нарушен: клиент не принял сервер");
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Reopen(ca, Cfg(D.Root, D.JFBCert, D.JFBKey, FALSE), "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "подпись звена чужим ключом: кадры не дошли");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "подпись звена чужим ключом: клиент не принял сервер");
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Reopen(ca, Cfg(D.Root, D.JEBCert, D.JEBKey, FALSE), "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "центр истёк: кадры не дошли");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "центр истёк: клиент не принял сервер")
	END TestProcIcaDeepBadLinks;

	PROCEDURE TestProcIcaDepthLimit*;
	(* предел глубины CryptoX509: восемь промежуточных центров допустимы, девять — нет *)
		VAR ca: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Pair(ca, Cfg(D.Root, D.K8BCert, D.K8BKey, FALSE), "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "восемь центров: кадры дошли");
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		Reopen(ca, Cfg(D.Root, D.KBCert, D.KBKey, FALSE), "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "девять центров: кадры не дошли");
		UnitAssert.EqualInt(0, SHORT(ca.ready), "девять центров: клиент не принял сервер")
	END TestProcIcaDepthLimit;

	PROCEDURE TestProcMaxDepth*;
	(* SetMaxDepth: узел a не принимает цепочку глубже одного центра; цепочка с одним центром проходит, с двумя — нет *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); ActorVTls.SetMaxDepth(ca, 1);
		Pair(ca, Cfg(D.Root, D.IBCert, D.IBKey, FALSE), "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "предел 1: цепочка с одним центром принята");
		cb := Cfg(D.Root, D.JBCert, D.JBKey, FALSE);
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "предел 1: цепочка с двумя центрами отвергнута");
		UnitAssert.EqualInt(1, SHORT(ca.tooDeep), "предел 1: отказ учтён как слишком глубокая цепочка");
		UnitAssert.True(ca.why # "", "предел 1: причина названа");
		ActorVTls.SetMaxDepth(ca, 0);
		Reopen(ca, Cfg(D.Root, D.BCert, D.BKey, FALSE), "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "предел 0: узел от корня принят");
		Reopen(ca, Cfg(D.Root, D.IBCert, D.IBKey, FALSE), "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "предел 0: цепочка с центром отвергнута");
		ActorVTls.SetMaxDepth(ca, 8);
		Reopen(ca, Cfg(D.Root, D.JBCert, D.JBKey, FALSE), "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "предел 8: цепочка с двумя центрами принята")
	END TestProcMaxDepth;

	PROCEDURE TestProcExpiryLiveDeep*;
	(* средний центр трёхуровневой цепочки истёк на живом соединении (часы ушли на 11 лет), лист и корень в сроке *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.JSBCert, D.JSBKey, FALSE);
		ExpiryRun(ca, cb, 4000, "живой срок среднего центра");
		UnitAssert.EqualInt(1, SHORT(ca.expired), "живой срок среднего центра: клиент оборвал соединение")
	END TestProcExpiryLiveDeep;

	PROCEDURE TestProcOwnExpiredServer*;
	(* у узла b (сервер) собственный сертификат истёк: он не открывает соединение сам и называет причину *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BExpiredCert, D.BExpiredKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "свой срок сервера: кадры не дошли");
		UnitAssert.EqualInt(1, SHORT(cb.ownExpired), "свой срок сервера: отказ учтён как собственный срок");
		UnitAssert.True(cb.why # "", "свой срок сервера: причина названа");
		UnitAssert.EqualInt(0, SHORT(cb.ready + ca.ready), "свой срок сервера: рукопожатий нет")
	END TestProcOwnExpiredServer;

	PROCEDURE TestProcOwnExpiredClient*;
	(* у узла a (клиент) собственный сертификат истёк: соединение не открывается, причина названа *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.AExpiredCert, D.AExpiredKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "свой срок клиента: кадры не дошли");
		UnitAssert.True(ca.ownExpired >= 1, "свой срок клиента: отказ учтён как собственный срок");
		UnitAssert.True(ca.why # "", "свой срок клиента: причина названа");
		UnitAssert.EqualInt(0, SHORT(cb.ready + ca.ready), "свой срок клиента: рукопожатий нет")
	END TestProcOwnExpiredClient;

	PROCEDURE TestProcOwnExpiryLive*;
	(* часы узла b ушли на 11 лет: собственная цепочка b (центр на 10 лет) истекла, у a всё в сроке; b рвёт живое соединение сам,
	   новых не открывает, пока не сменит сертификат (Rotate) *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.ISBCert, D.ISBKey, FALSE);
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "свой срок на ходу: кадры дошли");
		cb.skewDays := 4000;
		Os.hook.SleepUs(400000);
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(cb.ownExpired), "свой срок на ходу: узел b оборвал соединение по своему сроку");
		UnitAssert.True(cb.why # "", "свой срок на ходу: причина названа");
		UnitAssert.EqualInt(0, SHORT(ca.expired), "свой срок на ходу: у a срок b в порядке");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "свой срок на ходу: новое соединение не открывается");
		UnitAssert.EqualInt(2, SHORT(cb.ownExpired), "свой срок на ходу: второй отказ учтён");
		ActorVTls.RotatePem(cb, D.Root, D.BNextCert, D.BNextKey, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "свой срок на ходу: смена сертификата принята");
		Reopen(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "свой срок на ходу: после смены сертификата соединение открывается")
	END TestProcOwnExpiryLive;

	(* --- отозванный центр снимается из набора (ADR 0134) ------------------------------------------------------ *)

	(* --- два потока администратора (ADR 0146) --- *)

	PROCEDURE AdmBody (arg: SYSTEM.ADDRESS);
		VAR res: INTEGER;
	BEGIN
		VOs.hook.BlockSignals;
		IF ~Kernel.RegisterThread() THEN admStarted := -1; RETURN END;
		admStarted := 1;
		ActorVTls.AddIssuers(adm, D.Ica, res);
		admDone := 1;
		Kernel.UnregisterThread
	END AdmBody;

	PROCEDURE AdmPause;
	(* первый вызов внутри AddIssuers: центр ещё не вставлен; второй поток зовёт тот же AddIssuers и ждём его до 500 мс *)
		VAR t0: LONGINT;
	BEGIN
		ActorVTls.testPause := NIL;
		IF VOs.hook.Start(AdmBody, 0, admT) THEN
			t0 := Kernel.Time();
			WHILE (admDone = 0) & (Kernel.Time() - t0 < 500) DO VOs.hook.Yield END
		ELSE admStarted := -2
		END
	END AdmPause;

	PROCEDURE TestProcAdminTwoThreads*;
	(* AddIssuers одного центра из двух потоков одновременно: второй ждёт первого, центр не удваивается *)
		VAR res: INTEGER;
	BEGIN
		UnitAssert.True(Kernel.AllowThreads(), "многонитевой режим");
		adm := Cfg(D.Root, D.ACert, D.AKey, FALSE);
		UnitAssert.EqualInt(0, adm.issuerCount, "центров нет");
		admDone := 0; admStarted := 0;
		ActorVTls.testPause := AdmPause;
		ActorVTls.AddIssuers(adm, D.Ica, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр принят");
		UnitAssert.True(admStarted >= 0, "второй поток запущен");
		VOs.hook.Join(admT);
		UnitAssert.EqualInt(1, admStarted, "второй поток зарегистрирован");
		UnitAssert.EqualInt(1, admDone, "второй поток закончил");
		UnitAssert.EqualInt(1, adm.issuerCount, "центр не удвоился");
		adm := NIL
	END TestProcAdminTwoThreads;

	PROCEDURE GenPause (c: ActorVTls.Config);
	(* внутри Check клиента: сверка уже прошла, поколение ещё не отмечено — отзываем сервер *)
	BEGIN
		IF c = genCfg THEN
			ActorVTls.testCheckPause := NIL; INC(genHits);
			IF ~ActorVTls.Revoke(c, genHex) THEN genHits := -100 END
		END
	END GenPause;

	PROCEDURE TestProcGenDuringCheck*;
	(* список сменился между сверкой нового канала и отметкой его поколения (ADR 0134, гонка 1): смена не теряется —
	   канал рвётся на следующем обращении *)
		VAR ca, cb: ActorVTls.Config;
	BEGIN
		ca := Cfg(D.Root, D.ACert, D.AKey, FALSE); cb := Cfg(D.Root, D.BCert, D.BKey, FALSE);
		UnitAssert.True(ActorVTls.SerialOfPem(D.BCert, genHex), "поколение: номер сервера");
		genCfg := ca; genHits := 0;
		ActorVTls.testCheckPause := GenPause;
		Pair(ca, cb, "b");
		IF Deliver("b", 2) = 0 THEN END;	(* рукопожатие; сколько кадров успеет до разрыва — не важно *)
		PollBoth(20);
		UnitAssert.EqualInt(1, genHits, "поколение: отзыв посреди сверки сделан");
		UnitAssert.EqualInt(1, ca.listed, "поколение: номер в списке");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "поколение: смена списка посреди сверки не потеряна — канал отозван");
		UnitAssert.EqualInt(1, SHORT(wa.lost), "поколение: соединение закрыто");
		genCfg := NIL
	END TestProcGenDuringCheck;

	PROCEDURE TestProcIssuerDropLive*;
	(* соединение с узлом от центра открыто; пришёл CRL корня с центром: соединение рвётся с причиной, центр снят из набора;
	   список самого центра отвергается — один и вместе с CRL корня; пустой CRL корня возвращает центр *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER; two: ARRAY 8192 OF SHORTCHAR; before: LONGINT;
	BEGIN
		Ica(ca, cb, "центр снят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(2, Deliver("b", 2), "центр снят: кадры дошли");
		UnitAssert.EqualInt(1, ca.issuerCount, "центр снят: до отзыва центр в наборе");
		ActorVTls.RevokeCrl(ca, D.CrlRootIca, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр снят: CRL корня принят");
		UnitAssert.EqualInt(0, ca.issuerCount, "центр снят: из набора убран");
		UnitAssert.EqualInt(1, ca.issuerRevoked, "центр снят: учтён снятым");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "центр снят: живое соединение порвано как отозванное");
		UnitAssert.True(ca.why # "", "центр снят: причина названа");
		before := ca.crlFailed;
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "центр снят: его собственный CRL не принят");
		UnitAssert.EqualInt(SHORT(before) + 1, SHORT(ca.crlFailed), "центр снят: отказ учтён");
		UnitAssert.EqualInt(1, SHORT(ca.crlDropped), "центр снят: CRL центра отброшен");
		UnitAssert.EqualInt(1, ca.crlListed, "центр снят: прежний CRL корня на месте");
		two := D.CrlRootIca + D.CrlIcaB;
		ActorVTls.RevokeCrl(ca, two, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр снят: текст с обоими принят — действует список корня");
		UnitAssert.EqualInt(1, ca.crlListed, "центр снят: из текста взят только список корня");
		UnitAssert.EqualInt(2, SHORT(ca.crlDropped), "центр снят: второй отброшенный CRL центра");
		UnitAssert.EqualInt(0, ca.issuerCount, "центр снят: набор прежний");
		ActorVTls.RevokeCrl(ca, D.CrlEmpty, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр снят: пустой CRL корня принят");
		UnitAssert.EqualInt(1, ca.issuerCount, "центр снят: центр возвращён в набор");
		UnitAssert.EqualInt(0, ca.issuerRevoked, "центр снят: снятых нет");
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "центр снят: возвращённый центр снова подписывает списки")
	END TestProcIssuerDropLive;

	PROCEDURE TestProcIssuerDropRev*;
	(* центр, отозванный по номеру в списке отозванных (Revoke), тоже снят: его CRL не принимается *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER; hex: ARRAY 80 OF CHAR;
	BEGIN
		Ica(ca, cb, "центр в списке");
		UnitAssert.True(ActorVTls.SerialOfPem(D.Ica, hex), "центр в списке: номер центра прочитан");
		UnitAssert.True(ActorVTls.Revoke(ca, hex), "центр в списке: номер добавлен");
		UnitAssert.EqualInt(0, ca.issuerCount, "центр в списке: из набора убран");
		UnitAssert.EqualInt(1, ca.issuerRevoked, "центр в списке: учтён снятым");
		ActorVTls.RevokeCrl(ca, D.CrlIcaB, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "центр в списке: его CRL не принят");
		Pair(ca, cb, "b");
		UnitAssert.EqualInt(0, Deliver("b", 2), "центр в списке: узел от центра не принят");
		UnitAssert.EqualInt(1, SHORT(ca.revoked), "центр в списке: отказ учтён как отзыв")
	END TestProcIssuerDropRev;

	PROCEDURE TestProcIssuerDropDeep*;
	(* CRL корня отзывает верхний центр цепочки: нижний под ним тоже снят, его CRL не принимается *)
		VAR ca, cb: ActorVTls.Config; res: INTEGER;
	BEGIN
		Deep(ca, cb, "оба центра");
		UnitAssert.EqualInt(2, ca.issuerCount, "оба центра: до отзыва в наборе оба");
		ActorVTls.RevokeCrl(ca, D.CrlRootL1, res);
		UnitAssert.EqualInt(ActorVTls.ok, res, "оба центра: CRL корня принят");
		UnitAssert.EqualInt(0, ca.issuerCount, "оба центра: из набора убраны оба");
		UnitAssert.EqualInt(2, ca.issuerRevoked, "оба центра: учтены снятыми");
		ActorVTls.RevokeCrl(ca, D.CrlL2B, res);
		UnitAssert.EqualInt(ActorVTls.crlUntrusted, res, "оба центра: CRL нижнего центра не принят");
		ActorVTls.RevokeCrl(ca, D.CrlEmpty, res);
		UnitAssert.EqualInt(2, ca.issuerCount, "оба центра: после пустого CRL корня оба вернулись")
	END TestProcIssuerDropDeep;

END Actor_devVTls.
