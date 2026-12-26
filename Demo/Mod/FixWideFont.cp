MODULE DemoFixWideFont;
(** Проверка: имя шрифта с символами выше 0FFX при записи. TextModels.Attributes.Externalize и Views.WriteFont
	писали typeface через WriteXString — только младший байт каждого символа; имя "Шрифт" читалось обратно
	как мусор (у Windows lfFaceName широкий). Консольный Fonts.dir возвращает один шрифт на всё, поэтому здесь
	ставится свой каталог, который хранит имя как есть. До правки — "FAILED" у кириллического имени;
	после — "ok" для Latin-1 и кириллицы, и Latin-1 имя записано байт в байт как прежде (версия 0). *)

	IMPORT Files, Fonts, Stores, Views, TextModels, Properties, Log;

	TYPE
		Font = POINTER TO RECORD (Fonts.Font) END;
		Directory = POINTER TO RECORD (Fonts.Directory) END;

	VAR fails: INTEGER;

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

	PROCEDURE Report (IN what, face: ARRAY OF CHAR; ok: BOOLEAN);
	BEGIN
		Log.String(what); Log.String(" '"); Log.String(face); Log.String("': ");
		IF ok THEN Log.String("ok") ELSE Log.String("FAILED"); INC(fails) END;
		Log.Ln
	END Report;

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
		Report("Views.WriteFont/ReadFont", face, ~rd.cancelled & (g.typeface = face) & (g.size = f.size)
			& (g.style = f.style) & (g.weight = f.weight));
		IF latin1 THEN	(* the old format, byte for byte *)
			old := Files.dir.Temp(); wr0.ConnectTo(old); wr0.SetPos(0);
			wr0.WriteVersion(0); wr0.WriteInt(0); wr0.WriteXString(f.typeface); wr0.WriteInt(f.size);
			wr0.WriteSet(f.style); wr0.WriteXInt(f.weight);
			Report("Views.WriteFont old format", face, SameBytes(file, old))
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
		Report("TextModels.Attributes Externalize/Internalize", face,
			~rd.cancelled & ~(b IS TextModels.AlienAttributes) & (b.font.typeface = face) & (b.font.size = a.font.size))
	END CheckAttr;

	PROCEDURE Do*;
		VAR d: Directory; old: Fonts.Directory;
	BEGIN
		fails := 0; old := Fonts.dir;
		NEW(d); Fonts.SetDir(d);
		CheckFont("Arial", TRUE); CheckFont("Ärial Ünicode", TRUE); CheckFont("Шрифт", FALSE);
		CheckAttr("Arial"); CheckAttr("Ärial Ünicode"); CheckAttr("Шрифт");
		Fonts.SetDir(old);
		IF fails = 0 THEN Log.String("all ok") ELSE Log.String("FAILED: "); Log.Int(fails) END;
		Log.Ln
	END Do;

END DemoFixWideFont.
