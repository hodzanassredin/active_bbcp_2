MODULE Web_devH2Client;
(** Клиент HTTP/2 для тестов WebH2: кадры вручную поверх любого CommStreams.Stream (сырой TCP или TLS).
	Ожидание — через idle (тест гонит сервер главным циклом или ждёт сокет в задаче). Результаты по потокам —
	в массивах по номеру (sid - 1) DIV 2: статус, заголовки строкой «имя: значение|…», тело, RST_STREAM. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, WebHpack;

	CONST
		maxS* = 128;
		bodyCap* = 1100000;
		bodyStreams* = 8;
		rxCap = 2 * 1024 * 1024;

		tData = 0; tHeaders = 1; tRst = 3; tSettings = 4; tPing = 6; tGoaway = 7; tWindow = 8; tCont = 9;

	TYPE
		Idle* = PROCEDURE (ms: INTEGER);

	VAR
		cs-: CommStreams.Stream;
		idle*: Idle;
		rx: ARRAY rxCap OF BYTE;
		rxLen, rxPos: INTEGER;
		dec: WebHpack.Decoder;
		fl: WebHpack.Fields;
		scratch: ARRAY 20000 OF BYTE;
		(* что пришло *)
		status*: ARRAY maxS OF INTEGER;
		hdrs*: ARRAY maxS OF ARRAY 1024 OF CHAR;
		ended*: ARRAY maxS OF BOOLEAN;
		rst*: ARRAY maxS OF INTEGER;			(* -1 — не было *)
		bodyLen*: ARRAY maxS OF INTEGER;
		dataFrames*: ARRAY maxS OF INTEGER;
		bodies*: POINTER TO ARRAY OF BYTE;
		goaway*, goawayLast*: INTEGER;			(* -1 — не было *)
		altsvc*: ARRAY 128 OF CHAR;				(* последний кадр ALTSVC (RFC 7838): origin, «|», значение *)
		altsvcN*, altsvcSid*: INTEGER;			(* сколько кадров ALTSVC и поток последнего *)
		settingsSeen*, settingsAcks*, pings*: INTEGER;
		srvStreams*: INTEGER;
		headersEndStream*: ARRAY maxS OF BOOLEAN;	(* END_STREAM на самом HEADERS *)
		(* окна отправки клиента и политика приёма *)
		sendWin: LONGINT;
		sWin: ARRAY maxS OF LONGINT;
		peerInit: LONGINT;
		auto*: BOOLEAN;							(* отвечать WINDOW_UPDATE на принятые DATA *)
		recvStream: ARRAY maxS OF INTEGER;
		recvConn: INTEGER;
		hdrsDone*: INTEGER;
		trailers*: ARRAY maxS OF ARRAY 256 OF CHAR;	(* HEADERS без :status — заключительные поля, как hdrs *)
		interim*: ARRAY maxS OF INTEGER;			(* сколько промежуточных ответов 1xx пришло *)
		interimStatus*: ARRAY maxS OF INTEGER;		(* статус последнего из них *)
		wtSet*: ARRAY 8 OF INTEGER;				(* параметры WebTransport сервера 0x2b60..0x2b66 (0 — не объявлено) *)
		connectProto*: INTEGER;					(* SETTINGS_ENABLE_CONNECT_PROTOCOL сервера (0 — не объявлено) *)
		noPrio*: INTEGER;						(* SETTINGS_NO_RFC7540_PRIORITIES сервера (-1 — не объявлено) *)
		dataOrder*: ARRAY 64 OF INTEGER;			(* номера потоков принятых кадров DATA по порядку прихода *)
		nOrder*: INTEGER;
		winUpd*: ARRAY maxS OF INTEGER;			(* WINDOW_UPDATE сервера на поток (по номеру (sid - 1) DIV 2) *)
		connWinUpd*: INTEGER;					(* WINDOW_UPDATE сервера на соединение *)
		goLast*: ARRAY 4 OF INTEGER;				(* GOAWAY по порядку: последний номер потока *)
		nGoaway*: INTEGER;
		autoPing*: BOOLEAN;					(* отвечать PING-ACK на PING сервера *)
		serverPings*: INTEGER;					(* PING сервера (не ACK) *)
		pingData: ARRAY 8 OF BYTE;
		blockLen*: ARRAY maxS OF INTEGER;			(* длина блока заголовков окончательного ответа в байтах *)
		head101*: ARRAY 512 OF CHAR;				(* ответ HTTP/1.1 на h2c Upgrade, без CRLF в конце *)
		skipHead: BOOLEAN;

	PROCEDURE Reset*;
		VAR i: INTEGER;
	BEGIN
		rxLen := 0; rxPos := 0; dec.Init(4096); fl.Clear;
		FOR i := 0 TO maxS - 1 DO
			status[i] := 0; hdrs[i] := ""; ended[i] := FALSE; rst[i] := -1; bodyLen[i] := 0; dataFrames[i] := 0;
			headersEndStream[i] := FALSE; sWin[i] := 65535; recvStream[i] := 0;
			trailers[i] := ""; interim[i] := 0; interimStatus[i] := 0; winUpd[i] := 0; blockLen[i] := 0
		END;
		FOR i := 0 TO 63 DO dataOrder[i] := 0 END;
		FOR i := 0 TO 3 DO goLast[i] := -1 END;
		nOrder := 0; connWinUpd := 0; nGoaway := 0; autoPing := TRUE; serverPings := 0; noPrio := -1;
		connectProto := 0; head101 := ""; skipHead := FALSE; altsvc := ""; altsvcN := 0; altsvcSid := -1;
		FOR i := 0 TO 7 DO wtSet[i] := 0 END;
		goaway := -1; goawayLast := -1; settingsSeen := 0; settingsAcks := 0; pings := 0; srvStreams := 0;
		sendWin := 65535; peerInit := 65535; auto := TRUE; recvConn := 0; hdrsDone := 0
	END Reset;

	PROCEDURE Put32 (VAR b: ARRAY OF BYTE; pos, v: INTEGER);
	BEGIN
		b[pos] := S.VAL(BYTE, ASH(v, -24) MOD 256); b[pos + 1] := S.VAL(BYTE, ASH(v, -16) MOD 256);
		b[pos + 2] := S.VAL(BYTE, ASH(v, -8) MOD 256); b[pos + 3] := S.VAL(BYTE, v MOD 256)
	END Put32;

	PROCEDURE WriteAll (IN b: ARRAY OF BYTE; n: INTEGER);
		VAR k, w, tries: INTEGER;
	BEGIN
		k := 0; tries := 0;
		WHILE (k < n) & (tries < 20000) DO
			cs.WriteBytes(b, k, n - k, w); INC(k, w);
			IF w = 0 THEN
				IF ~cs.IsConnected() THEN RETURN END;
				INC(tries); idle(1)
			END
		END
	END WriteAll;

	PROCEDURE Raw* (IN b: ARRAY OF BYTE; n: INTEGER);
	BEGIN
		WriteAll(b, n)
	END Raw;

	PROCEDURE Frame* (typ, flags, sid: INTEGER; IN p: ARRAY OF BYTE; n: INTEGER);
		(* кадр с нагрузкой p[0, n) *)
		VAR f: ARRAY 9 + 16384 OF BYTE; i: INTEGER;
	BEGIN
		f[0] := S.VAL(BYTE, ASH(n, -16) MOD 256); f[1] := S.VAL(BYTE, ASH(n, -8) MOD 256); f[2] := S.VAL(BYTE, n MOD 256);
		f[3] := S.VAL(BYTE, typ); f[4] := S.VAL(BYTE, flags); Put32(f, 5, sid);
		FOR i := 0 TO n - 1 DO f[9 + i] := p[i] END;
		WriteAll(f, 9 + n)
	END Frame;

	PROCEDURE Settings* (id, v: INTEGER);
		VAR p: ARRAY 6 OF BYTE;
	BEGIN
		p[0] := S.VAL(BYTE, ASH(id, -8) MOD 256); p[1] := S.VAL(BYTE, id MOD 256); Put32(p, 2, v);
		Frame(tSettings, 0, 0, p, 6)
	END Settings;

	PROCEDURE Preface;
		(* приглашение клиента и пустой SETTINGS *)
		VAR pre: ARRAY 32 OF BYTE; i: INTEGER; t: ARRAY 25 OF CHAR; e: ARRAY 1 OF BYTE;
	BEGIN
		t := "PRI * HTTP/2.0" + 0DX + 0AX + 0DX + 0AX + "SM" + 0DX + 0AX + 0DX + 0AX;
		FOR i := 0 TO 23 DO pre[i] := S.VAL(BYTE, ORD(t[i])) END;
		WriteAll(pre, 24);
		Frame(tSettings, 0, 0, e, 0)
	END Preface;

	PROCEDURE Open* (s: CommStreams.Stream; sendPreface: BOOLEAN);
	BEGIN
		cs := s; Reset;
		IF bodies = NIL THEN NEW(bodies, bodyStreams * bodyCap) END;
		fl.Init(70000);
		IF sendPreface THEN Preface END
	END Open;

	PROCEDURE Block* (sid: INTEGER; IN hdr: ARRAY OF BYTE; n: INTEGER; flags: INTEGER);
		(* готовый блок заголовков одним кадром HEADERS *)
	BEGIN
		Frame(tHeaders, flags, sid, hdr, n)
	END Block;

	PROCEDURE Encode* (IN spec: ARRAY OF SHORTCHAR; VAR out: ARRAY OF BYTE; OUT n: INTEGER);
		(** Блок заголовков из строки «имя=значение|имя=значение»; имя может начинаться с «:» (его «=» не разделитель). *)
		VAR i, k, vs: INTEGER; ok: BOOLEAN; nm, vl: ARRAY 1024 OF SHORTCHAR;
	BEGIN
		n := 0; i := 0;
		WHILE spec[i] # 0X DO
			k := 0; WHILE (spec[i] # "=") OR (k = 0) DO nm[k] := spec[i]; INC(k); INC(i) END; nm[k] := 0X; INC(i);
			vs := 0; WHILE (spec[i] # "|") & (spec[i] # 0X) DO vl[vs] := spec[i]; INC(vs); INC(i) END; vl[vs] := 0X;
			IF spec[i] = "|" THEN INC(i) END;
			ok := WebHpack.EncodeStr(out, n, nm, vl)
		END
	END Encode;

	PROCEDURE Custom* (sid: INTEGER; IN spec: ARRAY OF SHORTCHAR; endStream: BOOLEAN);
		(** HEADERS с заголовками из spec без добавлений (в том числе неверными). *)
		VAR n: INTEGER;
	BEGIN
		Encode(spec, scratch, n);
		IF endStream THEN Frame(tHeaders, 5, sid, scratch, n) ELSE Frame(tHeaders, 4, sid, scratch, n) END
	END Custom;

	PROCEDURE Split* (sid: INTEGER; IN spec: ARRAY OF SHORTCHAR; first: INTEGER; endStream: BOOLEAN);
		(** Блок заголовков в HEADERS (первые first байт) и CONTINUATION (остальное). *)
		VAR n: INTEGER; rest: ARRAY 20000 OF BYTE; i: INTEGER;
	BEGIN
		Encode(spec, scratch, n);
		IF endStream THEN Frame(tHeaders, 1, sid, scratch, first) ELSE Frame(tHeaders, 0, sid, scratch, first) END;
		FOR i := first TO n - 1 DO rest[i - first] := scratch[i] END;
		Frame(tCont, 4, sid, rest, n - first)
	END Split;

	PROCEDURE Request* (sid: INTEGER; IN method, path, extra: ARRAY OF SHORTCHAR; endStream: BOOLEAN);
		(** HEADERS: :method :scheme :path :authority и extra («имя=значение|…», имена в нижнем регистре). *)
		VAR spec: ARRAY 2048 OF SHORTCHAR;
	BEGIN
		spec := ":method=" + method + "|:scheme=https|:path=" + path + "|:authority=h2.test";
		IF extra # "" THEN spec := spec + "|" + extra END;
		Custom(sid, spec, endStream)
	END Request;

	PROCEDURE U32 (p: INTEGER): INTEGER;
		(* 31 бит, старший байт — по модулю 128 *)
	BEGIN
		RETURN (((rx[p] MOD 128) * 256 + rx[p + 1] MOD 256) * 256 + rx[p + 2] MOD 256) * 256 + rx[p + 3] MOD 256
	END U32;

	PROCEDURE Parse;
		(* разобрать принятые кадры *)
		VAR len, typ, flags, sid, idx, p0, e, pad, i, res, k, id, v, at, st, bl: INTEGER; nm, vl: ARRAY 256 OF SHORTCHAR;
			ack: ARRAY 8 OF BYTE; ee: ARRAY 1 OF BYTE; line: ARRAY 1024 OF CHAR;
	BEGIN
		WHILE rxLen - rxPos >= 9 DO
			len := ((rx[rxPos] MOD 256) * 256 + rx[rxPos + 1] MOD 256) * 256 + rx[rxPos + 2] MOD 256;
			IF rxLen - rxPos < 9 + len THEN RETURN END;
			typ := rx[rxPos + 3] MOD 256; flags := rx[rxPos + 4] MOD 256;
			sid := U32(rxPos + 5);
			p0 := rxPos + 9; e := p0 + len;
			idx := (sid - 1) DIV 2; IF (sid = 0) OR (idx >= maxS) THEN idx := 0 END;
			CASE typ OF
				tSettings:
					IF flags MOD 2 = 1 THEN INC(settingsAcks)
					ELSE
						INC(settingsSeen);
						FOR i := 0 TO len DIV 6 - 1 DO
							k := p0 + 6 * i; id := (rx[k] MOD 256) * 256 + rx[k + 1] MOD 256;
							v := U32(k + 2);
							IF id = 3 THEN srvStreams := v ELSIF id = 8 THEN connectProto := v ELSIF id = 9 THEN noPrio := v
							ELSIF (id >= 2B60H) & (id <= 2B66H) THEN wtSet[id - 2B60H] := v END
						END;
						Frame(tSettings, 1, 0, ee, 0)
					END
			| tHeaders, tCont:
					pad := 0; k := p0;
					IF (typ = tHeaders) & (flags DIV 8 MOD 2 = 1) THEN pad := rx[k] MOD 256; INC(k) END;
					IF (typ = tHeaders) & (flags DIV 32 MOD 2 = 1) THEN INC(k, 5) END;
					fl.Clear; bl := e - pad - k;
					res := dec.Decode(rx, k, e - pad - k, fl);
					IF res = WebHpack.ok THEN
						line := ""; st := -1;
						FOR i := 0 TO fl.n - 1 DO
							fl.Get(i, nm, vl);
							IF nm = ":status" THEN
								st := 0; k := 0;
								WHILE vl[k] # 0X DO st := st * 10 + ORD(vl[k]) - 48; INC(k) END
							ELSE
								IF line # "" THEN line := line + "|" END;
								line := line + nm$ + ": " + vl$
							END
						END;
						IF st < 0 THEN
							trailers[idx] := line$	(* заключительные поля *)
						ELSIF st < 200 THEN
							INC(interim[idx]); interimStatus[idx] := st
						ELSE
							status[idx] := st; hdrs[idx] := line$; blockLen[idx] := bl
						END;
						INC(hdrsDone);
						IF flags DIV 1 MOD 2 = 1 THEN ended[idx] := TRUE; headersEndStream[idx] := TRUE END
					END
			| tData:
					pad := 0; k := p0;
					IF flags DIV 8 MOD 2 = 1 THEN pad := rx[k] MOD 256; INC(k) END;
					INC(dataFrames[idx]);
					IF nOrder < 64 THEN dataOrder[nOrder] := sid; INC(nOrder) END;
					IF idx < bodyStreams THEN
						FOR i := k TO e - pad - 1 DO
							IF bodyLen[idx] < bodyCap THEN
								at := idx * bodyCap + bodyLen[idx]; bodies[at] := rx[i]; INC(bodyLen[idx])
							END
						END
					ELSE INC(bodyLen[idx], e - pad - k) END;
					IF flags MOD 2 = 1 THEN ended[idx] := TRUE
					ELSIF auto & (len > 0) THEN
						INC(recvStream[idx], len); INC(recvConn, len);
						IF recvStream[idx] >= 8192 THEN
							Put32(ack, 0, recvStream[idx]); Frame(tWindow, 0, sid, ack, 4); recvStream[idx] := 0
						END
					END;
					IF auto & (len > 0) & (recvConn >= 8192) THEN Put32(ack, 0, recvConn); Frame(tWindow, 0, 0, ack, 4); recvConn := 0 END
			| tRst:
					rst[idx] := U32(p0)
			| tPing:
					IF flags MOD 2 = 1 THEN INC(pings)
					ELSE
						INC(serverPings);
						FOR i := 0 TO 7 DO pingData[i] := rx[p0 + i] END;
						IF autoPing THEN
							FOR i := 0 TO 7 DO ack[i] := rx[p0 + i] END;
							Frame(tPing, 1, 0, ack, 8)
						END
					END
			| tGoaway:
					IF nGoaway < 4 THEN goLast[nGoaway] := U32(p0) END;
					INC(nGoaway);
					goawayLast := U32(p0);
					goaway := U32(p0 + 4)
			| 10:	(* ALTSVC: длина origin (2 байта), origin, значение *)
					INC(altsvcN); altsvcSid := sid;
					k := (rx[p0] MOD 256) * 256 + rx[p0 + 1] MOD 256; i := 0;
					WHILE (i < k) & (i < LEN(altsvc) - 2) DO altsvc[i] := CHR(rx[p0 + 2 + i] MOD 256); INC(i) END;
					altsvc[i] := "|"; INC(i); k := p0 + 2 + k;
					WHILE (k < e) & (i < LEN(altsvc) - 1) DO altsvc[i] := CHR(rx[k] MOD 256); INC(i); INC(k) END;
					altsvc[i] := 0X
			| tWindow:
					v := U32(p0);
					IF sid = 0 THEN INC(sendWin, v); INC(connWinUpd) ELSE INC(sWin[idx], v); INC(winUpd[idx]) END
			ELSE
			END;
			rxPos := e
		END
	END Parse;

	PROCEDURE Read;
		(* прочитать, что пришло; при skipHead — отрезать ответ HTTP/1.1 на Upgrade (до CRLFCRLF), кадры не разбирать *)
		VAR n, i, k: INTEGER;
	BEGIN
		IF rxPos > 0 THEN
			IF rxPos < rxLen THEN S.MOVE(S.ADR(rx[rxPos]), S.ADR(rx[0]), rxLen - rxPos) END;
			DEC(rxLen, rxPos); rxPos := 0
		END;
		cs.ReadBytes(rx, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END;
		IF skipHead THEN
			i := rxPos;
			WHILE (i + 3 < rxLen) & ~((rx[i] = 13) & (rx[i + 1] = 10) & (rx[i + 2] = 13) & (rx[i + 3] = 10)) DO INC(i) END;
			IF i + 3 >= rxLen THEN RETURN END;
			k := 0;
			WHILE (rxPos + k < i) & (k < LEN(head101) - 1) DO head101[k] := CHR(rx[rxPos + k] MOD 256); INC(k) END;
			head101[k] := 0X;
			rxPos := i + 4; skipHead := FALSE
		END
	END Read;

	PROCEDURE Poll*;
		(* прочитать, что пришло, и разобрать *)
	BEGIN
		Read;
		IF ~skipHead THEN Parse END
	END Poll;

	PROCEDURE OpenUpgrade* (s: CommStreams.Stream): BOOLEAN;
		(** h2c по Upgrade: запрос HTTP/1.1 клиент уже отправил в s. Ждёт ответ, разбирает его в head101, шлёт приглашение и
			SETTINGS. FALSE — ответа нет. Поток 1 — сам запрос. *)
		VAR t0: LONGINT;
	BEGIN
		Open(s, FALSE);
		skipHead := TRUE;
		t0 := Kernel.Time();
		WHILE skipHead & (Kernel.Time() - t0 < 3000) DO idle(2); Read END;	(* кадры не разбираем: приглашение клиента идёт первым *)
		IF skipHead THEN RETURN FALSE END;
		Preface;
		RETURN TRUE
	END OpenUpgrade;

	PROCEDURE UntilData* (sid, n, ms: INTEGER): BOOLEAN;
		(** ждать, пока в теле потока sid наберётся n байт *)
		VAR t0: LONGINT; idx: INTEGER;
	BEGIN
		idx := (sid - 1) DIV 2; t0 := Kernel.Time();
		WHILE (bodyLen[idx] < n) & ~ended[idx] & (rst[idx] < 0) & (Kernel.Time() - t0 < ms) DO idle(2); Poll END;
		RETURN bodyLen[idx] >= n
	END UntilData;

	PROCEDURE Wait* (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT idle(2); Poll UNTIL Kernel.Time() - t0 >= ms
	END Wait;

	PROCEDURE Until* (sid: INTEGER; ms: INTEGER): BOOLEAN;
		(* ждать конца потока sid *)
		VAR t0: LONGINT; idx: INTEGER;
	BEGIN
		idx := (sid - 1) DIV 2; t0 := Kernel.Time();
		WHILE ~ended[idx] & (rst[idx] < 0) & (goaway < 0) & (Kernel.Time() - t0 < ms) DO idle(2); Poll END;
		RETURN ended[idx]
	END Until;

	PROCEDURE UntilCond* (what: INTEGER; ms: INTEGER): BOOLEAN;
		(* 0 — GOAWAY, 1 — SETTINGS сервера, 2 — подтверждение наших SETTINGS, 3 — PING-ACK *)
		VAR t0: LONGINT;
		PROCEDURE Ok (): BOOLEAN;
		BEGIN
			CASE what OF
				0: RETURN goaway >= 0
			| 1: RETURN settingsSeen > 0
			| 2: RETURN settingsAcks > 0
			| 3: RETURN pings > 0
			ELSE RETURN FALSE END
		END Ok;
	BEGIN
		t0 := Kernel.Time();
		WHILE ~Ok() & (Kernel.Time() - t0 < ms) DO idle(2); Poll END;
		RETURN Ok()
	END UntilCond;

	PROCEDURE UntilRst* (sid: INTEGER; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT; idx: INTEGER;
	BEGIN
		idx := (sid - 1) DIV 2; t0 := Kernel.Time();
		WHILE (rst[idx] < 0) & (goaway < 0) & (Kernel.Time() - t0 < ms) DO idle(2); Poll END;
		RETURN rst[idx] >= 0
	END UntilRst;

	PROCEDURE Body* (sid: INTEGER; VAR s: ARRAY OF CHAR);
		(* тело потока строкой (первые LEN-1 байт) *)
		VAR idx, i, n: INTEGER;
	BEGIN
		idx := (sid - 1) DIV 2; n := bodyLen[idx];
		IF n > LEN(s) - 1 THEN n := LEN(s) - 1 END;
		IF idx >= bodyStreams THEN s[0] := 0X; RETURN END;
		FOR i := 0 TO n - 1 DO s[i] := CHR(bodies[idx * bodyCap + i] MOD 256) END;
		s[n] := 0X
	END Body;

	PROCEDURE SendBody* (sid: INTEGER; IN data: ARRAY OF BYTE; n: INTEGER; last: BOOLEAN): BOOLEAN;
		(** DATA с учётом окон сервера (ждёт WINDOW_UPDATE); FALSE — не дождались. *)
		VAR idx, k, i, sent: INTEGER; t0: LONGINT; buf: ARRAY 16384 OF BYTE; w: LONGINT;
	BEGIN
		idx := (sid - 1) DIV 2; sent := 0; t0 := Kernel.Time();
		LOOP
			IF sent >= n THEN EXIT END;
			w := sendWin; IF sWin[idx] < w THEN w := sWin[idx] END;
			k := n - sent; IF k > 16384 THEN k := 16384 END;
			IF k > w THEN k := SHORT(w) END;
			IF rst[idx] >= 0 THEN RETURN FALSE END;		(* поток сброшен сервером: слать нечего *)
			IF k > 0 THEN
				FOR i := 0 TO k - 1 DO buf[i] := data[sent + i] END;
				IF last & (sent + k = n) THEN Frame(tData, 1, sid, buf, k) ELSE Frame(tData, 0, sid, buf, k) END;
				DEC(sendWin, k); DEC(sWin[idx], k); INC(sent, k)
			ELSE
				IF Kernel.Time() - t0 > 8000 THEN RETURN FALSE END;
				idle(2); Poll
			END
		END;
		IF (n = 0) & last THEN Frame(tData, 1, sid, buf, 0) END;
		RETURN TRUE
	END SendBody;

	PROCEDURE SetWindow* (v: INTEGER);
		(** SETTINGS_INITIAL_WINDOW_SIZE клиента (его приёмные окна потоков). *)
	BEGIN
		Settings(4, v)
	END SetWindow;

	PROCEDURE WindowUpdate* (sid, inc: INTEGER);
		VAR p: ARRAY 4 OF BYTE;
	BEGIN
		Put32(p, 0, inc); Frame(tWindow, 0, sid, p, 4)
	END WindowUpdate;

	PROCEDURE Rst* (sid, code: INTEGER);
		VAR p: ARRAY 4 OF BYTE;
	BEGIN
		Put32(p, 0, code); Frame(tRst, 0, sid, p, 4)
	END Rst;

	PROCEDURE PingAck* (v: INTEGER);
		(** PING-ACK с нагрузкой v, v+1...; нужен, когда autoPing выключен *)
		VAR p: ARRAY 8 OF BYTE; i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO p[i] := S.VAL(BYTE, v + i) END;
		Frame(tPing, 1, 0, p, 8)
	END PingAck;

	PROCEDURE PingAckLast*;
		(** PING-ACK на последний PING сервера (при выключенном autoPing) *)
	BEGIN
		Frame(tPing, 1, 0, pingData, 8)
	END PingAckLast;

	PROCEDURE PriorityUpdate* (prioritized: INTEGER; IN field: ARRAY OF SHORTCHAR);
		(** PRIORITY_UPDATE (RFC 9218, 7.1) на потоке 0 для потока prioritized *)
		VAR p: ARRAY 256 OF BYTE; n: INTEGER;
	BEGIN
		Put32(p, 0, prioritized); n := 4;
		WHILE field[n - 4] # 0X DO p[n] := S.VAL(BYTE, ORD(field[n - 4])); INC(n) END;
		Frame(16, 0, 0, p, n)
	END PriorityUpdate;

	PROCEDURE DynCount* (): INTEGER;
		(** записей в динамической таблице декодера клиента (сколько вставил кодировщик сервера) *)
	BEGIN
		RETURN dec.Count()
	END DynCount;

	PROCEDURE UntilGoaways* (n, ms: INTEGER): BOOLEAN;
		(** ждать n кадров GOAWAY *)
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (nGoaway < n) & (Kernel.Time() - t0 < ms) DO idle(2); Poll END;
		RETURN nGoaway >= n
	END UntilGoaways;

	PROCEDURE Ping* (v: INTEGER);
		VAR p: ARRAY 8 OF BYTE; i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO p[i] := S.VAL(BYTE, v + i) END;
		Frame(tPing, 0, 0, p, 8)
	END Ping;

	PROCEDURE Closed* (ms: INTEGER): BOOLEAN;
		(* сервер закрыл соединение *)
		VAR t0: LONGINT; n: INTEGER; b: ARRAY 64 OF BYTE;
	BEGIN
		t0 := Kernel.Time();
		WHILE Kernel.Time() - t0 < ms DO
			idle(2);
			cs.ReadBytes(b, 0, 64, n);
			IF (n = 0) & ~cs.IsConnected() THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Closed;

END Web_devH2Client.
