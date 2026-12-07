MODULE HttpWeb;

(* A simple http web servlet for providing files relative to a specified root directory.
Supports ranges but ignores caching.

2016-07-26, Josef Templ, first version
2017-12-15, Josef Templ, support for large files via module Files64
*)

IMPORT HttpServers, Files := Files64, Strings;

CONST blkSize = 10000;

TYPE
	Servlet* = POINTER TO RECORD (HttpServers.Servlet)
		wwwRoot-: Files.Locator;
		indexPage-: HttpServers.String;
		enumDirs-: BOOLEAN;
	END;
	
	FaviconServlet* = POINTER TO RECORD (HttpServers.Servlet)
		dir-: Files.Locator;
		name-: HttpServers.String;
	END;
	
	Continuation = POINTER TO RECORD (HttpServers.Continuation)
		R: Files.Reader;
		nofBytesRemaining: LONGINT;
		content: HttpServers.Content;
	END;

PROCEDURE NewServlet*(wwwRoot: Files.Locator; IN indexPage: Files.Name; enumDirs: BOOLEAN): Servlet;
	VAR servlet: Servlet;
BEGIN
	ASSERT(wwwRoot # NIL, 20);
	NEW(servlet);
	servlet.wwwRoot := wwwRoot;
	IF indexPage # "" THEN servlet.indexPage := HttpServers.NewString(indexPage)
	ELSE servlet.indexPage := NIL
	END;
	servlet.enumDirs := enumDirs;
	RETURN servlet
END NewServlet;

(* this servlet is only required if /favicon.ico requests are outside the web servlet's uri prefix. *)
PROCEDURE NewFaviconServlet*(IN dir, name: Files.Name): FaviconServlet;
	VAR favicon: FaviconServlet;
BEGIN
	ASSERT(name # "", 20);
	NEW(favicon);
	favicon.dir := Files.dir.This(dir);
	favicon.name := HttpServers.NewString(name);
	RETURN favicon
END NewFaviconServlet;

PROCEDURE GetContentType(F: Files.File; OUT contentType: ARRAY OF SHORTCHAR);
	VAR ext: Files.Type;
BEGIN
	contentType := ""; (* default unknown, browser may guess *)
	Strings.ToLower(F.type, ext);
	CASE ext[0] OF
	| "a":
		IF ext = "ai" THEN contentType := "application/postscript"
		ELSIF ext = "au" THEN contentType := "audio/basic"
		ELSIF ext = "avi" THEN contentType := "video/x-msvideo"
		END
	| "c":
		IF ext = "css" THEN contentType := "text/css"
		ELSIF ext = "csv" THEN contentType := "text/comma-separated-values"
		END
	| "g":
		IF ext = "gif" THEN contentType := "image/gif"
		ELSIF ext = "gz" THEN contentType := "application/gzip"
		END
	| "h":
		IF (ext = "html") OR (ext = "htm") THEN contentType := "text/html"
		END
	| "i":
		IF ext = "ico" THEN contentType := "image/x-icon"
		END
	| "j":
		IF (ext = "jpg") OR (ext = "jpeg") OR (ext = "jpe") THEN contentType := "image/jpeg"
		ELSIF ext = "js" THEN contentType := "text/javascript"
		ELSIF ext = "json" THEN contentType := "application/json"
		END
	| "m":
		IF (ext = "mpeg") OR (ext = "mpg") OR (ext = "mpe") THEN contentType := "video/mpeg"
		ELSIF ext = "mp4" THEN contentType := "video/mp4"
		ELSIF (ext = "midi") OR (ext = "mid") THEN contentType := "audio/x-midi"
		ELSIF ext = "mp2" THEN contentType := "audio/x-mpeg"
		ELSIF ext = "mov" THEN contentType := "video/quicktime"
		END
	| "p":
		IF ext = "pdf" THEN contentType := "application/pdf"
		ELSIF ext = "png" THEN contentType := "image/png"
		ELSIF (ext = "ps") OR (ext = "eps") THEN contentType := "application/postscript"
		END
	| "r":
		IF ext = "rtf" THEN contentType := "text/rtf"
		END
	| "s":
		IF ext = "shtml" THEN contentType := "text/html"
		ELSIF ext = "snd" THEN contentType := "audio/basic"
		END
	| "t":
		IF ext = "txt" THEN contentType := "text/plain"
		ELSIF (ext = "tif") OR (ext = "tiff") THEN contentType := "image/tiff"
		ELSIF ext = "tsv" THEN contentType := "text/tab-separated-values"
		END
	| "w":
		IF ext = "wmv" THEN contentType := "video/x-ms-wmv"
		END
	| "x":
		IF ext = "xml" THEN contentType := "text/xml"
		ELSIF ext = "xhtml" THEN contentType := "text/html"
		END
	| "z":
		IF ext = "zip" THEN contentType := "application/zip"
		END
	ELSE (* default *)
	END
END GetContentType;

PROCEDURE WriteLine(W: Files.Writer; IN s: ARRAY OF SHORTCHAR);
	VAR i: INTEGER; ch: CHAR;
BEGIN i := 0; ch := s[0];
	WHILE ch # 0X DO W.WriteByte(SHORT(SHORT(ORD(ch)))); INC(i); ch := s[i] END;
	W.WriteByte(0DH); W.WriteByte(0AH)
END WriteLine;

PROCEDURE EnumDir(D: Files.Locator; IN pathName: ARRAY OF CHAR): Files.File;
	VAR F: Files.File; W: Files.Writer; fileInfo: Files.FileInfo; locInfo: Files.LocInfo; pathEnc: HttpServers.SString;
BEGIN
	F := Files.dir.Temp();
	W := F.NewWriter(NIL);
	pathEnc := HttpServers.HtmlEncode(pathName);
	WriteLine(W, "<html>");
	WriteLine(W, "<head><title>Index of " + pathEnc + "</title></head>");
	WriteLine(W, '<body bgcolor="white">');
	WriteLine(W, "<h1>Index of " + pathEnc + "</h1>");
	WriteLine(W, "<hr/>");
	WriteLine(W, "<pre>");
	locInfo := Files.dir.LocList(D);
	WHILE locInfo # NIL DO
		WriteLine(W, '<a href="' 
			+ HttpServers.URLEncode(locInfo.name) + "/" + '">' 
			+ HttpServers.HtmlEncode(locInfo.name) + "/</a>");
		locInfo := locInfo.next
	END;
	fileInfo := Files.dir.FileList(D);
	WHILE fileInfo # NIL DO
		WriteLine(W, '<a href="' 
			+ HttpServers.URLEncode(fileInfo.name) + '">' 
			+ HttpServers.HtmlEncode(fileInfo.name) + "</a>");
		(* adding more info such as date and length would require aligned columns *)
		fileInfo := fileInfo.next
	END;
	WriteLine(W, "</pre>");
	WriteLine(W, "<hr/>");
	WriteLine(W, "</body>");
	WriteLine(W, "</html>");
	RETURN F
END EnumDir;

PROCEDURE (this: Continuation) Proceed (req: HttpServers.Request; res: HttpServers.Response);
	VAR size: INTEGER;
BEGIN
	size := SHORT(MIN(blkSize, this.nofBytesRemaining));
	this.R.ReadBytes(this.content, 0, size);
	res.SetContentPart(this.content, size);
	DEC(this.nofBytesRemaining, size);
	IF this.nofBytesRemaining = 0 THEN res.continuation := NIL END
END Proceed;

PROCEDURE BadRequest(VAR res: HttpServers.Response; msg: ARRAY OF CHAR);
BEGIN
	res.SetErrorResponse(HttpServers.STATUS_BadRequest, "Bad Request", msg);
END BadRequest;

PROCEDURE GetFirstRange(VAR res: HttpServers.Response; fileLen: LONGINT; range: HttpServers.SString;
											VAR first, len: LONGINT);
	VAR tok: HttpServers.STokenizer; last: LONGINT; rc: INTEGER;
		firstSStr, lastSStr: ARRAY 20 OF SHORTCHAR;
		firstStr, lastStr, totalStr: ARRAY 20 OF CHAR;
BEGIN
	tok.Connect(range, "-", ",");
	tok.Skip(LEN("bytes="));
	tok.NextPair(firstSStr, lastSStr);
	IF firstSStr # "" THEN
		Strings.StringToLInt(firstSStr$, first, rc);
		IF rc # 0 THEN BadRequest(res, "invalid first index in range: " + range^); RETURN END;
		IF lastSStr # "" THEN
			Strings.StringToLInt(lastSStr$, last, rc); ASSERT(rc = 0); ASSERT(last >= first);
			IF (rc # 0) OR (last >= first) THEN BadRequest(res, "invalid last index in range: " + range^); RETURN END;
			len := last + 1 - first;
		ELSE
			len := fileLen - first
		END 
	ELSE (* suffix spec *)
		Strings.StringToLInt(lastSStr$, len, rc);
		IF rc # 0 THEN BadRequest(res, "invalid suffix spec: " + range^); RETURN END;
		first := fileLen - len 
	END;
	Strings.IntToString(first, firstStr);
	Strings.IntToString(first + len - 1, lastStr);
	Strings.IntToString(fileLen, totalStr);
	res.SetField("Content-Range", SHORT("bytes "+ firstStr + "-" + lastStr + "/" + totalStr));
END GetFirstRange;

PROCEDURE ReturnFile(VAR res: HttpServers.Response; F: Files.File; contentType: ARRAY OF SHORTCHAR;
										range: HttpServers.SString);
	VAR len, size, first, last: LONGINT; rc: INTEGER; content: HttpServers.Content; R: Files.Reader; cntn: Continuation;
BEGIN
	IF range # NIL THEN (* return the first range only, otherwise a multipart response would be needed *)
		GetFirstRange(res, F.Length(), range, first, len);
		IF res.Error() THEN RETURN END
	ELSE
		first := 0; len := F.Length()
	END;
	R := F.NewReader(NIL);
	R.SetPos(first);
	IF len <= blkSize THEN (* handle small files immediately *)
		IF len > 0 THEN
			NEW(content, len); R.ReadBytes(content, 0, SHORT(len)); res.content := content
		END;
		res.SetContent(content, SHORT(len), contentType)
		(* do not close F explicitly, it may be used for another connection! *)
	ELSE (* large file, use continuation(s) *)
		NEW(cntn); cntn.R := R; cntn.nofBytesRemaining := len; NEW(cntn.content, blkSize);
		res.SetContent(NIL, len, contentType);
		res.SetContentPart(NIL, 0); res.continuation := cntn
	END;
	IF range = NIL THEN res.SetStatusOK 
	ELSE res.SetStatus(HttpServers.STATUS_PartialContent, "Partial Content")
	END
END ReturnFile;

PROCEDURE (this: Servlet) HandleRequest* (req: HttpServers.Request; res: HttpServers.Response);
	VAR F: Files.File; D: Files.Locator; pos, len: INTEGER; R: Files.Reader;
		lastCh: CHAR; W: Files.Writer; contentType: ARRAY 40 OF SHORTCHAR;
BEGIN
	F := NIL; D := NIL;
	Strings.Find(req.path, "..", 0, pos);
	IF (pos = 0) OR (pos > 0) & ((req.path[pos - 1] = "/")  OR (req.path[pos - 1] = "\")) THEN
		res.SetErrorResponse(HttpServers.STATUS_BadRequest, "Bad Request", "'..' not allowed");
		RETURN
	END;
	IF req.path$ = "" THEN
		IF this.indexPage # NIL THEN
			F := Files.dir.Old(this.wwwRoot, this.indexPage$, Files.shared)
		END;
		IF (F = NIL) &  this.enumDirs THEN D := this.wwwRoot END
	ELSE
		lastCh := req.path[LEN(req.path$) - 1];
		IF (lastCh = "/") OR (lastCh = "\") THEN
			IF this.indexPage # NIL THEN
				F := Files.dir.Old(this.wwwRoot.This(req.path), this.indexPage$, Files.shared)
			END;
			IF this.enumDirs THEN D := this.wwwRoot.This(req.path) END
		ELSE
			F := Files.dir.Old(this.wwwRoot, req.path$, Files.shared)
		END
	END;
	IF F # NIL THEN (* return content of file F *)
		GetContentType(F, contentType);
		ReturnFile(res, F, contentType, req.GetField("range"));
		res.SetField("Accept-Ranges", "bytes");
	ELSIF D # NIL THEN (* return content of directory D as html *)
		F := EnumDir(D, req.absPath);
		ReturnFile(res, F, "text/html; charset=utf-8", NIL)
	ELSE
		res.SetErrorResponse(HttpServers.STATUS_NotFound, "Not Found", req.absPath + " not found")
		(*with SetStatus(HttpServers.STATUS_NotFound) an empty page is displayed in Chrome *)
	END
END HandleRequest;

PROCEDURE (this: FaviconServlet) HandleRequest* (req: HttpServers.Request; res: HttpServers.Response);
	VAR F: Files.File;
BEGIN
	IF req.path^ = "" THEN
		F := Files.dir.Old(this.dir, this.name$, Files.shared);
		IF F # NIL THEN ReturnFile(res, F, "", NIL)
		ELSE res.SetErrorResponse(HttpServers.STATUS_NotFound, "Not Found", "cannot open favicon")
		END
	ELSE
		res.SetErrorResponse(HttpServers.STATUS_BadRequest, "Bad Request", "expected URI: /favicon.ico");
	END
END HandleRequest;

END HttpWeb.