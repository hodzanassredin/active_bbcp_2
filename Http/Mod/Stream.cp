MODULE HttpStream;

	

	IMPORT CommStreams, Dialog, WebHTTP := HttpParser, Strings, Files, Log;

	CONST
		TcpProtocol = "CommTCP";
		TlsProtocolCrypto = "CryptoTLSStream";
		TlsProtocolOpenssl = "HttpCommSSL";
		Ok = 0;
		BadUrl = 1;
		HttpProtocol *= "http";
		HttpsProtocol* = "https";
		
		

	VAR 
		TlsProvider*: ARRAY 64 OF SHORTCHAR;
		logSynch, logForce : BOOLEAN;
	
	PROCEDURE CheckFileExists(name : ARRAY OF CHAR): BOOLEAN;
		VAR loc: Files.Locator;fname: Files.Name;
		
			PROCEDURE PathToFileSpec (IN path: ARRAY OF CHAR; OUT loc: Files.Locator; OUT name: Files.Name);
				VAR i, j: INTEGER; ch: CHAR;
			BEGIN
				i := 0; j := 0; loc := Files.dir.This("");
				WHILE (loc.res = 0) & (i < LEN(path) - 1) & (j < LEN(name) - 1) & (path[i] # 0X) DO
					ch := path[i]; INC(i);
					IF (j > 0) & (ch = "/") THEN name[j] := 0X; j := 0; loc := loc.This(name)
					ELSE name[j] := ch; INC(j)
					END
				END;
				IF path[i] = 0X THEN name[j] := 0X ELSE loc.res := 1; name := "" END
			END PathToFileSpec;
			
		
	
	BEGIN
		PathToFileSpec(name, loc, fname); 
		RETURN Files.dir.Old(loc, fname, TRUE) # NIL;
	END CheckFileExists;

	PROCEDURE NewStream* (IN protocol, host: ARRAY OF SHORTCHAR; port: INTEGER; OUT res: INTEGER): CommStreams.Stream;
		VAR localAdr, remoteAdr: ARRAY 256 OF SHORTCHAR;
			portStr: ARRAY 256 OF CHAR;
			stream: CommStreams.Stream;
	BEGIN
		localAdr := "0.0.0.0:0";
		Strings.IntToString(port, portStr);
		remoteAdr := host + ":" + SHORT(portStr);
		IF (protocol = HttpProtocol) OR (port = WebHTTP.HTTPPort) THEN
			CommStreams.NewStream(TcpProtocol, LONG(localAdr), LONG(remoteAdr), stream, res);
		ELSE
			IF TlsProvider$ = 'HttpCommSSL' THEN
				(*CommSSL.SetClientCtx(SHORT(certFile), SHORT(keyFile));*)
			END;
			CommStreams.NewStream(TlsProvider$, LONG(localAdr), LONG(remoteAdr), stream, res);
		END;
		IF res = CommStreams.done THEN
			ASSERT(stream # NIL);
			(* probe: TLS stream not yet connected *)
		END;
		res := Ok;

		RETURN stream;
	END NewStream;
	
BEGIN
	logSynch := Log.synch; logForce := Log.force;
	 Log.synch := FALSE; Log.force := FALSE; 

	TlsProvider := TlsProtocolCrypto;
	IF Dialog.platform = Dialog.windows THEN
		IF CheckFileExists("libssl32.dll") & CheckFileExists("libeay32.dll") THEN
			TlsProvider := TlsProtocolOpenssl;
		ELSE
			Log.String("WARNING: Can't use OpenSSL provider. Files libssl32.dll and libeay32.dll  ARE NOT COPIED. You need to copy them from Http module dir to the BlackBox working directory")
		END;

	END;
	
	Log.synch := logSynch; Log.force := logForce;

END HttpStream.

