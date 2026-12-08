MODULE Web_devConfig;
(** Тесты настройки WebServer без кода (ADR 0175): параметры запуска --WEB_… доходят до NewServer; команды WebServer.Set…
	из живого процесса (Dialog.Call, как DevCommanders) меняют главный сервер; неверное значение — понятная ошибка
	(cfgError), сервер не меняется. Параметры процесса подменяет свой GetParHook. Порчи mutNoParams, mutNoCheck,
	mutCmdLost. *)

	IMPORT Dialog, WebServer, UnitAssert;

	CONST maxPar = 16;

	TYPE
		Hook = POINTER TO RECORD (Dialog.GetParHook) END;

	VAR
		keys, vals: ARRAY maxPar, 32 OF CHAR;
		npar: INTEGER;
		hook: Hook;

	PROCEDURE (h: Hook) GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR; OUT res: INTEGER);
		VAR i: INTEGER;
	BEGIN
		val := ""; res := 1; i := 0;
		WHILE i < npar DO
			IF keys[i] = key THEN val := vals[i]$; res := 0 END;
			INC(i)
		END
	END GetPar;

	PROCEDURE Clear;
	BEGIN
		npar := 0;
		IF hook = NIL THEN NEW(hook); Dialog.SetGetParHook(hook) END
	END Clear;

	PROCEDURE Put (IN k, v: ARRAY OF CHAR);
	BEGIN
		keys[npar] := k$; vals[npar] := v$; INC(npar)
	END Put;

	PROCEDURE Call (IN cmd: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.Call(cmd, "", res);
		UnitAssert.EqualInt(0, res, "команда выполнена интерпретатором")
	END Call;

	(* --- сценарии ------------------------------------------------------------------------------------- *)

	PROCEDURE ParamsScenario;
		VAR srv: WebServer.Server;
	BEGIN
		Clear;
		Put("WEB_MAXCONNS", "7"); Put("WEB_MAXBODY", "4096");
		Put("WEB_IDLEMS", "1234"); Put("WEB_IOMS", "567");
		Put("WEB_CMPMIN", "100"); Put("WEB_CMPLEVEL", "3");
		Put("WEB_ALTSVC", "0"); Put("WEB_ALTMA", "60");
		Put("WEB_H2CUP", "1"); Put("WEB_EARLYUNSAFE", "1");
		Put("WEB_TICKETS", "1"); Put("WEB_TICKETROT", "3600");
		srv := WebServer.NewServer();
		UnitAssert.EqualInt(0, LEN(WebServer.cfgError$), "параметры без ошибки");
		UnitAssert.EqualInt(7, srv.maxConns, "--WEB_MAXCONNS");
		UnitAssert.EqualInt(4096, srv.maxBody, "--WEB_MAXBODY");
		UnitAssert.True(srv.maxLine > 0, "незаданный предел остался прежним");
		UnitAssert.True(srv.idleMs = 1234, "--WEB_IDLEMS");
		UnitAssert.True(srv.ioMs = 567, "--WEB_IOMS");
		UnitAssert.EqualInt(100, srv.cmpMin, "--WEB_CMPMIN");
		UnitAssert.EqualInt(3, srv.cmpLevel, "--WEB_CMPLEVEL");
		UnitAssert.True(~srv.altOn, "--WEB_ALTSVC=0");
		UnitAssert.EqualInt(60, srv.altMa, "--WEB_ALTMA");
		UnitAssert.True(srv.h2cUp & ~srv.h2cPrior, "--WEB_H2CUP");
		UnitAssert.True(srv.earlyUnsafe, "--WEB_EARLYUNSAFE");
		UnitAssert.True(srv.tkSet & srv.tkOn & (srv.tkRot = 3600), "--WEB_TICKETS, --WEB_TICKETROT");
		Clear
	END ParamsScenario;

	PROCEDURE BadParamsScenario;
		VAR srv, def: WebServer.Server;
	BEGIN
		Clear; def := WebServer.NewServer();
		Put("WEB_MAXCONNS", "0"); Put("WEB_IDLEMS", "abc"); Put("WEB_CMPLEVEL", "12"); Put("WEB_H2CUP", "2");
		Put("WEB_TICKETROT", "-5");
		srv := WebServer.NewServer();
		UnitAssert.True(WebServer.cfgError # "", "неверный параметр — ошибка");
		UnitAssert.EqualInt(def.maxConns, srv.maxConns, "неверный --WEB_MAXCONNS не дошёл");
		UnitAssert.True(srv.idleMs = def.idleMs, "нечисловой --WEB_IDLEMS не дошёл");
		UnitAssert.EqualInt(def.cmpLevel, srv.cmpLevel, "неверный --WEB_CMPLEVEL не дошёл");
		UnitAssert.True(~srv.h2cUp, "неверный --WEB_H2CUP не дошёл");
		UnitAssert.True(~srv.tkSet, "неверный --WEB_TICKETROT не дошёл");
		Clear
	END BadParamsScenario;

	PROCEDURE CommandsScenario;
		VAR srv: WebServer.Server;
	BEGIN
		Clear; srv := WebServer.NewServer(); WebServer.SetMain(srv);
		Call("WebServer.SetLimits(11, 2000, 3000, 4000)");
		UnitAssert.EqualInt(0, LEN(WebServer.cfgError$), "SetLimits без ошибки");
		UnitAssert.EqualInt(11, srv.maxConns, "SetLimits: maxConns");
		UnitAssert.EqualInt(4000, srv.maxBody, "SetLimits: maxBody");
		Call("WebServer.SetTimeouts(500, 600)");
		UnitAssert.True((srv.idleMs = 500) & (srv.ioMs = 600), "SetTimeouts");
		Call("WebServer.SetCompression(10, 9)");
		UnitAssert.True((srv.cmpMin = 10) & (srv.cmpLevel = 9), "SetCompression");
		Call("WebServer.SetAltSvc(FALSE, 5)");
		UnitAssert.True(~srv.altOn & (srv.altMa = 5), "SetAltSvc");
		Call("WebServer.SetH2c(TRUE, TRUE)");
		UnitAssert.True(srv.h2cUp & srv.h2cPrior, "SetH2c");
		Call("WebServer.AllowEarlyUnsafe(TRUE)");
		UnitAssert.True(srv.earlyUnsafe, "AllowEarlyUnsafe");
		Call("WebServer.SetTicketKeys(TRUE, 120)");
		UnitAssert.True(srv.tkSet & srv.tkOn & (srv.tkRot = 120), "SetTicketKeys");
		Call("WebServer.RotateTicketKey");
		UnitAssert.EqualInt(0, LEN(WebServer.cfgError$), "RotateTicketKey без ошибки");
		WebServer.SetMain(NIL)
	END CommandsScenario;

	PROCEDURE BadCommandsScenario;
		VAR srv: WebServer.Server;
	BEGIN
		Clear; srv := WebServer.NewServer(); WebServer.SetMain(srv);
		Call("WebServer.SetLimits(11, 2000, 3000, 4000)");
		Call("WebServer.SetLimits(0, 2000, -1, 4000)");
		UnitAssert.True(WebServer.cfgError # "", "SetLimits(0…): ошибка");
		UnitAssert.EqualInt(11, srv.maxConns, "SetLimits(0…): сервер не изменился");
		Call("WebServer.SetTimeouts(500, 600)");
		Call("WebServer.SetTimeouts(0, 600)");
		UnitAssert.True((WebServer.cfgError # "") & (srv.idleMs = 500), "SetTimeouts(0…): ошибка, без изменений");
		Call("WebServer.SetCompression(10, 9)");
		Call("WebServer.SetCompression(10, 42)");
		UnitAssert.True((WebServer.cfgError # "") & (srv.cmpLevel = 9), "SetCompression(…, 42): ошибка, без изменений");
		Call("WebServer.SetAltSvc(TRUE, -1)");
		UnitAssert.True((WebServer.cfgError # "") & (srv.altMa = 86400), "SetAltSvc(…, -1): ошибка, без изменений");
		Call("WebServer.SetTicketKeys(TRUE, -1)");
		UnitAssert.True((WebServer.cfgError # "") & ~srv.tkSet, "SetTicketKeys(…, -1): ошибка, без изменений");
		WebServer.SetMain(NIL);
		Call("WebServer.SetLimits(1, 1, 1, 1)");
		UnitAssert.True(WebServer.cfgError # "", "без главного сервера — ошибка")
	END BadCommandsScenario;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {m};
		sc;
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		WebServer.SetMain(NIL); Clear;
		RETURN red
	END Red;

	(* --- тесты ---------------------------------------------------------------------------------------- *)

	PROCEDURE TestParams*;
	BEGIN ParamsScenario
	END TestParams;

	PROCEDURE TestBadParams*;
	BEGIN BadParamsScenario
	END TestBadParams;

	PROCEDURE TestCommands*;
	BEGIN CommandsScenario
	END TestCommands;

	PROCEDURE TestBadCommands*;
	BEGIN BadCommandsScenario
	END TestBadCommands;

	PROCEDURE TestMutNoParams*;
	BEGIN UnitAssert.True(Red(WebServer.mutNoParams, ParamsScenario), "NewServer без параметров ловится")
	END TestMutNoParams;

	PROCEDURE TestMutNoCheck*;
	BEGIN
		UnitAssert.True(Red(WebServer.mutNoCheck, BadCommandsScenario), "команда без проверки ловится");
		UnitAssert.True(Red(WebServer.mutNoCheck, BadParamsScenario), "параметры без проверки ловятся")
	END TestMutNoCheck;

	PROCEDURE TestMutCmdLost*;
	BEGIN UnitAssert.True(Red(WebServer.mutCmdLost, CommandsScenario), "команда мимо сервера ловится")
	END TestMutCmdLost;

END Web_devConfig.
