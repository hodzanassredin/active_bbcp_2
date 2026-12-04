MODULE Actor_devVTls;
(** Провод ActorVNetTcp с каналом ActorVTls (TLS 1.3, ADR 0100) внутри одного процесса: два провода на 127.0.0.1.
	Кадр доходит до Deliver по гибриду X25519MLKEM768 и в режиме CNSA (SecP384r1MLKEM1024, AES-256-GCM); рабочий
	обмен не выделяет; отвергаются чужой корень, чужой ключ к сертификату узла, сервер с сертификатом другого
	узла и узел, назвавшийся в рукопожатии провода не тем именем, что в сертификате.

	Смена сертификата и ключа без перезапуска (ADR 0103): новое соединение идёт с новым сертификатом, открытое
	доживает со старым; неудачная смена оставляет прежний. Отзыв: номер из списка отвергается при рукопожатии и
	рвёт живое соединение; список — файл, перечитывается по сигналу (Signal). Порчи — переменные среды
	VTLS_MUT (ActorVTls.mutations) и VNETTCP_MUT (ActorVNetTcp.mutations). *)

	IMPORT SYSTEM, Libc := LinLibc, Kernel, Os, Strings, ActorVNet, ActorVNetTcp, ActorVTls, D := Actor_devVTlsData, UnitAssert;

	CONST
		hybrid = 4588; p384kem = 4589; mlkem1024 = 514;	(* группы TLS *)
		aes256 = 4866;	(* TLS_AES_256_GCM_SHA384 *)

	VAR wa, wb: ActorVNetTcp.Wire;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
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
		ActorVTls.mutations := {}; ActorVNetTcp.mutations := {}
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

END Actor_devVTls.
