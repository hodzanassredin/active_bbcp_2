(* Aos, Copyright 2001, Pieter Muller, ETH Zurich *)

MODULE HttpTools; (** AUTHOR "TF"; PURPOSE "HTTP download tool"; *)


	

	IMPORT Files := CryptoAosFileStreams, WebHTTP := HttpParser, WebHTTPClient := HttpClient, Streams := CryptoAosStreams, TFLog := AosTFLog, AO := CryptoAosCompat, IP := CryptoAosIP, AosStdLogStream, AosTextModels, TextModels, TextViews, Views;

	VAR
		log: TFLog.Log;

	PROCEDURE GetView* (url: ARRAY OF CHAR);
		VAR
			t: TextModels.Model; w: TextModels.Writer;
			tw: AosTextModels.Writer;
			reader : Streams.Reader;
			client : WebHTTPClient.HTTPConnection;
			res, i : INTEGER;
			ch : SHORTCHAR;
	BEGIN
		NEW(client);client.New();
		log.Enter;
		log.TimeStamp;
		log.String("GET ");
		log.String(SHORT(url));
		
		client.Get(SHORT(url), TRUE, reader, res);
		client.requestHeader.useragent := "Mozilla/5.0";
		log.String(" - ");
		log.Int(client.responseHeader.statuscode, 5);
		log.String(client.responseHeader.reasonphrase);
		IF res = WebHTTPClient.Ok THEN
			t := TextModels.dir.New();
			w := t.NewWriter(NIL);
			AosTextModels.OpenWriter(tw, w, 0);
			WHILE reader.res = Streams.Ok DO
				reader.Char(ch);
				tw.Char(ch)
			END;
			tw.Update;
			Views.OpenAux(TextViews.dir.New(t), "Response");
		END;
		client.Close;
		log.Exit;
	END GetView;

	PROCEDURE Cleanup;

	BEGIN
		log.Close
	END Cleanup;

BEGIN
	NEW(log); log.Init("WebHTTPTools"); log.SetLogToOut(TRUE);
CLOSE
	Cleanup
END HttpTools.

"HttpTools.GetView('https://www.microsoft.com/')"

