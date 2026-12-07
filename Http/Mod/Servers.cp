MODULE HttpServers;

(* A minimalistic non-blocking HTTP 1.1 server subset (https://tools.ietf.org/html/rfc2616).
non-blocking implies an inverted programming style based on a state machine, the rest are details, e.g the various format and encoding conversions.

see https://tools.ietf.org/html/rfc1945#section-6 
http://restcookbook.com/ 

2016-07-26, Josef Templ, first version
2017-12-15, Josef Templ, Response.contentLength changed to LONGINT, SetTiming refined
*)

IMPORT StringsUtf := Utf, Strings, Services, CommStreams, Files, Dates, StdLog;

CONST
	(* Response status codes: 1xx = Info; 2xx = Success; 3xx = Redirection; 4xx = Client Error; 5xx = Server Error *)
	STATUS_NO_RESPONSE* = "   "; (* Note in BB 1.7 "array-of-shortchars = named empty string " does not work *) 
	STATUS_OK* = "200";
	STATUS_Accepted* = "202";
	STATUS_NoContent* = "204";
	STATUS_PartialContent* = "206";
	STATUS_MovedPermanently* = "301";
	STATUS_NotModified* = "304";
	STATUS_BadRequest* = "400";
	STATUS_NotFound* = "404";
	STATUS_MethodNotAllowed* = "405";
	STATUS_UnsupportedMediaType* = "415";
	STATUS_InternalServerError* = "500";
	STATUS_NotImplemented* = "501";
	STATUS_HTTPversionNotSupported = "505";
	
	(* HTTP request methods *)
	METHOD_GET* = 0;
	METHOD_HEAD* = 1;
	METHOD_POST* = 2;
	METHOD_OPTIONS* = 3;
	(* the following methods are potentially unsafe; see rfc 2616 *)
	METHOD_PUT* = 4;
	METHOD_DELETE* = 5;
	METHOD_CONNECT* = 6;
	METHOD_TRACE* = 7;
	METHOD_PATCH* = 8; (* rfc 5789 *)
	
	(* default server action timing behavior *)
	DEFAULT_PERIOD* = Services.now;
	DEFAULT_TICKS* = 50;
	DEFAULT_CYCLES* = 1;
	
	INITIAL_BUF_SIZE = 1024;
	CR = 0DH; LF = 0AH; CRLF = "" + 0DX + 0AX; TAB = 09X;
	
	(* Connection states *)
	STATE_ReadHeader = 1; (* fill inBuf until empty line is detected *)
	STATE_ReadContent = 2; (* fill inBuf until request content is fully downloaded *)
	STATE_ProcessRequest = 3; (* process request until response is available *)
	STATE_WriteResponse = 4; (* send outBuf until empty *)
	
	(* well-known HTTP protocol versions *)
	HTTP_09 = "HTTP/0.9";
	HTTP_10 = "HTTP/1.0";
	HTTP_11 = "HTTP/1.1";
	
TYPE
	Server* = POINTER TO RECORD (Services.Action)
		actionPeriod, actionTicks, waitCycles: INTEGER; (* as configured in SetTiming *)
		listener: CommStreams.Listener; (* not NIL means started *)
		connections: Connection; (* the currently served connections *)
		servlets: Servlet; (* the registered servlets: last registered servlet first *)
		running: BOOLEAN; (* for suspending/resuming the background action *)
		cycleCnt: INTEGER; (* the counter for the busy waiting *)
		accessLog: Logger; (* access-log buffer with periodic transfer to file, may be NIL *)
	END;
	
	Servlet* = POINTER TO ABSTRACT RECORD
		next: Servlet;
		uriPrefix-: String;
		methods-: SET;
	END;
	
	SentinelServlet* = POINTER TO RECORD (Servlet) END; (* for error reporting if no other servlet found *)

	EchoServlet* = POINTER TO RECORD (Servlet) END; (* for testing of http requests *)
	
	Request* = POINTER TO RECORD
		con: Connection; (* parent *)
		protocol: HttpProtocol; (* expresses the client capabilities *)
		method-: BYTE; (* one of METHOD_XXX *)
		absPath-: String; (* absolute path as specified in request URI, decoded, never NIL *)
		path-: String; (* relative path to related servlet URI prefix, never NIL *)
		params-: Param; (* NIL if none *)
		headerFields-: HeaderField; (* NIL if none; also contans distinguished header fields *)
		contentLength-: INTEGER; (* distinguished header field *)
		contentEncoding-: SString; (* distinguished header field; currently we support only identity *)
		contentType-: SString; (* distinguished header field; mime type and charset, lower case *)
		content-: SString;
		connection: SString; (* distinguished header field: empty or 'close' or 'keep-alive', lower case *)
		headerLength: INTEGER; (* number of header bytes in the input buffer *)
		rawURI: SString; (* only for EchoServlet *)
		rawHeader: SString; (* only for EchoServlet *)
	END;
	
	Response* = POINTER TO RECORD
		con: Connection; (* parent *)
		status-: ARRAY 4 OF SHORTCHAR; (* http response status, e.g "200" for OK; signals response available *)
		reason-: ARRAY 30 OF SHORTCHAR; (* e.g. "OK" for status "200" *)
		headerFields-: HeaderField; (* Content-Type and Content-Length are separate fields *)
		contentLength*: LONGINT; (* distinguished header field *)
		contentType*: ARRAY 40 OF SHORTCHAR; (* distinguished header field; mime type and charset *)
		content*: Content; (* response contents, may be NIL *)
		continuation*: Continuation; (* servlet specific; preserved until request is fully processed *)
		partSize*: INTEGER; (* used for partial responses; -1 means no partial response *)
		headerTransmitted: BOOLEAN; (* used for partial responses; transmit header only once *)
		streaming: BOOLEAN; (* streaming response without Content-Length, e.g. SSE; set via SetContentStream *)
	END;

	HeaderField* = POINTER TO RECORD
		next-: HeaderField;
		key-: ARRAY 52 OF SHORTCHAR; (* in lower case *)
		val-: SString;
	END;
	
	Param* = POINTER TO RECORD
		next-: Param;
		key-: ARRAY 58 OF CHAR;
		val-: String;
	END;
	
	Continuation* = POINTER TO ABSTRACT RECORD END; (* to be extended by servlets *)
	
	String* = POINTER TO ARRAY OF CHAR;
	
	SString* = POINTER TO ARRAY OF SHORTCHAR;
	
	Content* = POINTER TO ARRAY OF BYTE;
	
	Buffer = RECORD
		data: POINTER TO ARRAY OF BYTE;
		readPos, writePos: INTEGER;
	END;
	
	HttpProtocol = ARRAY 12 OF SHORTCHAR;
	
	Connection = POINTER TO RECORD
		id: INTEGER; (* for logging/debugging only *)
		server: Server; (* parent *)
		next: Connection;
		state: INTEGER;
		stream: CommStreams.Stream;
		inBuf, outBuf: Buffer;
		servlet: Servlet; (* ProcessRequest state *)
		request: Request; (* ProcessRequest state *)
		response: Response; (* ProcessRequest state *)
		trapped: BOOLEAN; (* for detecting a TRAP while  processing this connection *)
	END;

	Logger* = POINTER TO EXTENSIBLE RECORD (Services.Action)
		running-: BOOLEAN; (* state of periodic action *)
		path-: Files.Name; (* = loc "/" + name; for error logging *)
		wr-: Files.Writer; (* data buffered in wr is moved periodically to log file *)
		loc: Files.Locator; (* log file dir *)
		name: Files.Name; (* log file name *)
		stop: BOOLEAN; (* stop cmd pending, must be executed only once *)
	END;
	
	AccessLogger = POINTER TO RECORD (Logger) END; (* logger for standard access-log *)

	MethodName = ARRAY 10 OF CHAR;
	
	STokenizer* = RECORD
		fieldVal: SString;
		separator, (* separator between key and value or 0X if no pairs*)
		delimiter: SHORTCHAR; (* delimiter of key/value pairs or values if no pairs *)
		pos: INTEGER; (* index of next character in fieldVal to process *)
	END;

VAR
	log_URI*, log_ERROR*, log_VERBOSE*, log_CON*: BOOLEAN;
	emptySString: SString; emptyString, int1, int2, bool1: String; (* reused string objects; mainly for logging *)
	nofConnections: INTEGER;

PROCEDURE (this: Servlet) HandleRequest* (request: Request; response: Response), NEW, ABSTRACT;

PROCEDURE (this: Continuation) Proceed* (request: Request; response: Response), NEW, ABSTRACT;

PROCEDURE^ Proceed(con: Connection; state: INTEGER);
PROCEDURE^ (this: Logger) WriteLine*(IN text: ARRAY OF SHORTCHAR), NEW;
PROCEDURE^ (this: Request) GetMethodName* (): String, NEW;

PROCEDURE LogLn(cond: BOOLEAN; IN line: ARRAY OF CHAR);
BEGIN IF cond THEN StdLog.String(line); StdLog.Ln END
END LogLn;

PROCEDURE Int1(x: INTEGER): String;
BEGIN Strings.IntToString(x, int1); RETURN int1
END Int1;

PROCEDURE Int2(x: LONGINT): String;
BEGIN Strings.IntToString(x, int2); RETURN int2
END Int2;

PROCEDURE Bool1(x: BOOLEAN): String;
BEGIN IF x THEN bool1^ := "TRUE" ELSE bool1^ := "FALSE" END; RETURN bool1
END Bool1;

PROCEDURE NewString* (IN s: ARRAY OF CHAR): String;
	VAR p: String;
BEGIN IF s # "" THEN NEW(p, LEN(s$) + 1); p^ := s$; RETURN p ELSE RETURN emptyString END
END NewString;

PROCEDURE NewSString* (IN s: ARRAY OF SHORTCHAR): SString;
	VAR p: SString;
BEGIN IF s # "" THEN NEW(p, LEN(s$) + 1); p^ := s$; RETURN p ELSE RETURN emptySString END
END NewSString;

PROCEDURE NewSStringFromBytes* (IN data: ARRAY OF BYTE; start, len: INTEGER): SString;
	VAR s: SString; i: INTEGER;
BEGIN NEW(s, len + 1); s[len] := 0X;
	FOR i := 0 TO len - 1 DO s[i] := SHORT(CHR(data[start + i])) END;
	RETURN s
END NewSStringFromBytes;

PROCEDURE ToLowerS(VAR s: ARRAY OF SHORTCHAR);
	VAR ch: SHORTCHAR; i: INTEGER;
BEGIN i := 0; ch := s[0];
	WHILE ch # 0X DO
		IF (ch >= "A") & (ch <= "Z") THEN s[i] := SHORT(CHR(ORD(ch) + 32)) END;
		INC(i); ch := s[i]
	END
END ToLowerS;

PROCEDURE HtmlEncode* (IN txt: ARRAY OF CHAR): SString;
	VAR n, s: ARRAY 10 OF CHAR; ch: CHAR; h: SString; i, j, k: INTEGER;
BEGIN
	NEW(h, LEN(txt$) * 6 + 1);
	ch := txt[0]; i := 0; j := 0;
	WHILE ch # 0X DO
		CASE ch OF
		| 22X: s := "&quot;"
		| 26X: s := "&amp;"
		| 27X: s := "&apos;"
		| 3CX: s := "&lt;"
		| 3EX: s := "&gt;"
		ELSE
			IF ORD(ch) <= 127 THEN s[0] := ch; s[1] := 0X
			ELSE Strings.IntToString(ORD(ch), n); s := "&#" + n +";" (* plain Ascii avoids any encoding/charset issues *)
			END
		END;
		FOR k := 0 TO LEN(s$) - 1 DO h[j] := SHORT(s[k]); INC(j) END;
		INC(i); ch := txt[i]
	END ;
	h[j] := 0X;
	RETURN h
END HtmlEncode;

(* rfc3986, utf-8 encoding assumed *)
PROCEDURE URLEncode* (IN txt: ARRAY OF CHAR): SString;
	VAR ch: CHAR; i, j, k, res: INTEGER;
		h: SString; s: ARRAY 4 OF CHAR; u: ARRAY 10 OF SHORTCHAR;
BEGIN
	NEW(h, LEN(txt$) * 3 + 1);
	ch := txt[0]; i := 0; j := 0;
	WHILE ch # 0X DO
		CASE ch OF
		| "a".."z", "A".."Z", "0".."9", ".", "-", "~", "_": h[j] := SHORT(ch); INC(j)
		ELSE
			IF ch > 07FX THEN s[0] := ch; s[1] := 0X; StringsUtf.StringToUtf8(s, u, res)
			ELSE u[0] := SHORT(ch); u[1] := 0X
			END;
			k := 0; ch := u[0]; 
			WHILE ch # 0X DO
				h[j] := "%"; INC(j);
				Strings.IntToStringForm(ORD(ch), Strings.hexadecimal, 2, "0", FALSE, s);
				h[j] := SHORT(s[0]); INC(j);
				h[j] := SHORT(s[1]); INC(j);
				INC(k); ch := u[k]
			END
		END;
		INC(i); ch := txt[i]
	END ;
	h[j] := 0X;
	RETURN h
END URLEncode;

PROCEDURE (VAR this: STokenizer) Connect*(fieldVal: SString; separator, delimiter: SHORTCHAR), NEW;
BEGIN
	ASSERT(delimiter # 0X, 20);
	this.fieldVal := fieldVal; this.separator := separator; this.delimiter := delimiter; this.pos := 0;
END Connect;

PROCEDURE (VAR this: STokenizer) EOT*(): BOOLEAN, NEW;
BEGIN
	RETURN this.fieldVal[this.pos] = 0X
END EOT;

PROCEDURE (VAR this: STokenizer) NextToken*(VAR val: ARRAY OF SHORTCHAR), NEW;
	VAR ch: SHORTCHAR; i, pos: INTEGER;
BEGIN
	i := 0; pos := this.pos; ch := this.fieldVal[pos];
	WHILE ch = " " DO INC(pos); ch := this.fieldVal[pos] END;
	WHILE (ch # this.delimiter) & (ch # 0X) DO val[i] := ch; INC(i); INC(pos); ch := this.fieldVal[pos] END;
	val[i] := 0X;
	IF ch # 0X THEN this.pos := pos + 1 ELSE this.pos := pos END;
END NextToken;

PROCEDURE (VAR this: STokenizer) NextPair*(VAR key, val: ARRAY OF SHORTCHAR), NEW;
	VAR ch: SHORTCHAR; i, pos: INTEGER;
BEGIN
	i := 0; pos := this.pos; ch := this.fieldVal[pos];
	WHILE ch = " " DO INC(pos); ch := this.fieldVal[pos] END;
	WHILE (ch # this.separator) & (ch # this.delimiter) & (ch # 0X) DO
		key[i] := ch; INC(i); INC(pos); ch := this.fieldVal[pos]
	END;
	key[i] := 0X; i := 0;
	IF ch # 0X THEN INC(pos); ch := this.fieldVal[pos] END;
	WHILE (ch # this.delimiter) & (ch # 0X) DO val[i] := ch; INC(i); INC(pos); ch := this.fieldVal[pos] END;
	val[i] := 0X;
	IF ch # 0X THEN this.pos := pos + 1 ELSE this.pos := pos END;
END NextPair;

PROCEDURE (VAR this: STokenizer) Skip*(nofChars: INTEGER), NEW;
BEGIN
	IF LEN(this.fieldVal$) >= nofChars THEN INC(this.pos, nofChars)
	ELSE this.pos := LEN(this.fieldVal$)
	END
END Skip;

PROCEDURE InitBuffer(OUT buffer: Buffer);
BEGIN NEW(buffer.data, INITIAL_BUF_SIZE); buffer.readPos := 0; buffer.writePos := 0
END InitBuffer;

PROCEDURE ExpandBuffer(VAR buffer: Buffer);
	VAR newData, oldData: POINTER TO ARRAY OF BYTE; i: INTEGER;
BEGIN oldData := buffer.data;
	NEW(newData, LEN(oldData) * 2);
	FOR i := 0 TO LEN(oldData) - 1 DO newData[i] := oldData[i] END;
	buffer.data := newData
END ExpandBuffer;

PROCEDURE ResetRequest(VAR request: Request);
BEGIN
	request.protocol := "";
	request.method := -1;
	request.absPath := emptyString;
	request.path := NIL;
	request.params := NIL;
	request.headerFields := NIL;
	request.contentLength := 0;
	request.contentEncoding := NIL;
	request.contentType := NIL;
	request.content := emptySString;
	request.connection := emptySString;
	request.rawURI := NIL;
	request.rawHeader := NIL;
	request.headerLength := 0;
END ResetRequest;

PROCEDURE ResetResponse(VAR response: Response);
BEGIN
	response.status := STATUS_NO_RESPONSE;
	response.reason := "";
	response.headerFields := NIL;
	response.contentLength := 0;
	response.contentType := "";
	response.content := NIL;
	response.continuation := NIL;
	response.partSize := -1;
	response.headerTransmitted := FALSE;
	response.streaming := FALSE;
END ResetResponse;

PROCEDURE ResetConnection(con: Connection);
BEGIN
	ResetRequest(con.request);
	ResetResponse(con.response);
	con.state := STATE_ReadHeader
END ResetConnection;

PROCEDURE NewConnection(server: Server; stream: CommStreams.Stream): Connection;
	VAR con: Connection;
BEGIN
	NEW(con); NEW(con.request); NEW(con.response);
	con.id := nofConnections; INC(nofConnections); (* for debugging only *)
	con.server := server; con.stream := stream; 
	con.request.con := con; con.response.con := con;
	InitBuffer(con.inBuf); InitBuffer(con.outBuf);
	ResetConnection(con);
	con.next := server.connections; server.connections := con;
	RETURN con
END NewConnection;

PROCEDURE FindHeaderEnd(VAR buf: Buffer): INTEGER;
	VAR pos: INTEGER;
BEGIN pos := buf.readPos;
	WHILE pos + 3 < buf.writePos DO
		IF (buf.data[pos] = CR) & (buf.data[pos + 1] = LF) 
		& (buf.data[pos + 2] = CR) & (buf.data[pos+ 3]  = LF) THEN
			buf.readPos := pos + 4;
			RETURN buf.readPos 
		END;
		INC(pos)
	END;
	RETURN -1
END FindHeaderEnd;

PROCEDURE Hex(ch: CHAR): INTEGER;
BEGIN
	CASE ch OF
	| "0".."9": RETURN ORD(ch) - ORD("0")
	| "a".."f": RETURN ORD(ch) - (ORD("a") - 10)
	| "A".."F": RETURN ORD(ch) - (ORD("A") - 10)
	ELSE RETURN -1 (* error *)
	END
END Hex;

(* rfc3986, utf-8 encoding assumed *)
PROCEDURE URLDecode(IN encoded: ARRAY OF SHORTCHAR; start, len: INTEGER; 
										VAR errMsg: ARRAY OF SHORTCHAR): String;
	VAR decoded: String; i, j, h1, h2, res: INTEGER; ch: CHAR;
BEGIN
	NEW(decoded, len + 1); FOR i := 0 TO len - 1 DO decoded[i] := encoded[start + i] END; decoded[i] := 0X; (* copy *)
	i := 0; j := 0; ch := decoded[0];
	WHILE i < len DO
		IF ch = "%" THEN
			INC(i); h1 := Hex(decoded[i]);
			IF h1 >= 0 THEN INC(i); h2 := Hex(decoded[i]) ELSE h2 := -1 END;
			IF h2 < 0 THEN decoded[j] := 0X; errMsg := "invalid hex number"; RETURN decoded
			END;
			decoded[j] := SHORT(CHR(h1 * 16 + h2))
		ELSIF ch = "+" THEN decoded[j] := " "
		ELSE decoded[j] := ch
		END;
		INC(i); INC(j); ch := decoded[i]
	END ;
	decoded[j] := 0X;
	StringsUtf.Utf8ToString(SHORT(decoded$), decoded, res);
	IF res # 0 THEN errMsg := "cannot UTF-8 decode URI" END;
	RETURN decoded
END URLDecode;

PROCEDURE ParseURI(con: Connection; IN encodedURI: ARRAY OF SHORTCHAR; 
									VAR errMsg: ARRAY OF SHORTCHAR);
	VAR len, i: INTEGER; ch: SHORTCHAR; key, val: String; param: Param;
BEGIN
	len := LEN(encodedURI$); i := len -1; ch := encodedURI[i];
	WHILE (i >= 0) & (errMsg = "") DO (* search backwards; params are then in the right order *)
		CASE ch OF
		| "=": val := URLDecode(encodedURI, i + 1, len - i - 1, errMsg); len := i
		| "&": key := URLDecode(encodedURI, i + 1, len - i - 1, errMsg); len := i;
				NEW(param); param.next := con.request.params; con.request.params := param; 
				param.key := SHORT(key$); param.val := val; val := NIL
		| "?": key := URLDecode(encodedURI, i + 1, len - i - 1, errMsg); len := i;
				NEW(param); param.next := con.request.params; con.request.params := param; 
				param.key := SHORT(key$); param.val := val; val := NIL
		| "/": con.request.absPath := URLDecode(encodedURI, 0, len, errMsg); RETURN
		| "+": ch := " "
		ELSE 
		END;
		DEC(i);
		IF i >= 0 THEN ch := encodedURI[i]
		ELSIF val # NIL THEN (* query in POST content does not have a ? at the beginning *)
			key := URLDecode(encodedURI, i + 1, len - i - 1, errMsg);
			NEW(param); param.next := con.request.params; con.request.params := param; 
			param.key := SHORT(key$); param.val := val
		END
	END
END ParseURI;

PROCEDURE ScanToken(VAR buf: Buffer; VAR pos: INTEGER; OUT token: ARRAY OF SHORTCHAR; 
							OUT truncated: BOOLEAN);
	VAR ch: SHORTCHAR; i: INTEGER;
BEGIN
	i := 0; ch := SHORT(CHR(buf.data[pos])); truncated := FALSE;
	WHILE ch > " " DO
		IF i < LEN(token) - 1 THEN token[i] := ch; INC(i) ELSE truncated := TRUE END;
		INC(pos); ch := SHORT(CHR(buf.data[pos]))
	END;
	WHILE ch = " " DO INC(pos); ch := SHORT(CHR(buf.data[pos])) END;
	token[i] := 0X
END ScanToken;

PROCEDURE ScanCRLF(VAR buf: Buffer; VAR pos: INTEGER; VAR errMsg: ARRAY OF SHORTCHAR);
BEGIN
	WHILE pos + 1 < buf.readPos DO
		IF (buf.data[pos] = CR) & (buf.data[pos + 1] = LF) THEN INC(pos, 2); RETURN END;
		INC(pos)
	END;
	errMsg := "missing CRLF"
END ScanCRLF;

PROCEDURE GetUTCDateTime(OUT date, time: ARRAY OF CHAR);
	VAR d: Dates.Date; t: Dates.Time; year, month, day, hour, minute, second: ARRAY 5 OF CHAR;
BEGIN
	Dates.GetUTCDateTime(d, t);
	Strings.IntToString(d.year, year);
	Strings.IntToStringForm(d.month, Strings.decimal, 2, "0", FALSE, month);
	Strings.IntToStringForm(d.day, Strings.decimal, 2, "0", FALSE, day);
	date := year + "-" + month + "-" + day;
	Strings.IntToStringForm(t.hour, Strings.decimal, 2, "0", FALSE, hour);
	Strings.IntToStringForm(t.minute, Strings.decimal, 2, "0", FALSE, minute);
	Strings.IntToStringForm(t.second, Strings.decimal, 2, "0", FALSE, second);
	time := hour + ":" + minute + ":" + second
END GetUTCDateTime;

PROCEDURE ScanURI(con: Connection; VAR pos: INTEGER; VAR errMsg: ARRAY OF SHORTCHAR);
	VAR encodedURI: ARRAY 10000 OF SHORTCHAR; truncated: BOOLEAN; mname: String;
		date, time: ARRAY 32 OF CHAR;
BEGIN
	ScanToken(con.inBuf, pos, encodedURI, truncated);
	IF (con.server.accessLog # NIL) OR log_URI THEN
		mname := con.request.GetMethodName();
		GetUTCDateTime(date, time);
		IF con.server.accessLog # NIL THEN
			con.server.accessLog.WriteLine(
				SHORT(date + TAB + time + TAB + con.stream.RemoteAdr() + TAB + mname)
				+ TAB + encodedURI)
		END;
		IF log_URI THEN 
			LogLn(TRUE, date + " " + time + " " + con.stream.RemoteAdr() + ", " + mname + " " + encodedURI$)
		END;
	END;
	con.request.rawURI := NewSString(encodedURI);
	IF truncated THEN errMsg := "URI too long" END;
	ParseURI(con, encodedURI, errMsg)
END ScanURI;

PROCEDURE FindHeaderField(first: HeaderField; IN key: ARRAY OF SHORTCHAR; VAR fld, last: HeaderField);
	VAR f, p: HeaderField;
BEGIN f := first; p := NIL;
	WHILE (f # NIL) & (f.key # key) DO p := f; f := f.next END;
	fld := f; last := p
END FindHeaderField;

PROCEDURE (this: Request) GetParam*(IN key: ARRAY OF CHAR): String, NEW;
	VAR param: Param;
BEGIN param := this.params;
	WHILE (param # NIL) & (param.key # key) DO param := param.next END;
	IF param # NIL THEN RETURN param.val ELSE RETURN NIL END
END GetParam;

PROCEDURE (this: Request) GetField* (IN key: ARRAY OF SHORTCHAR): SString, NEW;
	VAR fld, last: HeaderField;
BEGIN FindHeaderField(this.headerFields, key, fld, last);
	IF fld # NIL THEN RETURN fld.val ELSE RETURN NIL END
END GetField;

PROCEDURE (this: Request) GetRemoteAdr* (): CommStreams.Adr, NEW;
BEGIN RETURN this.con.stream.RemoteAdr()
END GetRemoteAdr;

PROCEDURE (this: Request) GetMethodName* (): String, NEW;
	VAR name: MethodName;
BEGIN
	CASE this.method OF
	| METHOD_GET: name := "GET"
	| METHOD_HEAD: name := "HEAD"
	| METHOD_POST: name := "POST"
	| METHOD_OPTIONS: name := "OPTIONS"
	| METHOD_PUT: name := "PUT"
	| METHOD_DELETE: name := "DELETE"
	| METHOD_CONNECT: name := "CONNECT"
	| METHOD_TRACE: name := "TRACE"
	| METHOD_PATCH: name := "PATCH"
	END;
	RETURN NewString(name)
END GetMethodName;

PROCEDURE LogHeaderFields*(headerFields: HeaderField); (* may be useful for servlet debugging *)
	VAR fld: HeaderField;
BEGIN fld := headerFields;
	LogLn(log_CON, "LogHeaderFields; key=value");
	WHILE fld # NIL DO
		LogLn(log_CON, "      " + fld.key + "=" + fld.val);
		fld := fld.next
	END
END LogHeaderFields;

PROCEDURE ScanHeaderField(VAR con: Connection; VAR pos: INTEGER;
												VAR errMsg: ARRAY OF SHORTCHAR);
	VAR fld, old, last: HeaderField; ch: SHORTCHAR; start, i, res: INTEGER;
BEGIN
	NEW(fld); start := SHORT(pos); ch := SHORT(CHR(con.inBuf.data[pos])); i := 0;
	WHILE (ch # ":") & (ch > " ") DO
		IF i < LEN(fld.key) - 1 THEN fld.key[i] := SHORT(Strings.Lower(ch)); INC(i) 
		ELSIF errMsg = "" THEN errMsg := "key too long at header position " + SHORT(Int1(pos)^)
		END;
		INC(pos); ch := SHORT(CHR(con.inBuf.data[pos]))
	END;
	fld.key[i] := 0X;
	IF ch = ":" THEN INC(pos); ch := SHORT(CHR(con.inBuf.data[pos]));
		WHILE ch = " " DO INC(pos); ch := SHORT(CHR(con.inBuf.data[pos])) END;
		start := pos;
		WHILE ch >= " " DO INC(pos); ch := SHORT(CHR(con.inBuf.data[pos])) END;
		FindHeaderField(con.request.headerFields, fld.key, old, last);
		IF old # NIL THEN fld := old
		ELSIF last = NIL THEN con.request.headerFields := fld ELSE last.next := fld
		END;
		IF fld.val = NIL THEN fld.val := NewSStringFromBytes(con.inBuf.data, start, pos - start)
		ELSE fld.val := NewSString(fld.val + "," + NewSStringFromBytes(con.inBuf.data, start, pos - start))
		END;
		IF fld.key[0] = "c" THEN
			IF fld.key = "connection" THEN
				ToLowerS(fld.val); con.request.connection := fld.val
			ELSIF fld.key = "content-type" THEN 
				ToLowerS(fld.val); con.request.contentType := fld.val
			ELSIF fld.key = "content-length" THEN
				Strings.StringToInt(fld.val$, con.request.contentLength, res);
				IF (errMsg = "") & (con.request.contentLength < 0) THEN errMsg := "negative content length: " + fld.val END
			ELSIF fld.key = "content-encoding" THEN
				ToLowerS(fld.val); con.request.contentEncoding := fld.val
			END
		END;
		ScanCRLF(con.inBuf, pos, errMsg)
	ELSE errMsg := "missing ':' at header position " + SHORT(Int1(pos)^)
	END;
END ScanHeaderField;

PROCEDURE ScanHeaderFields(con: Connection; pos: INTEGER; VAR errMsg: ARRAY OF SHORTCHAR);
BEGIN
	WHILE SHORT(CHR(con.inBuf.data[pos])) >= " " DO
		ScanHeaderField(con, pos, errMsg);
	END;
	IF log_CON THEN LogHeaderFields(con.request.headerFields) END
END ScanHeaderFields;

PROCEDURE StartsWith(IN s, pat: ARRAY OF CHAR): BOOLEAN;
	VAR i: INTEGER; ch: CHAR;
BEGIN i := 0; ch := pat[0];
	WHILE (ch # 0X) & (s[i] = ch) DO INC(i); ch := pat[i] END;
	RETURN ch = 0X
END StartsWith;

PROCEDURE FindServlet(server: Server; IN uri: ARRAY OF CHAR): Servlet;
	VAR servlet: Servlet;
BEGIN servlet := server.servlets;
	WHILE servlet # NIL DO
		IF StartsWith(uri, servlet.uriPrefix) THEN RETURN servlet END;
		servlet := servlet.next
	END;
	RETURN NIL
END FindServlet;

PROCEDURE BufferResponse(con: Connection; IN text: ARRAY OF SHORTCHAR);
	VAR i: INTEGER; ch: SHORTCHAR;
BEGIN i := 0; ch := text[0];
	WHILE ch # 0X DO
		IF con.outBuf.writePos = LEN(con.outBuf.data) THEN ExpandBuffer(con.outBuf) END;
		con.outBuf.data[con.outBuf.writePos] := SHORT(ORD(ch));
		INC(con.outBuf.writePos);
		INC(i); ch := text[i]
	END
END BufferResponse;

PROCEDURE BufferResponseBody(con: Connection);
	VAR len, i: LONGINT;
BEGIN
	IF con.response.partSize >= 0 THEN len := con.response.partSize
	ELSIF con.response.content = NIL THEN len := 0 (* no partial response yet, tolerated *)
	ELSE len := con.response.contentLength
	END;
	FOR i := 0 TO len - 1 DO
		IF con.outBuf.writePos = LEN(con.outBuf.data) THEN ExpandBuffer(con.outBuf) END;
		con.outBuf.data[con.outBuf.writePos] := con.response.content[i];
		INC(con.outBuf.writePos)
	END
END BufferResponseBody;

PROCEDURE RemoveConnection(con: Connection);
	VAR s: Server; p: Connection;
BEGIN
	con.stream.Close; s := con.server; p := s.connections;
	IF con = p THEN s.connections := con.next
	ELSE
		WHILE con # p.next DO p := p.next END;
		p.next := con.next
	END;
	LogLn(log_CON, "RemoveConnection, id=" + Int1(con.id))
END RemoveConnection;

PROCEDURE CloseOrReuseConnection(con: Connection);
	VAR i: INTEGER;
BEGIN
	IF (con.request.protocol = HTTP_09)
	OR (con.request.protocol = HTTP_10) & ~(con.request.connection^ = "keep-alive")
	OR (con.request.connection^ = "close") THEN
		RemoveConnection(con)
	ELSE (* reuse *)
		con.outBuf.readPos := 0; con.outBuf.writePos := 0;
		(* if the next request is already in the input buffer (rare case) shift it to the beginning of the buffer *)
		FOR i := 0 TO con.inBuf.writePos - con.inBuf.readPos - 1 DO
			con.inBuf.data[i] := con.inBuf.data[con.inBuf.readPos + i]
		END;
		con.inBuf.readPos := 0; con.inBuf.writePos := i;
		(* TODO think about shrinking large buffers *)
		ResetConnection(con);
		LogLn(log_CON, "connection reused for next request, id=" + Int1(con.id))
	END
END CloseOrReuseConnection;

PROCEDURE WriteResponse(con: Connection);
	VAR bytesToWrite, bytesWritten: INTEGER;
BEGIN
	bytesToWrite := con.outBuf.writePos - con.outBuf.readPos;
	IF bytesToWrite > 0 THEN
		con.stream.WriteBytes(con.outBuf.data, con.outBuf.readPos, bytesToWrite, bytesWritten);
		IF bytesWritten > 0 THEN
			INC(con.outBuf.readPos, bytesWritten);
			con.server.cycleCnt := 0
		END ;
		LogLn(log_CON, "WriteResponse bytesWritten=" + Int1(bytesWritten))
	ELSE bytesWritten := 0
	END ;
	IF bytesWritten = bytesToWrite THEN
		IF con.response.continuation # NIL THEN
			con.outBuf.readPos := 0; con.outBuf.writePos := 0;
			con.state := STATE_ProcessRequest
		ELSE CloseOrReuseConnection(con)
		END
	END
END WriteResponse;

PROCEDURE (this: Response) SetField* (IN key, value: ARRAY OF SHORTCHAR), NEW;
	VAR fld: HeaderField;
BEGIN NEW(fld); fld.key := key$; fld.val := NewSString(value);
	fld.next := this.headerFields; this.headerFields := fld
END SetField;

PROCEDURE (this: Response) GetField* (IN key: ARRAY OF SHORTCHAR): SString, NEW;
	VAR fld, last: HeaderField;
BEGIN FindHeaderField(this.headerFields, key, fld, last);
	IF fld # NIL THEN RETURN fld.val ELSE RETURN NIL END
END GetField;

PROCEDURE (this: Response) SetAllowField(methods: SET), NEW;
	VAR str: ARRAY 100 OF SHORTCHAR;
BEGIN str := "";
	IF METHOD_GET IN methods THEN str := str + "GET, " END;
	IF METHOD_HEAD IN methods THEN str := str + "HEAD, " END;
	IF METHOD_POST IN methods THEN str := str + "POST, " END;
	IF METHOD_OPTIONS IN methods THEN str := str + "OPTIONS, " END;
	IF METHOD_PUT IN methods THEN str := str + "PUT, " END;
	IF METHOD_DELETE IN methods THEN str := str + "DELETE, " END;
	IF METHOD_CONNECT IN methods THEN str := str + "CONNECT, " END;
	IF METHOD_TRACE IN methods THEN str := str + "TRACE, " END;
	IF METHOD_PATCH IN methods THEN str := str + "PATCH, " END;
	IF str # "" THEN str[LEN(str$) - 2] := 0X END;
	this.SetField("Allow", str)
END SetAllowField;

PROCEDURE(this: Response) SetStatus*(IN status, reason: ARRAY OF SHORTCHAR), NEW;
BEGIN this.status := status$; this.reason := reason$
END SetStatus;

PROCEDURE(this: Response) SetStatusOK*(), NEW;
BEGIN this.SetStatus(STATUS_OK, "OK")
END SetStatusOK;

PROCEDURE(this: Response) SetContent*(content: Content; contentLength: LONGINT;
																IN contentType: ARRAY OF SHORTCHAR), NEW;
BEGIN
	this.content := content; this.contentLength := contentLength; this.contentType := contentType$
END SetContent;

PROCEDURE(this: Response) SetContentPart*(content: Content; partSize: INTEGER), NEW;
BEGIN
	this.content := content; this.partSize := partSize
END SetContentPart;

PROCEDURE(this: Response) SetContentStream*(IN contentType: ARRAY OF SHORTCHAR), NEW;
BEGIN
	this.streaming := TRUE; this.contentLength := 0; this.contentType := contentType$
END SetContentStream;

PROCEDURE(this: Response) IsConnected*(): BOOLEAN, NEW;
BEGIN
	RETURN this.con.stream.IsConnected()
END IsConnected;

PROCEDURE(this: Response) SetContentText*(IN text, contentType: ARRAY OF SHORTCHAR), NEW;
	VAR len, i: INTEGER;
BEGIN
	len := LEN(text$); NEW(this.content, len + 1);
	FOR i := 0 TO len - 1 DO this.content[i] := SHORT(ORD(text[i])) END;
	this.contentLength := len; this.contentType := contentType$
END SetContentText;

PROCEDURE(this: Response) SetContentHtml*(IN text: ARRAY OF CHAR), NEW;
BEGIN
	this.SetContentText(NewSString("<html><body>" + HtmlEncode(text) + "</html></body>"), "text/html; charset=utf-8")
END SetContentHtml;

PROCEDURE(this: Response) SetErrorResponse*(IN status, reason: ARRAY OF SHORTCHAR; 
																					IN text: ARRAY OF CHAR), NEW;
BEGIN
	ASSERT(status[0] >= "4", 20);
	this.SetStatus(status, reason);
	this.SetContentHtml(status + " " + reason + " - " + text);
END SetErrorResponse;

PROCEDURE(this: Response) Error*(): BOOLEAN, NEW;
BEGIN
	RETURN this.status[0] >= "4"
END Error;

PROCEDURE ScanHeader(con: Connection);
	VAR pos, prefixLen, relPathLen: INTEGER; 
		method: ARRAY LEN(MethodName) OF SHORTCHAR; (* case sensitive *)
		protocolMajor: HttpProtocol;
		ignore: BOOLEAN;
		errMsg: ARRAY 50 OF SHORTCHAR;
BEGIN
	LogLn(log_CON, "ScanHeader headerLength=" + Int1(con.request.headerLength));
	pos := 0; errMsg[0] := 0X;
	ScanToken(con.inBuf, pos, method, ignore);
	IF method = "POST" THEN
		con.request.method := METHOD_POST
	ELSIF method = "GET" THEN
		con.request.method := METHOD_GET
	ELSIF method = "HEAD" THEN
		con.request.method := METHOD_HEAD
	ELSIF method = "OPTIONS" THEN
		con.request.method := METHOD_OPTIONS
	ELSIF method = "PUT" THEN
		con.request.method := METHOD_PUT
	ELSIF method = "DELETE" THEN
		con.request.method := METHOD_DELETE
	ELSIF method = "CONNECT" THEN
		con.request.method := METHOD_CONNECT
	ELSIF method = "TRACE" THEN
		con.request.method := METHOD_TRACE
	ELSIF method = "PATCH" THEN
		con.request.method := METHOD_PATCH
	ELSE
		errMsg := "undefined HTTP method '" + method + "'"
	END;
	IF errMsg = "" THEN ScanURI(con, pos, errMsg) END;
	IF errMsg= "" THEN ScanToken(con.inBuf, pos, con.request.protocol, ignore) END;
	IF con.request.protocol # HTTP_11 THEN
		protocolMajor := con.request.protocol; protocolMajor[7] := 0X;
		IF (protocolMajor # "HTTP/1.") & (con.request.protocol # HTTP_09) THEN
			con.response.SetStatus(STATUS_HTTPversionNotSupported, "HTTP Version not supported");
			con.request.connection := NewSString("close"); (* avoids any follow-up errors on this connection *)
			RETURN
		END
	END;
	IF errMsg = "" THEN ScanCRLF(con.inBuf, pos, errMsg) END;
	IF errMsg = "" THEN ScanHeaderFields(con, pos, errMsg) END;
	IF errMsg = "" THEN
		LogLn(log_CON, "ScanHeader: " + method + " " + con.request.rawURI + " " + con.request.protocol);
		con.servlet := FindServlet(con.server, con.request.absPath);
		prefixLen := LEN(con.servlet.uriPrefix$); relPathLen := LEN(con.request.absPath$) - prefixLen;
		NEW(con.request.path, relPathLen + 1);
		Strings.Extract(con.request.absPath, prefixLen, relPathLen, con.request.path);
		con.request.rawHeader := NewSStringFromBytes(con.inBuf.data, 0, con.request.headerLength);
	ELSE
		LogLn(log_CON, "ScanHeader: Bad Request - " + errMsg + ", connection will be closed");
		con.response.SetErrorResponse(STATUS_BadRequest, "Bad Request", errMsg$);
		con.request.connection := NewSString("close") (* avoids any follow-up errors on this connection *)
	END
END ScanHeader;

PROCEDURE ProcessRequest(con: Connection);
	VAR fld: HeaderField;
BEGIN
	IF con.response.continuation # NIL THEN
		LogLn(log_CON, "ProcessRequest: Proceed relPath=" + con.request.path);
		con.response.continuation.Proceed(con.request, con.response)
	ELSIF con.response.status = STATUS_NO_RESPONSE THEN
		IF con.request.method IN con.servlet.methods THEN
			IF log_CON THEN
				LogLn(TRUE, "ProcessRequest: HandleRequest method=" + con.request.GetMethodName()
					+ ", uriPrefix=" + con.servlet.uriPrefix + ", relPath=" + con.request.path)
			END;
			con.servlet.HandleRequest(con.request, con.response)
		ELSIF con.request.method = METHOD_OPTIONS THEN
			con.response.SetAllowField(con.servlet.methods + {METHOD_OPTIONS});
			con.response.SetStatusOK
		ELSE
			con.response.SetAllowField(con.servlet.methods + {METHOD_OPTIONS});
			con.response.SetStatus(STATUS_MethodNotAllowed, "Method Not Allowed")
		END
	END;
	(* check if response is available and/or a continuation is set *)
	ASSERT((con.response.status # STATUS_NO_RESPONSE) OR (con.response.continuation # NIL));
	IF con.response.status # STATUS_NO_RESPONSE THEN (* fill output buffer with response header and content *)
		IF (con.response.contentLength > 0)
		& ((con.response.status[0] = "1") 
			OR (con.response.status = STATUS_NoContent) 
			OR (con.response.status = "304")) THEN 
				con.response.contentLength := 0
		END;
		IF ~con.response.headerTransmitted & (con.request.protocol # HTTP_09) THEN (* full response *)
			BufferResponse(con, HTTP_11 + " " + con.response.status + " " + con.response.reason + CRLF);
			BufferResponse(con, "Server: BlackBox-1.7-HttpServer/1.0" + CRLF);
			fld := con.response.headerFields;
			WHILE fld # NIL DO BufferResponse(con, fld.key + ": " + fld.val + CRLF); fld := fld.next END;
			IF con.response.contentType # "" THEN (* Content-Type is not mandatory *)
				BufferResponse(con, "Content-Type: " + con.response.contentType + CRLF)
			END;
		IF ~con.response.streaming THEN (* streaming responses have no Content-Length *)
			BufferResponse(con, "Content-Length: " + SHORT(Int2(con.response.contentLength)^) + CRLF)
		END;
		BufferResponse(con, CRLF)
		END;
		con.response.headerTransmitted := TRUE;
		IF con.request.method # METHOD_HEAD THEN BufferResponseBody(con) END;
		Proceed(con, STATE_WriteResponse)
	END
END ProcessRequest;

PROCEDURE DecodeContent(contentEncoding: SString; rawContent: Content; start, len: INTEGER;
								OUT content: SString; OUT contentLength: INTEGER);
BEGIN
	IF (contentEncoding = NIL) OR (contentEncoding$ = "identity") THEN
		content := NewSStringFromBytes(rawContent, start, len);
		contentLength := len
	(* ELSIF TODO add more decoders here, e.g. for gzip, compress, deflate;
	When using https this could also be done at the SSL/TLS level. *)
	(* ELSIF DecodeHook # NIL THEN
		DecodeHook(contentEncoding, rawContent, start, len, content, contentLength);*)
	ELSE
		contentLength := -1
	END
END DecodeContent;

PROCEDURE ContentTypeOK(contentType: SString): BOOLEAN;
	VAR ft: STokenizer; key, val: ARRAY 256 OF SHORTCHAR;
BEGIN
	ft.Connect(contentType, "=", ";"); ft.NextToken(val);
	IF val = "application/x-www-form-urlencoded" THEN
		REPEAT ft.NextPair(key, val) UNTIL ft.EOT() OR (key = "charset");
		RETURN (key # "charset") OR (val = "utf-8")
	ELSE RETURN FALSE
	END
END ContentTypeOK;

PROCEDURE ReadContent(con: Connection);
	VAR bytesNeeded, len, bytesRead: INTEGER; errMsg: ARRAY 50 OF SHORTCHAR;
BEGIN
	bytesNeeded := con.request.headerLength + con.request.contentLength - con.inBuf.writePos;
	IF bytesNeeded > 0 THEN
		len := LEN(con.inBuf.data) - con.inBuf.writePos;
		IF len < bytesNeeded THEN ExpandBuffer(con.inBuf); len := LEN(con.inBuf.data) - con.inBuf.writePos END;
		con.stream.ReadBytes(con.inBuf.data, con.inBuf.writePos, len, bytesRead);
		INC(con.inBuf.writePos, bytesRead);
		DEC(bytesNeeded, bytesRead);
		IF bytesRead > 0 THEN
			LogLn(log_CON, "ReadContent bytesRead=" + Int1(bytesRead));
			con.server.cycleCnt := 0
		END
	END;
	IF bytesNeeded <= 0 THEN (* content read *)
		con.inBuf.readPos := con.request.headerLength + con.request.contentLength;
		DecodeContent(con.request.contentEncoding, con.inBuf.data,
			con.request.headerLength, con.request.contentLength, 
			con.request.content, con.request.contentLength);
		IF con.request.contentLength = -1 THEN
			con.response.SetStatus(STATUS_UnsupportedMediaType, "Unsupported Media Type");
		ELSE
			IF (con.request.contentType # NIL) & ContentTypeOK(con.request.contentType) THEN
				errMsg := "";
				ParseURI(con, con.request.content, errMsg);
				IF errMsg # "" THEN
					con.response.SetErrorResponse(STATUS_BadRequest, "Bad Request", errMsg$)
				END
			END
			(* other content types (e.g. application/json) are passed through raw to the servlet *)
		END;
		Proceed(con, STATE_ProcessRequest)
	ELSIF ~con.stream.IsConnected() THEN RemoveConnection(con)
	END
END ReadContent;

PROCEDURE ReadHeader(con: Connection);
	VAR len, bytesRead: INTEGER;
BEGIN
	len := LEN(con.inBuf.data) - con.inBuf.writePos;
	IF len = 0 THEN ExpandBuffer(con.inBuf); len := LEN(con.inBuf.data) - con.inBuf.writePos END;
	con.stream.ReadBytes(con.inBuf.data, con.inBuf.writePos, len, bytesRead);
	INC(con.inBuf.writePos, bytesRead);
	con.request.headerLength := FindHeaderEnd(con.inBuf);
	IF bytesRead > 0 THEN
		LogLn(log_CON, "ReadHeader bytesRead=" + Int1(bytesRead));
		con.server.cycleCnt := 0
	END;
	IF con.request.headerLength >= 0 THEN
		ScanHeader(con);
		IF con.response.status = STATUS_NO_RESPONSE THEN (* no error *)
			IF con.request.contentLength > 0 THEN Proceed(con, STATE_ReadContent) (* usually POST *)
			ELSE Proceed(con, STATE_ProcessRequest) (* usually GET, HEAD *)
			END
		ELSE Proceed(con, STATE_ProcessRequest)
		END
	ELSIF ~con.stream.IsConnected() THEN RemoveConnection(con)
	END
END ReadHeader;

PROCEDURE ProcessConnection(con: Connection);
BEGIN
	CASE con.state OF
	| STATE_ReadHeader: ReadHeader(con);
	| STATE_ReadContent: ReadContent(con)
	| STATE_ProcessRequest: ProcessRequest(con)
	| STATE_WriteResponse: WriteResponse(con)
	END
END ProcessConnection;

PROCEDURE Proceed(con: Connection; state: INTEGER);
BEGIN ASSERT(con.state # state); con.state := state;
	LogLn(log_CON, "Proceed  id=" + Int1(con.id) + ", state=" + Int2(con.state)
			+ ", isConnected=" + Bool1(con.stream.IsConnected()));
	ProcessConnection(con)
END Proceed;

PROCEDURE ProcessConnections(server: Server);
	VAR con: Connection;
BEGIN con := server.connections;
	WHILE con # NIL DO
		IF con.trapped THEN
			ASSERT(con.state = STATE_ProcessRequest);
			IF con.response.headerTransmitted THEN (* partial response has been sent *)
				RemoveConnection(con)
			ELSIF con.response.continuation # NIL THEN (* let the continuation recover itself *)
				con.trapped := FALSE;
				LogLn(log_ERROR, "TRAP in continuation; re-entering it next cycle")
			ELSE
				IF (con.response.status = STATUS_NO_RESPONSE) THEN
					con.response.SetErrorResponse(STATUS_InternalServerError, "Internal Server Error", 
						"unhandled exception in servlet for name space prefix " + con.servlet.uriPrefix);
					LogLn(log_ERROR, "unhandled TRAP detected");
				END;
				con.trapped := FALSE; con.response.continuation := NIL;
				ProcessConnection(con) (* sends current response *)
			END
		ELSE
			con.trapped := TRUE; ProcessConnection(con); con.trapped := FALSE
		END;
		con := con.next
	END
END ProcessConnections;

PROCEDURE (this: Server) Do-;
	VAR stream: CommStreams.Stream; con: Connection; t0 : LONGINT;
BEGIN
	IF this.running THEN
		IF this.actionPeriod <=  Services.now THEN Services.DoLater(this, this.actionPeriod)
		ELSE Services.DoLater(this, Services.Ticks() + this.actionPeriod)
		END;
		this.cycleCnt := 0; t0 := Services.Ticks();
		REPEAT
			INC(this.cycleCnt);
			this.listener.Accept(stream);
			IF stream # NIL THEN
				con := NewConnection(this, stream); this.cycleCnt := 0;
				LogLn(log_CON, "Server:Do accepted new connection id=" + Int1(con.id));
			END;
			ProcessConnections(this)
		UNTIL (this.cycleCnt >= this.waitCycles) OR (Services.Ticks() >= t0 + this.actionTicks)
	END
END Do;

PROCEDURE (this: Server) RegisterServlet*(servlet: Servlet; uriPrefix: ARRAY OF CHAR; methods: SET), NEW;
BEGIN
	ASSERT(servlet # NIL, 20);
	ASSERT(servlet.next = NIL, 21);
	servlet.uriPrefix := NewString(uriPrefix); servlet.methods := methods;
	servlet.next := this.servlets; this.servlets := servlet
END RegisterServlet;

PROCEDURE (this: Server) UnregisterServlet*(servlet: Servlet), NEW;
	VAR p, s: Servlet;
BEGIN
	ASSERT(servlet # NIL, 20);
	s := this.servlets;
	IF s = servlet THEN this.servlets := s.next
	ELSIF s # NIL THEN p := s; s := s.next;
		WHILE (s # NIL) & (s # servlet) DO p := s; s := s.next END;
		IF s # NIL THEN p.next := s.next  END
	END;
	servlet.next := NIL
END UnregisterServlet;

PROCEDURE (this: Server) Start*(IN protocolDrvr, localAdr: ARRAY OF CHAR), NEW;
	VAR errMsg: ARRAY 256 OF CHAR; res: INTEGER;
BEGIN
	IF this.listener = NIL THEN
		CommStreams.NewListener(protocolDrvr, localAdr, this.listener, res);
		IF res = CommStreams.done THEN
			this.running := TRUE; Services.DoLater(this, Services.now);
			IF this.accessLog # NIL THEN
				this.accessLog.running := TRUE;
				Services.DoLater(this.accessLog, Services.now)
			END;
			LogLn(log_VERBOSE, "server started; protocolDrvr=" + protocolDrvr + ", local adr=" + localAdr);
		ELSE
			CASE res OF
			| CommStreams.noSuchProtocol: errMsg := "no such protocol driver: " + protocolDrvr
			| CommStreams.networkDown: errMsg := "network down"
			| CommStreams.invalidLocalAdr: errMsg := "invalid local adr: " + localAdr
			| CommStreams.localAdrInUse: errMsg := "local adr in use: " + localAdr
			| ELSE errMsg := "CommStreams.NewListener res=" + Int1(res)
			END;
			LogLn(log_ERROR, "cannot start server: " + errMsg)
		END
	END
END Start;

PROCEDURE (this: Server) Stop*(), NEW;
BEGIN
	IF this.listener # NIL THEN
		this.listener.Close; this.listener := NIL; this.running := FALSE;
		WHILE this.connections # NIL DO RemoveConnection(this.connections) END;
		IF this.accessLog # NIL THEN
			this.accessLog.running := FALSE
		END;
		LogLn(log_VERBOSE, "server stopped")
	END
END Stop;

PROCEDURE (this: Server) Suspend*(), NEW;
BEGIN
	IF this.running THEN 
		this.running := FALSE;
		LogLn(log_VERBOSE, "server suspended")
	END
END Suspend;

PROCEDURE (this: Server) Resume*(), NEW;
BEGIN 
	IF ~this.running & (this.listener # NIL) THEN
		this.running := TRUE; Services.DoLater(this, Services.now);
		LogLn(log_VERBOSE, "server resumed")
	END
END Resume;

PROCEDURE (this: Server) SetTiming*(actionPeriod, actionTicks, waitCycles: INTEGER), NEW;
BEGIN
	this.actionPeriod := actionPeriod; this.actionTicks := actionTicks; this.waitCycles := waitCycles;
	LogLn(log_VERBOSE, "server timing set: period=" + Int1(actionPeriod)
		+ ", ticks=" + Int1(actionTicks) + ", waitCycles=" + Int2(waitCycles))
END SetTiming;

PROCEDURE (this: SentinelServlet) HandleRequest* (req: Request; res: Response);
	VAR methods: SET; s: Servlet;
BEGIN
	LogLn(log_CON, "SentinelServlet uri=" + req.rawURI);
	IF req.method = METHOD_OPTIONS THEN
		LogLn(log_CON, "SentinelServlet: OPTIONS");
		IF req.path$ = "*" THEN methods := {}; s := req.con.server.servlets;
			WHILE s # NIL DO methods := methods + s.methods; s := s.next END ;
		ELSE methods := this.methods
		END;
		res.SetAllowField(methods + {METHOD_OPTIONS});
		res.SetStatusOK
	ELSE
		LogLn(log_CON, "SentinelServlet reporting NotFound");
		res.SetErrorResponse(STATUS_NotFound, "Not Found", "no servlet registered for the specified URI")
	END
END HandleRequest;

PROCEDURE Echo*(req: Request; res: Response; title: ARRAY OF SHORTCHAR);
	VAR params, hflds: String; param: Param; fld: HeaderField;
BEGIN
	params := NewString(""); param := req.params;
	WHILE param # NIL DO
		params := NewString(params + HtmlEncode(param.key$) + " = " + HtmlEncode(param.val) + "<br />");
		param := param.next
	END;
	hflds := NewString(""); fld := req.headerFields;
	WHILE fld # NIL DO
		hflds := NewString(hflds + HtmlEncode(fld.key$) + " = " + HtmlEncode(fld.val$) + "<br />");
		fld := fld.next
	END;
	res.SetContentText(NewSString("<html><head><title>" + title + "</title></head><body>"
			+ "<h2>raw header</h2>" + HtmlEncode(LONG(req.rawHeader^))
			+ "<h2>raw content</h2>" + HtmlEncode(LONG(req.content^))
			+ "<h2>raw URI</h2>" + HtmlEncode(req.rawURI$)
			+ "<h2>absolute path</h2>" + HtmlEncode(req.absPath)
			+ "<h2>relative path</h2>" + HtmlEncode(req.path)
			+ "<h2>params</h2>" + SHORT(params$)
			+ "<h2>header fields</h2>" + SHORT(hflds$)
			+ "</body></html>"),
		"text/html; charset=utf-8");
	res.SetStatusOK
END Echo;

PROCEDURE (this: EchoServlet) HandleRequest* (req: Request; res: Response);
BEGIN Echo(req, res, "EchoServlet")
END HandleRequest;

PROCEDURE NewServer*(): Server;
	VAR server: Server; sentinel: SentinelServlet;
BEGIN
	NEW(server);
	server.actionPeriod := DEFAULT_PERIOD;
	server.actionTicks := DEFAULT_TICKS; 
	server.waitCycles := DEFAULT_CYCLES;
	(* register sentinel with "" to cover e.g. "OPTIONS * HTTP/1.1" *)
	NEW(sentinel); server.RegisterServlet(sentinel, "", {METHOD_GET..METHOD_OPTIONS});
	RETURN server
END NewServer;

(* --------------------  Logger -------------------- *)

PROCEDURE (this: Logger) OnCreate-, NEW, EMPTY;

PROCEDURE (this: Logger) OnStart, NEW, EMPTY; (* TODO export or remove? *)

PROCEDURE (this: Logger) OnStop, NEW, EMPTY; (* TODO export or remove? *)

PROCEDURE (this: Logger) StopLog*(), NEW;
BEGIN
	IF this.running & ~this.stop THEN
		this.stop := TRUE;
		LogLn(log_VERBOSE, "stopping log: " + this.path)
	END
END StopLog;

PROCEDURE (this: Logger) StartLog*(), NEW;
BEGIN
	IF this.stop THEN
		this.stop := FALSE;
		LogLn(log_VERBOSE, "canceled stopping log: " + this.path)
	ELSIF ~this.running THEN
		this.running := TRUE;
		this.OnStart();
		Services.DoLater(this, Services.now);
		LogLn(log_VERBOSE, "started log: " + this.path)
	END
END StartLog;

PROCEDURE (this: Logger) WriteLine*(IN text: ARRAY OF SHORTCHAR), NEW;
	VAR i: INTEGER; ch: SHORTCHAR; wr: Files.Writer;
BEGIN
	i := 0; ch := text[0]; wr := this.wr;
	WHILE ch # 0X DO wr.WriteByte(SHORT(ORD(ch))); INC(i); ch := text[i] END;
	wr.WriteByte(CR); wr.WriteByte(LF); 
END WriteLine;

PROCEDURE CreateLog(this: Logger): Files.File; (* returns NIL on error *)
	VAR logFile: Files.File; res: INTEGER; savedWr: Files.Writer;
BEGIN
	logFile := Files.dir.New(this.loc, Files.dontAsk);
	IF logFile # NIL THEN
		logFile.Register(this.name, "", Files.dontAsk, res);
		IF res = 0 THEN
			logFile := Files.dir.Old(this.loc, this.name, Files.exclusive);
			savedWr := this.wr; this.wr := logFile.NewWriter(NIL);
			(* any output of OnCreate must go to the beginning of the file, not into the buffer *)
			this.OnCreate();
			this.wr := savedWr;
			LogLn(log_VERBOSE, "created new log file: " + this.path)
		ELSIF (res = 1) OR (res = 2) THEN
			logFile := NIL;
			LogLn(log_ERROR, "invalid log file path: " + this.path)
		ELSE
			logFile := NIL;
			LogLn(log_ERROR, "cannot register log file: " + this.path + "; res=" + Int1(res))
		END
	ELSE
		LogLn(log_ERROR, "cannot create log file: " + this.path + "; res=" + Int1(this.loc.res))
	END;
	RETURN logFile
END CreateLog;

PROCEDURE (this: Logger) InitLog*(IN logDir, logName: Files.Name), NEW;
	VAR bufFile, logFile: Files.File; dlen: INTEGER;
BEGIN
	this.loc := Files.dir.This(logDir);
	this.name := logName;
	bufFile := Files.dir.Temp();
	this.wr := bufFile.NewWriter(NIL);
	dlen := LEN(logDir$);
	IF (logDir = "") OR (logDir[dlen - 1] = "/") OR (logDir[dlen - 1] = "\") THEN 
		this.path := logDir + logName
	ELSE
		this.path := logDir + "/" + logName
	END;
	logFile := Files.dir.Old(this.loc, this.name, Files.shared);
	IF logFile = NIL THEN
		IF this.loc.res = 2 THEN (* not found *)
			logFile := CreateLog(this)
		ELSIF this.loc.res = 1 THEN
			LogLn(log_ERROR, "invalid log file path: " + this.path)
		ELSIF this.loc.res = 6 THEN
			LogLn(log_ERROR, "access denied to log file: " + this.path)
		ELSE
			LogLn(log_ERROR, "cannot open log file: " + this.path + "; res=" + Int1(this.loc.res))
		END
	END;
	this.stop := FALSE; this.running := FALSE;
	IF logFile # NIL THEN
		logFile.Close;
		this.StartLog
	END
END InitLog;

PROCEDURE (this: Logger) Do-;
	VAR bufFile, logFile: Files.File;
		len, size: INTEGER; bytes: ARRAY 1024 * 4 OF BYTE;
		rd: Files.Reader; wr: Files.Writer; retry: BOOLEAN;
BEGIN
	IF this.stop THEN this.stop := FALSE; this.running := FALSE; this.OnStop() END;
	bufFile := this.wr.Base(); len := this.wr.Pos(); retry := FALSE;
	IF len > 0 THEN
		logFile := Files.dir.Old(this.loc, this.name, Files.exclusive);
		IF logFile = NIL THEN (* rare cases; file has been removed or is not accessible *)
			IF this.loc.res = 2 THEN (* not found; recreate *)
				logFile := CreateLog(this);
				IF logFile = NIL THEN
					IF this.running THEN this.running := FALSE; this.OnStop() END;
					LogLn(log_ERROR, "logging stopped: " + this.path)
				END
			ELSIF this.loc.res = 6 THEN (* 6 = access denied, retry later *)
				retry := TRUE
			ELSE
				IF this.running THEN this.running := FALSE; this.OnStop() END;
				LogLn(log_ERROR, "cannot access log file: " + this.path + "; res=" + Int1(this.loc.res) + ", logging stopped")
			END
		END;
		IF logFile # NIL THEN
			len := this.wr.Pos(); (* refresh *)
			rd := bufFile.NewReader(NIL);
			wr := logFile.NewWriter(this.wr);
			wr.SetPos(logFile.Length()); (* append *)
			WHILE len > 0 DO size := MIN(LEN(bytes), len);
				rd.ReadBytes(bytes, 0, size); wr.WriteBytes(bytes, 0, size); DEC(len, size)
			END;
			logFile.Close;
			bufFile.Close;
			bufFile := Files.dir.Temp();
			this.wr := bufFile.NewWriter(this.wr);
			this.wr.SetPos(0);
		(* ELSE retry later if access denied *)
		END
	END;
	IF this.running OR retry THEN
		Services.DoLater(this, Services.Ticks() + 1000)
	END
END Do;

(* --------------------  AccessLogger (W3C Extended Log File Format) -------------------- *)

PROCEDURE (this: AccessLogger) OnCreate();
	VAR date, time: ARRAY 32 OF CHAR;
BEGIN
	GetUTCDateTime(date, time);
	this.WriteLine("#Version: 1.0");
	this.WriteLine("#Software: BlackBox-1.7-HttpServer/1.0");
	this.WriteLine("#Date: " + SHORT(date + " " + time));
	this.WriteLine("#Fields: date time c-ip cs-method cs-uri");
END OnCreate;

PROCEDURE (this: Server) SetAccessLog*(IN dir, name: Files.Name), NEW;
	VAR accessLog: AccessLogger;
BEGIN
	IF this.accessLog # NIL THEN
		this.accessLog.StopLog (* StopLog before InitLog for nice order of log messages *)
	END;
	IF name # "" THEN
		NEW(accessLog);
		accessLog.InitLog(dir, name);
		IF accessLog.running THEN
			this.accessLog := accessLog
		ELSIF this.accessLog # NIL THEN (* continue with old log in case of error *)
			this.accessLog.StartLog
		END
	ELSE
		this.accessLog := NIL
	END
END SetAccessLog;

BEGIN
	log_ERROR := TRUE;
	log_VERBOSE := TRUE;
	NEW(emptyString, 1);
	NEW(emptySString, 1);
	int1 := NewString("00000000000");
	int2 := NewString("0000000000000000000000");
	bool1 := NewString("FALSE");
END HttpServers.
