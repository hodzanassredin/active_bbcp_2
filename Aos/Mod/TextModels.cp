MODULE AosTextModels;(**
	AUTHOR: Shelin Anton, 2023
	PURPOSE: TextModels wrapper
*)


IMPORT Streams := CryptoAosStreams, TextModels, AO := CryptoAosCompat, SYSTEM;

CONST 
	WriteError = 2907;
	DefaultWriterSize = 4096;
	DefaultReaderSize = 4096;
	ReadTimeoutSeconds = 10;

TYPE
	Bytes = ARRAY OF BYTE;

	Reader* = POINTER TO RECORD (Streams.Reader)	
			r : TextModels.Reader;
		END;
	ReaderReceiver = POINTER TO RECORD(Streams.Receiver) reader: Reader END;
	(** Writer for buffered writing of a stream via Streams.Write* procedures.  See OpenWriter. *)
	Writer* = POINTER TO RECORD (Streams.Writer)	(** not sharable between multiple processes *)
			w : TextModels.Writer;
		END;
	WriterSender = POINTER TO RECORD(Streams.Sender) writer: Writer END;

		PROCEDURE (SELF : Reader) Receive(VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER), NEW;
			VAR ch: CHAR;
		BEGIN
			len := 0;
			WHILE (~SELF.r.eot) & (len < size) DO
				SELF.r.ReadChar(ch);
				buf[ofs + len] := SHORT(ch);
				INC(len);
			END;
			IF len >= min THEN res := Streams.Ok ELSE res := Streams.EOF (* end of file *) END
		END Receive;

		PROCEDURE  (SELF : Reader) CanSetPos*() : BOOLEAN;
		BEGIN
			RETURN TRUE;
		END CanSetPos;

		PROCEDURE  (SELF : Reader) SetPos*(pos : Streams.Position);
		BEGIN
			SELF.r.SetPos(SHORT(pos));
		END SetPos;
		
		PROCEDURE (SELF: ReaderReceiver) Receive (VAR buf : ARRAY OF SHORTCHAR; ofs, size, min : AO.SIZE; VAR len : AO.SIZE; VAR res : INTEGER);
        BEGIN
			SELF.reader.Receive(buf, ofs, size, min, len, res);
        END Receive;

		PROCEDURE  (SELF : Reader) InitTextModelReader*(r : TextModels.Reader; pos: Streams.Position), NEW;
			VAR rr : ReaderReceiver;
		BEGIN
			ASSERT(r # NIL);

			SELF.r := r;
			NEW(rr); rr.reader := SELF;
			SELF.InitReader(rr, DefaultReaderSize);
			SELF.received := pos; (* this effects that Streams.Reader.Pos() returns the correct location in the file *)
		END InitTextModelReader;
		
		PROCEDURE (SELF : Writer)  Send(IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER), NEW;
		VAR lenWriten : INTEGER;
		BEGIN
			
			
			WHILE len > 0 DO
				SELF.w.WriteChar(LONG(buf[ofs]));
				INC(ofs);	
			   INC(lenWriten);
				DEC(len);
			END;

			res := Streams.Ok
		END Send;
		
	PROCEDURE (SELF: WriterSender) Send* (IN buf : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; propagate : BOOLEAN; VAR res : INTEGER);
        BEGIN
                SELF.writer.Send(buf, ofs, len, propagate, res);
        END Send;

		PROCEDURE (SELF : Writer) CanSetPos*() : BOOLEAN;
		BEGIN
			RETURN TRUE;
		END CanSetPos;

		PROCEDURE (SELF : Writer) SetPos*(pos : Streams.Position);
		BEGIN
			SELF.w.SetPos(SHORT(pos));
		END SetPos;

		PROCEDURE (SELF : Writer) Pos*(): Streams.Position;
		BEGIN
			HALT(123);
			RETURN -1;
		END Pos;

		PROCEDURE (SELF : Writer) InitTextModelWriter*(w: TextModels.Writer; pos: Streams.Position), NEW;
			VAR ws:WriterSender;
		BEGIN
			ASSERT(w # NIL);
			SELF.w := w;
			NEW(ws); ws.writer := SELF;
			SELF.InitWriter(ws, DefaultWriterSize);
		END InitTextModelWriter;
		
		PROCEDURE OpenWriter*(VAR b: Writer; s: TextModels.Writer; pos: Streams.Position);
		BEGIN
			ASSERT(s#NIL);
			NEW(b) ;b.InitTextModelWriter(s, pos)
		END OpenWriter;
		
		PROCEDURE OpenReader*(VAR b: Reader; s: TextModels.Reader; pos: Streams.Position);
		BEGIN
			NEW(b) ;b.InitTextModelReader(s, pos)
		END OpenReader;

END AosTextModels.