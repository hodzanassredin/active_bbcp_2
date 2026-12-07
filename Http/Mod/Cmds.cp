MODULE HttpCmds;

(* This module provides the commands required to start and configure a singleton http or https server 
and shows how to provide a REST API for Component Pascal modules.
It also includes an http test client.
For the REST API it implements a servlet (MyServlet) that can be registered with an http or https server e.g. under 
the URI prefix /. With 'http://localhost/calc?x=1&y=2' a procedure Calc is called and its result returned in XML format.
The special request 'testPOST' opens a form that allows to call Calc by means of a POST method. 

2016-07-26, Josef Templ, first version
*)

IMPORT HttpServers, HttpWeb, Strings, Files, CommStreams, TextModels, TextViews, Views, StdLog;

CONST
	xmlHdr = '<?xml version="1.0" encoding="UTF-8"?>' ;
	testPOST_Form = '<html><head><title>testPOST</title></head><body>'
			+ '<form action="/calc" method="post">'
			+ '  <input type="text" name="x" value="x" />'
			+ '  <input type="text" name="y" value="y" />'
			+ '  <input type="submit" />'
			+ '</form>'
			+ '</body></html>';

TYPE
	MyServlet = POINTER TO RECORD (HttpServers.Servlet) END;

VAR
	server: HttpServers.Server;

PROCEDURE GetParam(req: HttpServers.Request; res: HttpServers.Response;
									IN key: ARRAY OF CHAR): HttpServers.String;
	VAR val: HttpServers.String;
BEGIN
	IF res.Error() THEN RETURN NIL END; (* don't overwrite error message *)
	val := req.GetParam(key);
	IF val = NIL THEN
		res.SetErrorResponse(HttpServers.STATUS_BadRequest, "Bad Request",
			"missing parameter: " + key)
	END;
	RETURN val
END GetParam;

PROCEDURE GetIntParam(req: HttpServers.Request; res: HttpServers.Response;
									IN key: ARRAY OF CHAR): INTEGER;
	VAR val: HttpServers.String; x, r: INTEGER;
BEGIN val := GetParam(req, res, key);
	IF res.Error() THEN RETURN 0 END; (* don't overwrite error message *)
	Strings.StringToInt(val, x, r);
	IF r # 0 THEN
		res.SetErrorResponse(HttpServers.STATUS_BadRequest, "Bad Request", 
			"integer number expected: " + key + "=" + val$)
	END;
	RETURN x
END GetIntParam;

PROCEDURE Calc(x, y: INTEGER; VAR sum, min, max: INTEGER);
BEGIN
	sum := x + y;
	IF x <= y THEN min:= x ELSE min := y END;
	IF x >= y THEN max:= x ELSE max := y END;
END Calc;

PROCEDURE HandleCalc(req: HttpServers.Request; res: HttpServers.Response);
	VAR x, y, sum, min, max: INTEGER;
		sumStr, minStr, maxStr: ARRAY 20 OF CHAR;
BEGIN
	(* get parameters *)
	x := GetIntParam(req, res, "x");
	y := GetIntParam(req, res, "y");
	IF ~res.Error() THEN
		(* perform computation *)
		Calc(x, y, sum, min, max);
		(* set response *)
		Strings.IntToString(sum, sumStr);
		Strings.IntToString(min, minStr);
		Strings.IntToString(max, maxStr);
		res.SetContentText(
			HttpServers.NewSString(xmlHdr + "<response>"
				+ "<sum>" + SHORT(sumStr) + "</sum>"
				+ "<min>" + SHORT(minStr) + "</min>"
				+ "<max>" + SHORT(maxStr) + "</max>"
				+ "</response>"),
			"text/xml; charset=utf-8");
		(* IF req.GetField("cookie") = NIL THEN res.SetField("Set-Cookie", "session=testsession") END; *)
		res.SetStatusOK
	END
END HandleCalc;

PROCEDURE (this: MyServlet) HandleRequest* (req: HttpServers.Request; res: HttpServers.Response);
BEGIN
	IF req.path$ = "calc" THEN
		HandleCalc(req, res)
	ELSIF req.path$ = "testPOST" THEN (* set up a form for testing POST *)
		res.SetContentText(HttpServers.NewSString(testPOST_Form), "text/html; charset=utf-8");
		res.SetStatusOK
	ELSE
		res.SetErrorResponse(HttpServers.STATUS_NotFound, "Not Found", "unknown API function: " + req.path)
	END
END HandleRequest;

PROCEDURE NewServer*;
BEGIN
	IF server # NIL THEN server.Stop END;
	server := HttpServers.NewServer();
END NewServer;

PROCEDURE RegEchoServlet* (uriPrefix: ARRAY OF CHAR);
	VAR echoServlet: HttpServers.EchoServlet;
BEGIN
	NEW(echoServlet);
	server.RegisterServlet(echoServlet, uriPrefix, {0..8});
END RegEchoServlet;

PROCEDURE RegWebServlet* (uriPrefix, wwwRoot, indexPage: ARRAY OF CHAR; enumDirs: BOOLEAN);
	VAR webServlet: HttpWeb.Servlet;
BEGIN
	webServlet := HttpWeb.NewServlet(Files.dir.This(wwwRoot), indexPage$, enumDirs);
	server.RegisterServlet(webServlet, uriPrefix, {0, 2});
END RegWebServlet;

PROCEDURE RegMyServlet* (uriPrefix: ARRAY OF CHAR);
	VAR myServlet: MyServlet;
BEGIN
	NEW(myServlet);
	server.RegisterServlet(myServlet, uriPrefix, {0, 2});
END RegMyServlet;

PROCEDURE RegFaviconServlet* (dir, name: ARRAY OF CHAR);
	VAR favicon: HttpWeb.FaviconServlet;
BEGIN
	favicon := HttpWeb.NewFaviconServlet(dir$, name$);
	server.RegisterServlet(favicon, "/favicon.ico", {0..2});
END RegFaviconServlet;

PROCEDURE Start* (protocol, localAdr: ARRAY OF CHAR);
BEGIN
	server.Start(protocol, localAdr);
END Start;

PROCEDURE Stop*;
BEGIN
	IF server # NIL THEN server.Stop() END
END Stop;

PROCEDURE Suspend*;
BEGIN
	IF server # NIL THEN server.Suspend() END
END Suspend;

PROCEDURE Resume*;
BEGIN
	IF server # NIL THEN server.Resume() END
END Resume;

PROCEDURE SetTiming*(period, ticks, waitCycles: INTEGER);
BEGIN
	IF server # NIL THEN server.SetTiming(period, ticks, waitCycles) END
END SetTiming;

PROCEDURE SetAccessLog*(IN dir, name: ARRAY OF CHAR);
BEGIN
	IF server # NIL THEN server.SetAccessLog(dir$, name$) END
END SetAccessLog;

PROCEDURE LogVerbose*;
BEGIN HttpServers.log_VERBOSE := ~HttpServers.log_VERBOSE
END LogVerbose;

PROCEDURE LogRequest*; (* for debugging *)
BEGIN HttpServers.log_URI := ~HttpServers.log_URI
END LogRequest;

PROCEDURE LogCon*; (* for debugging *)
BEGIN HttpServers.log_CON := ~HttpServers.log_CON
END LogCon;

PROCEDURE TestHttpClient* (localAdr, remoteAdr, uri: ARRAY OF CHAR);
	CONST CRLF = "" + 0DX + 0AX;
	VAR stream: CommStreams.Stream;
		res, beg, len, i, written, read: INTEGER;
		request: ARRAY 256 OF CHAR;
		buf: ARRAY 2000 OF BYTE;
		t: TextModels.Model; w: TextModels.Writer;
BEGIN
	CommStreams.NewStream("CommTCP", localAdr, remoteAdr, stream, res);
	ASSERT(stream # NIL);
	ASSERT(stream.IsConnected());
	request := "GET " + uri + " HTTP/1.0" + CRLF
		+ "Host: " + remoteAdr + CRLF
		+ CRLF;
	beg := 0; len := LEN(request$);
	FOR i := 0 TO len - 1 DO buf[i] := SHORT(SHORT(ORD(request[i]))) END;
	WHILE stream.IsConnected() & (len > 0) DO
		stream.WriteBytes(buf, beg, len, written);
		INC(beg, written); DEC(len, written);
	END;
	ASSERT(stream.IsConnected());
	t := TextModels.dir.New();
	w := t.NewWriter(NIL);
	WHILE stream.IsConnected() DO
		stream.ReadBytes(buf, 0, LEN(buf), read);
		FOR i := 0 TO read - 1 DO w.WriteChar(CHR(buf[i])) END
	END;
	stream.Close;
	Views.OpenAux(TextViews.dir.New(t), "Response")
END TestHttpClient;

CLOSE
	IF server # NIL THEN server.Stop END;
END HttpCmds.
