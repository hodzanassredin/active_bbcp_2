MODULE Obx_devWebForm;
(** Тест примера ObxWebForm (ADR 0101): форма регистрации по WebSocket — ошибки по полям, зависимость повтора пароля,
	условная группа «компания», отправка целиком, ошибка «имя занято» от актора. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, ActorV, WebServer, WebWs, WebElm, ObxWebForm, UnitAssert;

	CONST
		rxCap = 262144;
		crlf = 0DX + 0AX;

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		rx, last: ARRAY rxCap OF BYTE;
		rxLen, lastLen: INTEGER;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF ActorV.Drain() >= 0 THEN END;
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR a: WebElm.App;
	BEGIN
		srv := WebServer.NewServer();
		a := ObxWebForm.Build(srv);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; lastLen := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE Send (IN x: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO cli.WriteBytes(x, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END Send;

	PROCEDURE SendS (IN s: ARRAY OF SHORTCHAR);
		VAR x: ARRAY 1024 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO x[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		Send(x, n)
	END SendS;

	PROCEDURE Ev (IN s: ARRAY OF SHORTCHAR);
		(* событие кадром текста с маской *)
		VAR f: ARRAY 256 OF BYTE; pos, i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		pos := 0; i := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, n, TRUE, 05060708H);
		FOR i := 0 TO n - 1 DO f[pos + i] := S.VAL(BYTE, ORD(s[i])) END;
		WebWs.Unmask(f, pos - 4, pos, n);
		Send(f, pos + n)
	END Ev;

	PROCEDURE Frames;
		(* целые кадры сервера; последний вид (без первой буквы) — в last *)
		VAR p, hl, len, i: INTEGER;
	BEGIN
		p := 0;
		LOOP
			IF rxLen - p < 2 THEN EXIT END;
			len := rx[p + 1] MOD 128; hl := 2;
			IF len = 126 THEN
				IF rxLen - p < 4 THEN EXIT END;
				len := (rx[p + 2] MOD 256) * 256 + rx[p + 3] MOD 256; hl := 4
			END;
			IF rxLen - p < hl + len THEN EXIT END;
			IF rx[p] MOD 16 = WebWs.opText THEN
				FOR i := 1 TO len - 1 DO last[i - 1] := rx[p + hl + i] END; lastLen := len - 1
			END;
			INC(p, hl + len)
		END;
		FOR i := p TO rxLen - 1 DO rx[i - p] := rx[i] END; DEC(rxLen, p)
	END Frames;

	PROCEDURE Has (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := 0 TO lastLen - m DO
			j := 0; WHILE (j < m) & (last[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE Wait (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR t0: LONGINT; k: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, k); IF k > 0 THEN INC(rxLen, k) END;
			Frames;
			IF Has(pat) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END Wait;

	PROCEDURE WaitGone (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		(* Ждёт кадра, в котором pat уже нет: Wait по образцу, который есть и в прежнем виде, возвращается на прежнем кадре
			(гонка под wine: ответ на событие не успевает за первым опросом) *)
		VAR t0: LONGINT; k: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, k); IF k > 0 THEN INC(rxLen, k) END;
			Frames;
			IF ~Has(pat) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END WaitGone;

	PROCEDURE Open;
		VAR res, p, k: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		UnitAssert.True((res = CommStreams.done) & (cli # NIL), "клиент");
		SendS("GET /reg/ws HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf + "Connection: Upgrade" + crlf
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf + "Sec-WebSocket-Version: 13" + crlf + crlf);
		k := 0;
		WHILE (k < 300) & (rxLen < 129) DO Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, p); IF p > 0 THEN INC(rxLen, p) END; INC(k) END;
		UnitAssert.True(rxLen >= 129, "101");
		FOR k := 129 TO rxLen - 1 DO rx[k - 129] := rx[k] END; DEC(rxLen, 129)
	END Open;

	PROCEDURE TestRegistration*;
		(* коды: base 100 + номер поля; отправка 228; «новая форма» 1 *)
	BEGIN
		Open;
		UnitAssert.True(Wait("<h2>Registration</h2>"), "первый вид");
		UnitAssert.True(Has('id="f-name"') & Has('id="f-terms"') & ~Has('id="f-company"'), "поля; группа «компания» скрыта");
		UnitAssert.True(~Has('class="err"') & ~Has('id="form-bad"'), "до ввода ошибок нет");
		Ev("e228 ");
		UnitAssert.True(Wait('id="form-bad"'), "пустая форма отвергнута");
		UnitAssert.True(Has('id="e-name">required') & Has('id="e-email">required') & Has('id="e-terms">must be accepted'), "ошибки по полям");
		Ev("e100 a");
		UnitAssert.True(Wait('id="e-name">at least 2 characters'), "короткое имя");
		Ev("e100 anna"); Ev("e101 anna@mail.test"); Ev("e102 17");
		UnitAssert.True(Wait('id="e-age">not in range'), "возраст вне 18..120");
		Ev("e102 33"); Ev("e103 secret12"); Ev("e104 secret12"); Ev("e105 0"); Ev("e108 1");
		UnitAssert.True(Wait('data-arg="0" checked=""'), "флажок отмечен: следующий ввод — снять");
		UnitAssert.True(~Has('id="e-pass2"') & ~Has('id="e-age"'), "повтор и возраст верны");
		Ev("e103 secret13");
		UnitAssert.True(Wait('id="e-pass2">does not match'), "зависимость: пароль изменён — повтор перепроверен");
		Ev("e104 secret13"); Ev("e105 1");
		UnitAssert.True(Wait('id="f-company"') & Has('id="f-taxid"'), "тип «company» открыл группу");
		UnitAssert.True(~Has('id="e-pass2"'), "повтор исправлен");
		Ev("e228 ");
		UnitAssert.True(Wait('id="e-company">required') & Has('id="e-taxid">required'), "поля группы проверены");
		UnitAssert.True(~Has('id="welcome"'), "не принято");
		Ev("e106 Acme <&>"); Ev("e107 7701"); Ev("e228 ");
		UnitAssert.True(Wait('id="welcome">Welcome, anna! sent=1'), "принято целиком");
		UnitAssert.True(Has('id="form-ok"') & Has('data-click="1"'), "итог приёма и кнопка новой формы");
		Ev("e1");
		UnitAssert.True(WaitGone('id="welcome"') & Wait("<h2>Registration</h2>") & ~Has('id="welcome"') & ~Has('id="f-company"'), "новая форма пуста");
		UnitAssert.True(Has('id="f-name" type="text" data-input="100" value=""'), "значение сброшено")
	END TestRegistration;

	PROCEDURE TestExternalError*;
		(* имя «admin» занято — это знает только актор: ошибка поля после отправки, снимается правкой поля *)
	BEGIN
		Open;
		UnitAssert.True(Wait("<h2>Registration</h2>"), "первый вид");
		Ev("e100 admin"); Ev("e101 a@b.cd"); Ev("e102 40"); Ev("e103 password1"); Ev("e104 password1"); Ev("e105 0"); Ev("e108 1");
		Ev("e228 ");
		UnitAssert.True(Wait('id="e-name">already taken'), "имя занято");
		UnitAssert.True(~Has('id="welcome"') & Has('id="form-bad"'), "форма не принята");
		Ev("e100 root");
		UnitAssert.True(Wait('value="root"') & ~Has('id="e-name"') & ~Has('id="form-ok"'), "правка имени снимает ошибку");
		Ev("e228 ");
		UnitAssert.True(Wait('id="welcome">Welcome, root!'), "другое имя принято")
	END TestExternalError;

END Obx_devWebForm.
