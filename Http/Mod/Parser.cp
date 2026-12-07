MODULE HttpParser; (** AUTHOR "tf/be"; PURPOSE "HTTP parsing"; *)
	(* 02.04.2003 es, additional result codes, WebDAV methods. *)
	(* 12.04.2003 es, WebDAV result codes. *)

	

	IMPORT IP := CryptoAosIP, TFLog := AosTFLog, Streams := CryptoAosStreams, Dates := CryptoAosDates, Strings := CryptoAosStrings, AO := CryptoAosCompat, BBDates := Dates;

	CONST
		HTTPPort* = 80;
		HTTPSPort* = 443;
		Continue* = 100;
		SwitchingProtocols* = 101;
		Processing* = 102;
		OK* = 200;
		Created* = 201;
		Accepted* = 202;
		NonAuthoritativeInformation* = 203;
		NoContent* = 204;
		ResetContent* = 205;
		PartialContent* = 206;
		MultiStatus* = 207;
		MultipleChoices* = 300;
		ObjectMoved* = 301;
		ObjectMovedTemporarily* = 302;
		SeeOther* = 303;
		NotModified* = 304;
		UseProxy* = 305;
		TemporaryRedirect* = 307;
		BadRequest* = 400;
		Unauthorized* = 401;
		PaymentRequired* = 402;
		Forbidden* = 403;
		NotFound* = 404;
		MethodNotAllowed* = 405;
		NotAcceptable* = 406;
		ProxyAuthenticationRequested* = 407;
		RequestTimeout* = 408;
		Conflict* = 409;
		Gone* = 410;
		LengthRequired* = 411;
		PreconditionFailed* = 412;
		RequestEntityTooLarge* = 413;
		RequestURITooLong* = 414;
		UnsupportedMediaType* = 415;
		RequestedRangeNotSatisfiable* = 416;
		ExpectationFailed* = 417;
		UnprocessableEntity* = 422;
		Locked* = 423;
		FailedDependency* = 424;
		InternalServerError* = 500;
		NotImplemented* = 501;
		BadGateway* = 502;
		ServiceUnavailable* = 503;
		GatewayTimeout* = 504;
		VersionNotSupported* = 505;
		InsufficientStorage* = 507;
		UnknownM* = 0;
		GetM* = 1;
		HeadM* = 2;
		PutM* = 3;
		PostM* = 4;
		OptionsM* = 5;
		TraceM* = 6;
		DeleteM* = 7;
		ConnectM* = 8;
		PropfindM* = 10;
		ProppatchM* = 11;
		MkcolM* = 12;
		CopyM* = 13;
		MoveM* = 14;
		LockM* = 15;
		UnlockM* = 16;
		VersionControlM* = 17;
		ReportM* = 18;
		CheckoutM* = 19;
		CheckinM* = 20;
		UncheckoutM* = 21;
		MkworkspaceM* = 22;
		UpdateM* = 23;
		LabelM* = 24;
		MergeM* = 25;
		BaselineControlM* = 26;
		MkactivityM* = 27;
		DateTimeFormat* = "www, dd mmm yyyy hh:nn:ss GMT";
		BufSize = 400H;
		TokenSize = 10H;
		MaxRequestHeaderFields* = 47 + 10;
		DocType* = '<!DOCTYPE HTML PUBLIC "-//W3C//DTD HTML 4.01 Transitional//EN">';

	TYPE
		AdditionalField* = POINTER TO EXTENSIBLE RECORD
			key*: ARRAY 64 OF SHORTCHAR;
			value*: ARRAY 1024 OF SHORTCHAR;
			next*: AdditionalField
		END;
		RequestHeader* = EXTENSIBLE RECORD
			fadr*: IP.Adr;
			fport*: AO.SIGNED32;
			method*: AO.SIGNED32;
			maj*, min*: AO.SIGNED32;
			uri*: ARRAY 4096 OF SHORTCHAR;
			host*: ARRAY 256 OF SHORTCHAR;
			referer*: ARRAY 256 OF SHORTCHAR;
			useragent*: ARRAY 256 OF SHORTCHAR;
			accept*: ARRAY 256 OF SHORTCHAR;
			transferencoding*: ARRAY 64 OF SHORTCHAR;
			additionalFields*: AdditionalField
		END;
		ResponseHeader* = EXTENSIBLE RECORD
			maj*, min*: AO.SIGNED32;
			statuscode*: AO.SIGNED32;
			reasonphrase*: ARRAY 256 OF SHORTCHAR;
			server*: ARRAY 256 OF SHORTCHAR;
			date*: ARRAY 32 OF SHORTCHAR;
			location*: ARRAY 1024 OF SHORTCHAR;
			contenttype*: ARRAY 64 OF SHORTCHAR;
			contentlength*: AO.SIZE;
			contentlocation*: ARRAY 1024 OF SHORTCHAR;
			transferencoding*: ARRAY 64 OF SHORTCHAR;
			lastmodified*: ARRAY 32 OF SHORTCHAR;
			additionalFields*: AdditionalField
		END;
		ChunkedOutStream* = POINTER TO EXTENSIBLE RECORD
			outW: Streams.Writer;
			buf: ARRAY BufSize OF SHORTCHAR;
			bufPos: AO.SIGNED32;
			chunked: BOOLEAN;
			token: ARRAY TokenSize OF SHORTCHAR;
			sender: ChunkedOutStreamSender;
		END;
		ChunkedOutStreamSender = POINTER TO RECORD(Streams.Sender)
			s: ChunkedOutStream
		END;
		ChunkedInStream* = POINTER TO EXTENSIBLE RECORD
			inR: Streams.Reader;
			remain: AO.SIGNED32;
			eof: BOOLEAN;
			chunkSize: AO.SIGNED32;
			first: BOOLEAN;
			receiver: ChunkedInStreamReceiver;
		END;
		ChunkedInStreamReceiver = POINTER TO RECORD(Streams.Receiver)
			s: ChunkedInStream
		END;
		LimitedOutStream* = POINTER TO EXTENSIBLE RECORD
			outW: Streams.Writer;
			buf: ARRAY BufSize OF SHORTCHAR;
			bufPos: AO.SIGNED32;
			remain: AO.SIGNED32;
			sender: LimitedOutStreamSender;
		END;
		LimitedOutStreamSender = POINTER TO RECORD(Streams.Sender)
			s: LimitedOutStream
		END;
		LimitedInStream* = POINTER TO EXTENSIBLE RECORD
			inR: Streams.Reader;
			remain: AO.SIZE;
			receiver: Streams.Receiver;
		END;
		LimitedInStreamReceiver = POINTER TO RECORD(Streams.Receiver)
			s: LimitedInStream
		END;

	PROCEDURE Version* (VAR h: RequestHeader; Maj, Min: AO.SIGNED32): BOOLEAN;

	BEGIN
		RETURN (h.maj > Maj) OR ((h.maj = Maj) & (h.min >= Min))
	END Version;

	PROCEDURE (SELF: ChunkedOutStream) WriteChunked, NEW;

	BEGIN
		Strings.IntToHexStr(SELF.bufPos, 8, SELF.token);
		SELF.outW.String(SELF.token);
		SELF.outW.Ln;
		SELF.outW.Bytes(SELF.buf, 0, SELF.bufPos);
		SELF.outW.Ln;
		SELF.bufPos := 0
	END WriteChunked;

	PROCEDURE (SELF: LimitedOutStream) Write, NEW;

	BEGIN
		SELF.outW.Bytes(SELF.buf, 0, SELF.bufPos);
		SELF.bufPos := 0
	END Write;

	PROCEDURE (SELF: LimitedOutStream) Sender (IN outBuf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER), NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		i := ofs;
		res := SELF.outW.res;
		WHILE (i < ofs + len) & (SELF.remain > 0) DO
			SELF.buf[SELF.bufPos] := outBuf[i];
			INC(i);
			INC(SELF.bufPos);
			DEC(SELF.remain);
			IF (SELF.bufPos = BufSize) OR (SELF.remain = 0) THEN
				SELF.Write
			END;
			IF propagate THEN
				SELF.outW.Update
			END
		END;
		IF (SELF.remain = 0) & (i < ofs + len) THEN
			res := Streams.EOF
		END
	END Sender;

	PROCEDURE (SELF: LimitedOutStreamSender) Send* (IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER);
	BEGIN
		SELF.s.Sender(buf, ofs, len, propagate, res);
	END Send;


	PROCEDURE (SELF: ChunkedOutStream) Sender (IN inBuf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER), NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		ASSERT(SELF.chunked);
		i := ofs;
		WHILE (i < ofs + len) DO
			SELF.buf[SELF.bufPos] := inBuf[i];
			INC(i);
			INC(SELF.bufPos);
			IF SELF.bufPos = BufSize THEN
				SELF.WriteChunked
			END;
			IF propagate THEN
				SELF.outW.Update
			END
		END
	END Sender;

	PROCEDURE (SELF: ChunkedOutStreamSender) Send* (IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER);
	BEGIN
		SELF.s.Sender(buf, ofs, len, propagate, res);
	END Send;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
	 (SELF: ChunkedOutStream) Init* (VAR inW: Streams.Writer; outW: Streams.Writer; VAR request: RequestHeader; VAR reply: ResponseHeader), NEW;
		VAR sender: ChunkedOutStreamSender;
	BEGIN
		SELF.outW := outW;
		SELF.chunked := Version(request, 1, 1);
		IF SELF.chunked THEN
			NEW(sender); sender.s := SELF;
			Streams.OpenWriter(inW, sender);
			AO.COPY("chunked", reply.transferencoding);
			reply.contentlength := ( - 1)
		ELSE
			inW := outW
		END
	END Init;

	PROCEDURE (SELF: ChunkedOutStream) Update*, NEW;

	BEGIN
		IF SELF.chunked THEN
			SELF.WriteChunked
		END;
		SELF.outW.Update
	END Update;

	PROCEDURE (SELF: ChunkedOutStream) Close*, NEW;

	BEGIN
		IF SELF.chunked THEN
			IF SELF.bufPos > 0 THEN
				SELF.WriteChunked
			END;
			SELF.outW.Char("0");
			SELF.outW.Ln;
			SELF.outW.Ln
		END;
		SELF.outW.Update
	END Close;

	PROCEDURE (SELF: ChunkedInStream) Receiver (VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER), NEW;
		VAR
			i: AO.SIZE;
			token: ARRAY 16 OF SHORTCHAR;
			ch: SHORTCHAR;


	BEGIN
		IF ~SELF.eof THEN
			ASSERT((size > 0) & (min <= size) & (min >= 0));
			len := 0;
			i := ofs;
			res := Streams.Ok;
			SELF.chunkSize := ( - 1);
			WHILE (SELF.chunkSize # 0) & (res = Streams.Ok) & (len < size) DO
				IF SELF.remain = 0 THEN
					IF ~SELF.first THEN
						SELF.inR.SkipLn
					END;
					SELF.first := FALSE;
					SELF.inR.Token(token);
					SELF.inR.SkipLn;
					Strings.HexStrToInt(token, SELF.chunkSize, res);
					SELF.remain := SELF.chunkSize
				END;
				WHILE (res = Streams.Ok) & (len < size) & (SELF.remain > 0) DO
					SELF.inR.Char(ch);
					res := SELF.inR.res;
					buf[i] := ch;
					INC(len);
					INC(i);
					DEC(SELF.remain)
				END
			END;
			IF SELF.chunkSize = 0 THEN
				SELF.eof := TRUE
			END
		ELSE
			res := Streams.EOF
		END
	END Receiver;

	PROCEDURE (SELF: ChunkedInStreamReceiver) Receive (VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER);
	BEGIN
		SELF.s.Receiver(buf, ofs, size, min, len, res);
	END Receive;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
	 (SELF: ChunkedInStream) Init* (VAR inR, outR: Streams.Reader), NEW;
		VAR receiver: ChunkedInStreamReceiver;
	BEGIN
		SELF.inR := inR;
		NEW(receiver); receiver.s := SELF;
		Streams.OpenReader(outR, receiver);
		SELF.eof := FALSE;
		SELF.first := TRUE
	END Init;



	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
	 (SELF: LimitedOutStream) Init* (VAR inW, outW: Streams.Writer; size: AO.SIGNED32), NEW;
		VAR sender: LimitedOutStreamSender;
	BEGIN
		SELF.outW := outW;
		SELF.remain := size;
		SELF.bufPos := 0;
		NEW(sender); sender.s := SELF;
		Streams.OpenWriter(inW, sender)
	END Init;




	PROCEDURE (SELF: LimitedOutStream) Update*, NEW;

	BEGIN
		SELF.Write;
		SELF.outW.Update
	END Update;

	PROCEDURE (SELF: LimitedOutStream) Padding* (ch: SHORTCHAR), NEW;
		VAR
			i: AO.SIGNED32;


	BEGIN
		SELF.Update;
		WHILE SELF.remain > 0 DO
			SELF.outW.Char(ch);
			DEC(SELF.remain)
		END;
		SELF.outW.Update
	END Padding;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
	 (SELF: LimitedInStream) Init* (VAR inR, outR: Streams.Reader; size: AO.SIZE), NEW;
		VAR receiver: LimitedInStreamReceiver;
	BEGIN
		SELF.inR := inR;
		SELF.remain := size;
		NEW(receiver); receiver.s := SELF;
		Streams.OpenReader(outR, receiver)
	END Init;

	PROCEDURE (SELF: LimitedInStream) Receiver (VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER), NEW;
		VAR
			l: AO.SIZE;


	BEGIN
		IF SELF.remain > 0 THEN
			ASSERT((size > 0) & (min <= size) & (min >= 0));
			res := Streams.Ok;
			l := size;
			IF l > SELF.remain THEN
				l := SELF.remain
			END;
			SELF.inR.Bytes(buf, ofs, l, len);
			DEC(SELF.remain, len)
		ELSE
			res := Streams.EOF
		END
	END Receiver;

	PROCEDURE (SELF: LimitedInStreamReceiver) Receive (VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER);
	BEGIN
		SELF.s.Receiver(buf, ofs, size, min, len, res);
	END Receive;

	PROCEDURE EOL (VAR in: Streams.Reader): BOOLEAN;

	BEGIN
		in.SkipSpaces;
		RETURN in.EOLN()
	END EOL;

	PROCEDURE GetToken (VAR in: Streams.Reader; VAR token: ARRAY OF SHORTCHAR);

	BEGIN
		in.SkipSpaces;
		in.Token(token)
	END GetToken;

	PROCEDURE GetInt (VAR i: AO.SIGNED32; IN buf: ARRAY OF SHORTCHAR; VAR x: AO.SIGNED32);
		VAR
			ch: SHORTCHAR;


	BEGIN
		x := 0;
		LOOP
			ch := buf[i];
			IF (ch < "0") OR (ch > "9") THEN
				EXIT
			END;
			x := x * 10 + (ORD(ch) - ORD("0"));
			INC(i)
		END
	END GetInt;

	PROCEDURE Match (IN buf: ARRAY OF SHORTCHAR; with: ARRAY OF SHORTCHAR; VAR i: AO.SIGNED32): BOOLEAN;
		VAR
			j: AO.SIGNED32;


	BEGIN
		j := 0;
		WHILE (j < LEN(with)) & (with[j] # 0X) & (i < LEN(buf)) & (buf[i] = with[j]) DO
			INC(i);
			INC(j)
		END;
		RETURN with[j] = 0X
	END Match;

	PROCEDURE EqualsI (IN buf: ARRAY OF SHORTCHAR; with: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR
			j: AO.SIGNED32;


	BEGIN
		j := 0;
		WHILE (with[j] # 0X) & (CAP(buf[j]) = CAP(with[j])) DO
			INC(j)
		END;
		RETURN CAP(with[j]) = CAP(buf[j])
	END EqualsI;

	PROCEDURE HasAdditionalField* (af: AdditionalField; fieldName: ARRAY OF SHORTCHAR): BOOLEAN;

	BEGIN
		WHILE (af # NIL) & (~EqualsI(af.key, fieldName)) DO
			af := af.next
		END;
		RETURN af # NIL
	END HasAdditionalField;

	PROCEDURE GetAdditionalField* (af: AdditionalField; fieldName: ARRAY OF SHORTCHAR): AdditionalField;

	BEGIN
		WHILE (af # NIL) & (~EqualsI(af.key, fieldName)) DO
			af := af.next
		END;
		RETURN af
	END GetAdditionalField;

	PROCEDURE GetAdditionalFieldValue* (af: AdditionalField; fieldName: ARRAY OF SHORTCHAR; VAR value: ARRAY OF SHORTCHAR): BOOLEAN;

	BEGIN
		WHILE (af # NIL) & (~EqualsI(af.key, fieldName)) DO
			af := af.next
		END;
		IF af # NIL THEN
			AO.COPY(af.value, value);
			RETURN TRUE
		ELSE
			RETURN FALSE
		END
	END GetAdditionalFieldValue;

	PROCEDURE GetRequestPropertyValue* (VAR header: RequestHeader; propertyName: ARRAY OF SHORTCHAR; VAR result: ARRAY OF SHORTCHAR);

	BEGIN
		IF propertyName = "#ip" THEN
			IP.AdrToStr(header.fadr, result)
		ELSIF propertyName = "#port" THEN
			Strings.IntToStr(header.fport, result)
		ELSIF propertyName = "#method" THEN
			CASE header.method OF
				GetM: AO.COPY("GET", result)
			| HeadM: AO.COPY("HEAD", result)
			| PutM: AO.COPY("PUT", result)
			| PostM: AO.COPY("POST", result)
			| OptionsM: AO.COPY("OPTIONS", result)
			ELSE
				AO.COPY("unknown", result)
			END
		ELSIF propertyName = "host" THEN
			AO.COPY(header.host, result)
		ELSIF propertyName = "referer" THEN
			AO.COPY(header.referer, result)
		ELSIF propertyName = "useragent" THEN
			AO.COPY(header.useragent, result)
		ELSIF propertyName = "accept" THEN
			AO.COPY(header.accept, result)
		ELSIF propertyName = "transferencoding" THEN
			AO.COPY(header.transferencoding, result)
		ELSE
			IF ~GetAdditionalFieldValue(header.additionalFields, propertyName, result) THEN
				AO.COPY("", result)
			END
		END
	END GetRequestPropertyValue;

	PROCEDURE SetAdditionalFieldValue* (VAR af: AdditionalField; fieldName, value: ARRAY OF SHORTCHAR);
		VAR
			a: AdditionalField;


	BEGIN
		IF (af = NIL) THEN
			NEW(a);
			af := a
		ELSE
			a := af;
			WHILE (a.next # NIL) & (a.key # fieldName) DO
				a := a.next
			END;
			IF (a.key # fieldName) THEN
				NEW(a.next);
				a := a.next
			END
		END;
		AO.COPY(fieldName, a.key);
		AO.COPY(value, a.value)
	END SetAdditionalFieldValue;

	PROCEDURE GetVersion (VAR ver: ARRAY OF SHORTCHAR; VAR maj, min: AO.SIGNED32): BOOLEAN;
		VAR
			i: AO.SIGNED32;


	BEGIN
		i := 0;
		maj := 0;
		min := 0;
		IF Match(ver, "HTTP/", i) THEN
			GetInt(i, ver, maj);
			IF ver[i] = "." THEN
				INC(i)
			END;
			GetInt(i, ver, min);
			RETURN TRUE
		ELSE
			RETURN FALSE
		END
	END GetVersion;


	PROCEDURE GetMethod* (VAR s: ARRAY OF SHORTCHAR; VAR method: AO.SIGNED32);

	BEGIN
		IF s = "GET" THEN
			method := GetM
		ELSIF s = "HEAD" THEN
			method := HeadM
		ELSIF s = "OPTIONS" THEN
			method := OptionsM
		ELSIF s = "POST" THEN
			method := PostM
		ELSIF s = "PUT" THEN
			method := PutM
		ELSIF s = "DELETE" THEN
			method := DeleteM
		ELSIF s = "TRACE" THEN
			method := TraceM
		ELSIF s = "CONNECT" THEN
			method := ConnectM
		ELSIF s = "PROPFIND" THEN
			method := PropfindM
		ELSIF s = "PROPPATCH" THEN
			method := ProppatchM
		ELSIF s = "MKCOL" THEN
			method := MkcolM
		ELSIF s = "COPY" THEN
			method := CopyM
		ELSIF s = "MOVE" THEN
			method := MoveM
		ELSIF s = "LOCK" THEN
			method := LockM
		ELSIF s = "UNLOCK" THEN
			method := UnlockM
		ELSIF s = "VERSION-CONTROL" THEN
			method := VersionControlM
		ELSIF s = "REPORT" THEN
			method := ReportM
		ELSIF s = "CHECKOUT" THEN
			method := CheckoutM
		ELSIF s = "CHECKIN" THEN
			method := CheckinM
		ELSIF s = "UNCHECKOUT" THEN
			method := UncheckoutM
		ELSIF s = "MKWORKSPACE" THEN
			method := MkworkspaceM
		ELSIF s = "UPDATE" THEN
			method := UpdateM
		ELSIF s = "LABEL" THEN
			method := LabelM
		ELSIF s = "MERGE" THEN
			method := MergeM
		ELSIF s = "BASELINE-CONTROL" THEN
			method := BaselineControlM
		ELSIF s = "MKACTIVITY" THEN
			method := MkactivityM
		ELSE
			method := UnknownM
		END
	END GetMethod;

	PROCEDURE GetMethodName* (code: AO.SIGNED32; VAR name: ARRAY OF SHORTCHAR);

	BEGIN
		CASE code OF
			GetM: AO.COPY("GET", name)
		| HeadM: AO.COPY("HEAD", name)
		| OptionsM: AO.COPY("OPTIONS", name)
		| PostM: AO.COPY("POST", name)
		| PutM: AO.COPY("PUT", name)
		| DeleteM: AO.COPY("DELETE", name)
		| TraceM: AO.COPY("TRACE", name)
		| ConnectM: AO.COPY("CONNECT", name)
		| PropfindM: AO.COPY("PROPFIND", name)
		| ProppatchM: AO.COPY("PROPPATCH", name)
		| MkcolM: AO.COPY("MKCOL", name)
		| CopyM: AO.COPY("COPY", name)
		| MoveM: AO.COPY("MOVE", name)
		| LockM: AO.COPY("LOCK", name)
		| UnlockM: AO.COPY("UNLOCK", name)
		| VersionControlM: AO.COPY("VERSION-CONTROL", name)
		| ReportM: AO.COPY("REPORT", name)
		| CheckoutM: AO.COPY("CHECKOUT", name)
		| CheckinM: AO.COPY("CHECKIN", name)
		| UncheckoutM: AO.COPY("UNCHECKOUT", name)
		| MkworkspaceM: AO.COPY("MKWORKSPACE", name)
		| UpdateM: AO.COPY("UPDATE", name)
		| LabelM: AO.COPY("LABEL", name)
		| MergeM: AO.COPY("MERGE", name)
		| BaselineControlM: AO.COPY("BASELINE-CONTROL", name)
		| MkactivityM: AO.COPY("MKACTIVITY", name)
		ELSE
			AO.COPY("UNKOWN", name)
		END
	END GetMethodName;

	PROCEDURE ParseRequestHeaderFields* (VAR in: Streams.Reader; VAR header: RequestHeader; VAR res: INTEGER);
		VAR
			s: ARRAY 32 OF SHORTCHAR;
			af: AdditionalField;
			ch: SHORTCHAR;
			i: AO.SIGNED32;


	BEGIN
		i := 0;
		header.additionalFields := NIL;
		REPEAT
			GetToken(in, s);
			Strings.TrimRight(s, ":");
			IF s = "Host" THEN
				in.Char(ch);
				in.Ln(header.host)
			ELSIF s = "Referer" THEN
				in.Char(ch);
				in.Ln(header.referer)
			ELSIF s = "User-Agent" THEN
				in.Char(ch);
				in.Ln(header.useragent)
			ELSIF s = "Accept" THEN
				in.Char(ch);
				in.Ln(header.accept)
			ELSIF s = "Transfer-Encoding" THEN
				in.Char(ch);
				in.Ln(header.transferencoding)
			ELSE
				NEW(af);
				AO.COPY(s, af.key);
				in.Char(ch);
				in.Ln(af.value);
				af.next := header.additionalFields;
				header.additionalFields := af;
				INC(i)
			END;
			IF i > MaxRequestHeaderFields - 5 THEN
				res := RequestEntityTooLarge;
				RETURN
			END
		UNTIL (in.res # Streams.Ok) OR in.EOLN();
		res := OK
	END ParseRequestHeaderFields;

	PROCEDURE ParseRequest* (VAR in: Streams.Reader; VAR header: RequestHeader; VAR res: INTEGER; log: TFLog.Log);
		VAR
			s: ARRAY 32 OF SHORTCHAR;
			af: AdditionalField;
			ch: SHORTCHAR;
			wellformed: BOOLEAN;


	BEGIN
		header.host[0] := 0X;
		GetToken(in, s);
		GetMethod(s, header.method);
		GetToken(in, header.uri);
		GetToken(in, s);
		wellformed := GetVersion(s, header.maj, header.min);
		header.host := "";
		header.referer := "";
		header.useragent := "";
		header.accept := "";
		header.transferencoding := "";
		header.additionalFields := NIL;
		IF wellformed & EOL(in) & (header.method # UnknownM) & (header.uri # "") THEN
			in.SkipLn();
			IF header.maj >= 1 THEN
				ParseRequestHeaderFields(in, header, res);
				in.SkipLn
			ELSE
				IF log # NIL THEN
					log.String("Unsupported HTTP version :");
					log.Int(header.maj, 5);
				END;
				res := VersionNotSupported
			END
		ELSE
			IF EOL(in) THEN
				in.SkipLn()
			END;
			IF log # NIL THEN

				log.String("Bad request :");
				log.Int(header.method, 5);

			END;
			res := BadRequest
		END
	END ParseRequest;



	PROCEDURE ParseReply* (VAR in: Streams.Reader; VAR header: ResponseHeader; VAR res: INTEGER; log: TFLog.Log);
		VAR
			s, sLow: ARRAY 32 OF SHORTCHAR;
			af: AdditionalField;
			i: AO.SIGNED32;
			ch: SHORTCHAR;
			wellformed: BOOLEAN;


	BEGIN
		GetToken(in, s);
		wellformed := GetVersion(s, header.maj, header.min);
		GetToken(in, s);
		i := 0;
		GetInt(i, s, header.statuscode);
		in.Ln(header.reasonphrase);
		header.server := "";
		header.date := "";
		header.contenttype := "";
		header.contentlength := ( - 1);
		header.transferencoding := "";
		header.additionalFields := NIL;
		header.contentlocation := "";
		IF header.maj >= 1 THEN
			REPEAT
				GetToken(in, s);
				Strings.TrimRight(s, ":");
				Strings.Copy(s, 0, 32, sLow);
				Strings.LowerCase(sLow);
				IF sLow = "server" THEN
					in.Char(ch);
					in.Ln(header.server)
				ELSIF sLow = "date" THEN
					in.Char(ch);
					in.Ln(header.date)
				ELSIF sLow = "location" THEN
					in.Char(ch);
					in.Ln(header.location)
				ELSIF sLow = "content-type" THEN
					in.Char(ch);
					in.Ln(header.contenttype)
				ELSIF sLow = "content-length" THEN
					in.Char(ch);
					in.Ln(s);
					Strings.StrToSize(s, header.contentlength)
				ELSIF sLow = "content-location" THEN
					in.Char(ch);
					in.Ln(header.contentlocation)
				ELSIF sLow = "transfer-encoding" THEN
					in.Char(ch);
					in.Ln(header.transferencoding)
				ELSIF sLow = "last-modified" THEN
					in.Char(ch);
					in.Ln(header.lastmodified)
				ELSE
					NEW(af);
					AO.COPY(s, af.key);
					in.Char(ch);
					in.Ln(af.value);
					af.next := header.additionalFields;
					header.additionalFields := af
				END
			UNTIL (in.res # Streams.Ok) OR in.EOLN();
			in.SkipLn();
			res := OK
		ELSE
			IF log # NIL THEN

				log.String("Unsupported HTTP version :");
				log.Int(header.maj, 5);

			END;
			res := VersionNotSupported
		END
	END ParseReply;

	PROCEDURE ModifyReply* (VAR in: Streams.Reader; VAR header: ResponseHeader; VAR res: INTEGER; log: BOOLEAN);
		VAR
			s, sLow: ARRAY 32 OF SHORTCHAR;
			af: AdditionalField;
			i: AO.SIGNED32;
			ch: SHORTCHAR;


	BEGIN
		REPEAT
			GetToken(in, s);
			Strings.TrimRight(s, ":");
			Strings.Copy(s, 0, 32, sLow);
			Strings.LowerCase(sLow);
			IF sLow = "server" THEN
				in.Char(ch);
				in.Ln(header.server)
			ELSIF sLow = "date" THEN
				in.Char(ch);
				in.Ln(header.date)
			ELSIF sLow = "location" THEN
				in.Char(ch);
				in.Ln(header.location)
			ELSIF sLow = "content-type" THEN
				in.Char(ch);
				in.Ln(header.contenttype)
			ELSIF sLow = "content-length" THEN
				in.Char(ch);
				in.Ln(s);
				Strings.StrToSize(s, header.contentlength)
			ELSIF sLow = "content-location" THEN
				in.Char(ch);
				in.Ln(header.contentlocation)
			ELSIF sLow = "transfer-encoding" THEN
				in.Char(ch);
				in.Ln(header.transferencoding)
			ELSIF sLow = "last-modified" THEN
				in.Char(ch);
				in.Ln(header.lastmodified)
			ELSE
				NEW(af);
				AO.COPY(s, af.key);
				in.Char(ch);
				in.Ln(af.value);
				af.next := header.additionalFields;
				header.additionalFields := af
			END
		UNTIL (in.res # Streams.Ok) OR in.EOLN();
		in.SkipLn();
		res := OK
	END ModifyReply;




	PROCEDURE LogRequestHeader* (log: TFLog.Log; VAR header: RequestHeader);
		VAR
			s: ARRAY 32 OF SHORTCHAR;
			x: AdditionalField;


	BEGIN

		log.String("BEGIN HTTP-Request Header information (");
		log.TimeStamp;
		log.String(")");
		log.Ln;
		log.String(" HTTP request from ");
		IP.AdrToStr(header.fadr, s);
		log.String((s));
		log.String(" : ");
		log.Int(header.fport, 5);
		log.Ln;
		log.String("Request: ");
		GetMethodName(header.method, s);
		log.String((s));
		log.String(" ");
		log.String((header.uri));
		log.Ln;
		IF header.host # "" THEN
			log.String("Host: ");
			log.String((header.host));
			log.Ln
		END;
		IF header.referer # "" THEN
			log.String("Referer: ");
			log.String((header.referer));
			log.Ln
		END;
		IF header.useragent # "" THEN
			log.String("User-Agent: ");
			log.String((header.useragent));
			log.Ln
		END;
		IF header.accept # "" THEN
			log.String("Accept: ");
			log.String((header.accept));
			log.Ln
		END;
		x := header.additionalFields;
		WHILE x # NIL DO
			log.String((x.key));
			log.String(": ");
			log.String((x.value));
			log.Ln;
			x := x.next
		END;
		log.String("END HTTP-Request Header information");
		log.Ln;
		log.Ln;

	END LogRequestHeader;
	(*TODO log*)
	PROCEDURE LogResponseHeader* (log: TFLog.Log; VAR header: ResponseHeader);
		VAR
			x: AdditionalField;


	BEGIN

		log.String("BEGIN HTTP-Reply Header information (");
		log.TimeStamp;
		log.String(")");
		log.Ln;
		log.String("Status Code: ");
		log.Int(header.statuscode, 5);
		log.String(" Reason: ");
		log.String((header.reasonphrase));
		log.Ln;
		IF header.server # "" THEN
			log.String("Server: ");
			log.String((header.server));
			log.Ln
		END;
		IF header.date # "" THEN
			log.String("Date: ");
			log.String((header.date));
			log.Ln
		END;
		IF header.location # "" THEN
			log.String("Location: ");
			log.String((header.location));
			log.Ln
		END;
		IF header.contenttype # "" THEN
			log.String("Content-Type: ");
			log.String((header.contenttype));
			log.Ln
		END;
		IF header.contentlength # 0 THEN
			log.String("Content-Length: ");
			log.Int(header.contentlength, 1);
			log.Ln
		END;
		IF header.contentlocation # "" THEN
			log.String("Content-Location: ");
			log.String((header.contentlocation));
			log.Ln
		END;
		IF header.transferencoding # "" THEN
			log.String("Transfer-Encoding: ");
			log.String((header.transferencoding));
			log.Ln
		END;
		IF header.lastmodified # "" THEN
			log.String("Last-Modified: ");
			log.String((header.lastmodified));
			log.Ln
		END;
		x := header.additionalFields;
		WHILE x # NIL DO
			log.String((x.key));
			log.String(": ");
			log.String((x.value));
			log.Ln;
			x := x.next
		END;
		log.String("END HTTP-Reply Header information");
		log.Ln;
		log.Ln;

	END LogResponseHeader;

	PROCEDURE WriteRequestLine* (s: Streams.Writer; maj, min: AO.SIGNED32; method: AO.SIGNED32; uri, host: ARRAY OF SHORTCHAR);
		VAR
			name: ARRAY 32 OF SHORTCHAR;


	BEGIN
		GetMethodName(method, name);
		IF name = "UNKNOWN" THEN
			RETURN
		ELSE
			s.String(name)
		END;
		s.String(" ");
		s.String(uri);
		s.String(" ");
		s.String("HTTP/");
		s.Int(maj, 1);
		s.String(".");
		s.Int(min, 1);
		s.Ln();
		IF host # "" THEN
			s.String("Host: ");
			s.String(host);
			s.Ln()
		END
	END WriteRequestLine;

	PROCEDURE GetReasonPhrase* (code: AO.SIGNED32; VAR phrase: ARRAY OF SHORTCHAR);

	BEGIN
		IF (code = Continue) THEN
			AO.COPY("Continue", phrase)
		ELSIF (code = SwitchingProtocols) THEN
			AO.COPY("Switching Protocols", phrase)
		ELSIF (code = Processing) THEN
			AO.COPY("Processing", phrase)
		ELSIF (code = OK) THEN
			AO.COPY("OK", phrase)
		ELSIF (code = Created) THEN
			AO.COPY("Created", phrase)
		ELSIF (code = Accepted) THEN
			AO.COPY("Accepted", phrase)
		ELSIF (code = NonAuthoritativeInformation) THEN
			AO.COPY("Non-Authoritative Information", phrase)
		ELSIF (code = NoContent) THEN
			AO.COPY("No Content", phrase)
		ELSIF (code = ResetContent) THEN
			AO.COPY("Reset Content", phrase)
		ELSIF (code = PartialContent) THEN
			AO.COPY("Partial Content", phrase)
		ELSIF (code = MultiStatus) THEN
			AO.COPY("Multi-Status", phrase)
		ELSIF (code = MultipleChoices) THEN
			AO.COPY("Multiple Choices", phrase)
		ELSIF (code = ObjectMoved) THEN
			AO.COPY("Object moved", phrase)
		ELSIF (code = ObjectMovedTemporarily) THEN
			AO.COPY("Object Moved Temporarily", phrase)
		ELSIF (code = SeeOther) THEN
			AO.COPY("See Other", phrase)
		ELSIF (code = NotModified) THEN
			AO.COPY("Not modified", phrase)
		ELSIF (code = UseProxy) THEN
			AO.COPY("Use Proxy", phrase)
		ELSIF (code = TemporaryRedirect) THEN
			AO.COPY("Temporary Redirect", phrase)
		ELSIF (code = BadRequest) THEN
			AO.COPY("Bad request", phrase)
		ELSIF (code = Unauthorized) THEN
			AO.COPY("Unauthorized", phrase)
		ELSIF (code = PaymentRequired) THEN
			AO.COPY("Payment Required", phrase)
		ELSIF (code = Forbidden) THEN
			AO.COPY("Forbidden", phrase)
		ELSIF (code = NotFound) THEN
			AO.COPY("Not found", phrase)
		ELSIF (code = MethodNotAllowed) THEN
			AO.COPY("Method Not Allowed", phrase)
		ELSIF (code = NotAcceptable) THEN
			AO.COPY("Not Acceptable", phrase)
		ELSIF (code = ProxyAuthenticationRequested) THEN
			AO.COPY("Proxy Authentication Requested", phrase)
		ELSIF (code = RequestTimeout) THEN
			AO.COPY("Request Timeout", phrase)
		ELSIF (code = Conflict) THEN
			AO.COPY("Conflict", phrase)
		ELSIF (code = Gone) THEN
			AO.COPY("Gone", phrase)
		ELSIF (code = LengthRequired) THEN
			AO.COPY("Length required", phrase)
		ELSIF (code = PreconditionFailed) THEN
			AO.COPY("Precondition failed", phrase)
		ELSIF (code = RequestEntityTooLarge) THEN
			AO.COPY("Request Entity Too Large", phrase)
		ELSIF (code = RequestURITooLong) THEN
			AO.COPY("Request URI too long", phrase)
		ELSIF (code = UnsupportedMediaType) THEN
			AO.COPY("Unsupported Media Type", phrase)
		ELSIF (code = RequestedRangeNotSatisfiable) THEN
			AO.COPY("Requested Range Not Satisfiable", phrase)
		ELSIF (code = ExpectationFailed) THEN
			AO.COPY("Expectation Failed", phrase)
		ELSIF (code = UnprocessableEntity) THEN
			AO.COPY("Unprocessable Entity", phrase)
		ELSIF (code = Locked) THEN
			AO.COPY("Locked", phrase)
		ELSIF (code = FailedDependency) THEN
			AO.COPY("Failed Dependency", phrase)
		ELSIF (code = InternalServerError) THEN
			AO.COPY("Internal server error", phrase)
		ELSIF (code = NotImplemented) THEN
			AO.COPY("Operation not implemented", phrase)
		ELSIF (code = BadGateway) THEN
			AO.COPY("Bad Gateway", phrase)
		ELSIF (code = ServiceUnavailable) THEN
			AO.COPY("Service Unavailable", phrase)
		ELSIF (code = GatewayTimeout) THEN
			AO.COPY("Gateway Timeout", phrase)
		ELSIF (code = VersionNotSupported) THEN
			AO.COPY("HTTP Version not supported", phrase)
		ELSIF (code = InsufficientStorage) THEN
			AO.COPY("Insufficient Storage", phrase)
		ELSE
			AO.COPY("Unknown Status Code", phrase)
		END
	END GetReasonPhrase;

	PROCEDURE WriteStatus* (VAR h: ResponseHeader; VAR dst: Streams.Writer);

	BEGIN
		dst.String("HTTP/");
		dst.Int(h.maj, 1);
		dst.String(".");
		dst.Int(h.min, 1);
		dst.String(" ");
		dst.Int(h.statuscode, 1);
		dst.String(" ");
		GetReasonPhrase(h.statuscode, h.reasonphrase);
		dst.String(h.reasonphrase);
		dst.Ln();
		dst.String("Server: ");
		dst.String(h.server);
		dst.Ln()
	END WriteStatus;

	PROCEDURE WriteHTMLStatus* (VAR h: ResponseHeader; dst: Streams.Writer);
		VAR
			reasonphrase: ARRAY 64 OF SHORTCHAR;


	BEGIN
		dst.String(DocType);
		dst.Ln;
		dst.String("<html><head><title>");
		dst.Int(h.statuscode, 0);
		dst.String(" - ");
		dst.String(h.reasonphrase);
		dst.String("</title></head>");
		dst.String("<body>HTTP ");
		dst.Int(h.statuscode, 0);
		dst.String(" - ");
		dst.String(h.reasonphrase);
		dst.String("<hr><address>");
		dst.String(h.server);
		dst.String("</address></body></html>");
		dst.Ln
	END WriteHTMLStatus;

	PROCEDURE SendResponseHeader* (VAR h: ResponseHeader; VAR dst: Streams.Writer);
		VAR
			s: ARRAY 32 OF SHORTCHAR;
			af: AdditionalField;


	BEGIN
		WriteStatus(h, dst);
		Dates.FormatDateTime("www, dd mmm yyyy, hh:nn:ss GMT", Dates.Now(), s);
		dst.String("Date: ");
		dst.String(s);
		dst.Ln();
		IF (h.statuscode # NotModified) THEN
			IF (h.location # "") THEN
				dst.String("Location: ");
				dst.String(h.location);
				dst.Ln()
			END;
			IF h.contenttype # "" THEN
				dst.String("Content-Type: ");
				dst.String(h.contenttype);
				dst.Ln()
			END;
			IF (h.contentlength >= 0) THEN
				dst.String("Content-Length: ");
				dst.Int(h.contentlength, 1);
				dst.Ln()
			END;
			IF (h.contentlocation # "") THEN
				dst.String("Content-Location: ");
				dst.String(h.contentlocation);
				dst.Ln()
			END;
			IF (h.transferencoding # "") THEN
				dst.String("Transfer-Encoding: ");
				dst.String(h.transferencoding);
				dst.Ln()
			END;
			IF (h.lastmodified # "") THEN
				dst.String("Last-Modified: ");
				dst.String(h.lastmodified);
				dst.Ln()
			END;
			af := h.additionalFields;
			WHILE (af # NIL) DO
				dst.String(af.key);
				dst.String(": ");
				dst.String(af.value);
				dst.Ln();
				af := af.next
			END
		END;
		dst.Ln()
	END SendResponseHeader;

	PROCEDURE SendStatusReply* (code: AO.SIGNED32; VAR request: RequestHeader; VAR reply: ResponseHeader; VAR out: Streams.Writer);
		VAR
			w: Streams.Writer;
			chunker: ChunkedOutStream;


	BEGIN
		reply.statuscode := code;
		GetReasonPhrase(code, reply.reasonphrase);
		reply.contenttype := "text/html; charset=UTF-8";
		NEW(chunker); chunker.Init(w, out, request, reply);
		SendResponseHeader(reply, out);
		WriteHTMLStatus(reply, w);
		w.Update;
		chunker.Close
	END SendStatusReply;

	PROCEDURE GetPath* (VAR url, path: ARRAY OF SHORTCHAR);
		VAR
			i, j: AO.SIGNED32;
			protocol: ARRAY 8 OF SHORTCHAR;


	BEGIN
		IF Strings.Length(url) < 7 THEN
			AO.COPY(url, path)
		ELSE
			Strings.Copy(url, 0, 7, protocol);
			Strings.UpperCase(protocol);
			i := 0;
			IF protocol = "HTTP://" THEN
				i := 7
			ELSIF protocol = "HTTPS:/" THEN
				i := 8
			END;
			IF i > 0 THEN
				WHILE (url[i] # "/") & (url[i] # 0X) DO
					INC(i)
				END;
				IF url[i] # 0X THEN
					j := 0;
					REPEAT
						path[j] := url[i];
						INC(i);
						INC(j)
					UNTIL url[i] = 0X
				ELSE
					path := "/"
				END
			ELSE
				AO.COPY(url, path)
			END
		END
	END GetPath;

	PROCEDURE SplitHTTPAdr* (url: ARRAY OF SHORTCHAR; VAR protocol, host, path: ARRAY OF SHORTCHAR; VAR port: AO.SIGNED32): BOOLEAN;
		VAR
			i, j: AO.SIGNED32;


	BEGIN
		IF (LEN(url) > 7) & (url[4] = ":") & (url[5] = "/") & (url[6] = "/") THEN
			i := 7;
			protocol := "http";
			port := HTTPPort
		ELSIF (LEN(url) > 8) & (url[5] = ":") & (url[6] = "/") & (url[7] = "/") THEN
			i := 8;
			protocol := "https";
			port := HTTPSPort
		ELSE
			RETURN FALSE
		END;
		j := 0;
		WHILE (url[i] # ":") & (url[i] # "/") & (url[i] # 0X) DO
			IF j < LEN(host) - 1 THEN
				host[j] := url[i]
			ELSE
				RETURN FALSE
			END;
			INC(i);
			INC(j);
			IF i = LEN(url) THEN
				RETURN FALSE
			END
		END;
		host[j] := 0X;
		IF url[i] = ":" THEN
			port := 0;
			INC(i);
			WHILE (i < LEN(url)) & (ORD(url[i]) >= ORD("0")) & (ORD(url[i]) <= ORD("9")) DO
				port := port * 10 + (ORD(url[i]) - ORD("0"));
				INC(i)
			END
		END;
		j := 0;
		WHILE (i < LEN(url)) & (url[i] # 0X) DO
			IF j < LEN(host) - 1 THEN
				path[j] := url[i]
			ELSE
				RETURN FALSE
			END;
			INC(i);
			INC(j);
			IF i = LEN(url) THEN
				RETURN FALSE
			END
		END;
		path[j] := 0X;
		RETURN TRUE
	END SplitHTTPAdr;

END HttpParser.