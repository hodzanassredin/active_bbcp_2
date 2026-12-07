MODULE HttpProbe;
IMPORT HttpClient, CryptoAosStreams, StdLog, Services, HttpCmds;

PROCEDURE Get* (url: ARRAY OF CHAR);
	VAR h: HttpClient.HTTPConnection; r: CryptoAosStreams.Reader; res, n: INTEGER; u: ARRAY 512 OF SHORTCHAR; ch: SHORTCHAR;
BEGIN
	u := SHORT(url$);
	NEW(h); h.New;
	h.Get(u, TRUE, r, res);
	StdLog.String("res="); StdLog.Int(res); StdLog.Ln;
	IF res = 0 THEN
		n := 0;
		WHILE (r.res = 0) & (n < 400) DO ch := r.Get(); StdLog.Char(CHR(ORD(ch))); INC(n) END;
		StdLog.Ln
	END;
	h.Close
END Get;

PROCEDURE Serve*;
BEGIN
	HttpCmds.NewServer; HttpCmds.RegEchoServlet("/echo"); HttpCmds.Start("CommTCP", "0.0.0.0:18931");
	StdLog.String("started"); StdLog.Ln
END Serve;
END HttpProbe.
