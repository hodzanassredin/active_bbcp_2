MODULE HttpProbe2;
IMPORT CommStreams, StdLog;
PROCEDURE T* (a: ARRAY OF CHAR);
	VAR s: CommStreams.Stream; res, w, r, i: INTEGER; b: ARRAY 2000 OF BYTE; q: ARRAY 100 OF CHAR;
BEGIN
	CommStreams.NewStream("CryptoTLSStream", "0.0.0.0:0", a + ":443", s, res);
	StdLog.String("conn="); StdLog.Bool(s.IsConnected()); StdLog.Ln;
	q := "GET / HTTP/1.0" + 0DX + 0AX + "Host: " + a + 0DX + 0AX + 0DX + 0AX;
	FOR i := 0 TO LEN(q$) - 1 DO b[i] := SHORT(SHORT(ORD(q[i]))) END;
	s.WriteBytes(b, 0, LEN(q$), w);
	s.ReadBytes(b, 0, 300, r);
	StdLog.String("read="); StdLog.Int(r); StdLog.Ln;
	FOR i := 0 TO r - 1 DO StdLog.Char(CHR(b[i])) END; StdLog.Ln;
	StdLog.String("conn="); StdLog.Bool(s.IsConnected()); StdLog.Ln
END T;
END HttpProbe2.
