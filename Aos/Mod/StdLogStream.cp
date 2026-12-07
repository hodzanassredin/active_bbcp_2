MODULE AosStdLogStream;(**
	AUTHOR: Shelin Anton, 2023
	PURPOSE: BB StdLog aos wrapper
*)

IMPORT Streams := CryptoAosStreams, AO := CryptoAosCompat, SYSTEM, StdLog;

CONST 
	WriteError = 2907;
	DefaultWriterSize = 4096;
	DefaultReaderSize = 4096;

TYPE
	Bytes = ARRAY OF BYTE;

	(** Writer for buffered writing of a file via Streams.Write* procedures.  See OpenWriter. *)
	Writer* = POINTER TO RECORD (Streams.Writer)	(** not sharable between multiple processes *)
	END;
	WriterSender = POINTER TO RECORD(Streams.Sender) writer: Writer END;

VAR 
		out-, error- : Writer;	
	
	
		PROCEDURE (SELF : Writer)  Send(IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER), NEW;

		BEGIN
			AO.LogBuffer(buf, ofs,len);

			res := Streams.Ok
		END Send;
		
	PROCEDURE (SELF: WriterSender) Send* (IN buf : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; propagate : BOOLEAN; VAR res : INTEGER);
        BEGIN
                SELF.writer.Send(buf, ofs, len, propagate, res);
        END Send;

		PROCEDURE (SELF : Writer) CanSetPos*() : BOOLEAN;
		BEGIN
			RETURN FALSE;
		END CanSetPos;

		PROCEDURE (SELF : Writer) InitLogWriter*(), NEW;
			VAR ws:WriterSender;
		BEGIN
			NEW(ws); ws.writer := SELF;
			SELF.InitWriter(ws, DefaultWriterSize);
		END InitLogWriter;
		
		PROCEDURE OpenWriter*(VAR b: Writer);
		BEGIN
			NEW(b) ;b.InitLogWriter()
		END OpenWriter; 

BEGIN

OpenWriter(out);
OpenWriter(error)

END AosStdLogStream.