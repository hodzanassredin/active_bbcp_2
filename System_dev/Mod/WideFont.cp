MODULE System_devWideFont;
(** А22: имя шрифта с символами выше 0FFX при записи. TextModels.Attributes.Externalize и Views.WriteFont
	писали typeface через WriteXString — только младший байт; кириллическое имя читалось обратно мусором.
	Консольный Fonts.dir возвращает один шрифт на всё, поэтому ставится свой каталог, хранящий имя как есть.
	Latin-1 имя должно писаться прежним форматом (версия 0) байт в байт. *)

	IMPORT Files, Fonts, Stores, Views, TextModels, Properties, UnitAssert;

	TYPE
		Font = POINTER TO RECORD (Fonts.Font) END;
		Directory = POINTER TO RECORD (Fonts.Directory) END;

	PROCEDURE (f: Font) GetBounds (OUT asc, dsc, w: INTEGER);
	BEGIN asc := 10; dsc := 2; w := 8
	END GetBounds;

	PROCEDURE (f: Font) StringWidth (IN s: ARRAY OF CHAR): INTEGER;
	BEGIN RETURN 8 * LEN(s$)
	END StringWidth;

	PROCEDURE (f: Font) SStringWidth (IN s: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN RETURN 8 * LEN(s$)
	END SStringWidth;

	PROCEDURE (f: Font) IsAlien (): BOOLEAN;
	BEGIN RETURN FALSE
	END IsAlien;

	PROCEDURE (d: Directory) This (typeface: Fonts.Typeface; size: INTEGER; style: SET; weight: INTEGER): Fonts.Font;
		VAR f: Font;
	BEGIN NEW(f); f.Init(typeface, size, style, weight); RETURN f
	END This;

	PROCEDURE (d: Directory) Default (): Fonts.Font;
	BEGIN RETURN d.This("Default", 10 * Fonts.point, {}, Fonts.normal)
	END Default;

	PROCEDURE (d: Directory) TypefaceList (): Fonts.TypefaceInfo;
	BEGIN RETURN NIL
	END TypefaceList;

	PROCEDURE SameBytes (a, b: Files.File): BOOLEAN;
		VAR ra, rb: Files.Reader; x, y: BYTE;
	BEGIN
		IF a.Length() # b.Length() THEN RETURN FALSE END;
		ra := a.NewReader(NIL); ra.SetPos(0); rb := b.NewReader(NIL); rb.SetPos(0);
		WHILE ~ra.eof DO
			ra.ReadByte(x); rb.ReadByte(y);
			IF x # y THEN RETURN FALSE END
		END;
		RETURN TRUE
	END SameBytes;

	PROCEDURE CheckFont (IN face: Fonts.Typeface; latin1: BOOLEAN);
		VAR file, old: Files.File; wr, wr0: Stores.Writer; rd: Stores.Reader; f, g: Fonts.Font;
	BEGIN
		f := Fonts.dir.This(face, 12 * Fonts.point, {Fonts.italic}, Fonts.bold);
		file := Files.dir.Temp(); wr.ConnectTo(file); wr.SetPos(0);
		Views.WriteFont(wr, f);
		rd.ConnectTo(file); rd.SetPos(0);
		Views.ReadFont(rd, g);
		UnitAssert.True(~rd.cancelled & (g.typeface = face) & (g.size = f.size)
			& (g.style = f.style) & (g.weight = f.weight), "Views.WriteFont/ReadFont: " + face);
		IF latin1 THEN	(* the old format, byte for byte *)
			old := Files.dir.Temp(); wr0.ConnectTo(old); wr0.SetPos(0);
			wr0.WriteVersion(0); wr0.WriteInt(0); wr0.WriteXString(f.typeface); wr0.WriteInt(f.size);
			wr0.WriteSet(f.style); wr0.WriteXInt(f.weight);
			UnitAssert.True(SameBytes(file, old), "Views.WriteFont, прежний формат: " + face)
		END
	END CheckFont;

	PROCEDURE CheckAttr (IN face: Fonts.Typeface);
		VAR file: Files.File; wr: Stores.Writer; rd: Stores.Reader; a, b: TextModels.Attributes;
			p: Properties.StdProp;
	BEGIN
		NEW(p); p.valid := {Properties.typeface, Properties.size}; p.known := p.valid;
		p.typeface := face; p.size := 12 * Fonts.point;
		NEW(a); a.InitFromProp(p);
		file := Files.dir.Temp(); wr.ConnectTo(file); wr.SetPos(0);
		TextModels.WriteAttr(wr, a);
		rd.ConnectTo(file); rd.SetPos(0);
		TextModels.ReadAttr(rd, b);
		UnitAssert.True(~rd.cancelled & ~(b IS TextModels.AlienAttributes) & (b.font.typeface = face) & (b.font.size = a.font.size),
			"TextModels.Attributes Externalize/Internalize: " + face)
	END CheckAttr;

	PROCEDURE Check (IN face: Fonts.Typeface; latin1: BOOLEAN);
		VAR d: Directory; old: Fonts.Directory;
	BEGIN
		old := Fonts.dir; NEW(d); Fonts.SetDir(d);
		CheckFont(face, latin1); CheckAttr(face);
		Fonts.SetDir(old)
	END Check;

	PROCEDURE TestAscii*;
	BEGIN
		Check("Arial", TRUE)
	END TestAscii;

	PROCEDURE TestLatin1*;
	BEGIN
		Check("Ärial Ünicode", TRUE)
	END TestLatin1;

	PROCEDURE TestWide*;
	BEGIN
		Check("Шрифт", FALSE)
	END TestWide;

END System_devWideFont.
