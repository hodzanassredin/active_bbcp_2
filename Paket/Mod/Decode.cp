MODULE PaketDecode;
(**
	Раскодирование пакета Paket (StdCoder.Decode) без GUI: из консоли.
	PaketDecode.File("Dir", "name.txt") — файл <каталог установки>/Dir/name.txt;
	файлы пакета ложатся по путям, записанным в самом пакете (Ogl/Mod/..., Sdl2/Mod/...),
	относительно каталога, из которого запущен blackbox-console.
**)

	IMPORT Files, Stores, Converters, TextModels, TextViews, StdTextConv, StdCoder, StdLog, DevSelectors;

	PROCEDURE File* (dir, name: ARRAY OF CHAR);
		VAR loc: Files.Locator; f: Files.File; fn: Files.Name; s: Stores.Store; text: TextModels.Model;
	BEGIN
		loc := Files.dir.This(dir);
		fn := name$; f := Files.dir.Old(loc, fn, Files.shared);
		IF f = NIL THEN StdLog.String("PaketDecode: нет файла " + dir + "/" + name); StdLog.Ln; RETURN END;
		StdTextConv.ImportText(f, s);
		IF (s = NIL) OR ~(s IS TextViews.View) THEN StdLog.String("PaketDecode: не текст"); StdLog.Ln; RETURN END;
		text := s(TextViews.View).ThisModel();
		StdCoder.askOption := FALSE;
		StdCoder.DecodeAllFromText(text, 0, FALSE);
		StdLog.String("PaketDecode: готово " + name); StdLog.Ln
	END File;

	PROCEDURE Find (IN imp: ARRAY OF CHAR): Converters.Converter;
		VAR c: Converters.Converter;
	BEGIN
		c := Converters.list;
		WHILE (c # NIL) & (c.imp # imp) DO c := c.next END;
		RETURN c
	END Find;

	PROCEDURE ToUtf8* (dir, selTitle, selEntry: ARRAY OF CHAR);
	(** Каждому <dir>/X.odc — текстовый <dir>/X.utf8 (расширение потом меняют на .cp снаружи).
		selTitle/selEntry ("os", "lin") — переключатель DevSelectors, как в CompileThis X(os:lin); "" — без него. *)
		VAR loc: Files.Locator; fi: Files.FileInfo; name: Files.Name; n, k: INTEGER;
			imp, exp: Converters.Converter; s: Stores.Store;
	BEGIN
		IF Find("StdTextConv.ImportUtf8") = NIL THEN
			Converters.Register("StdTextConv.ImportUtf8", "StdTextConv.ExportUtf8", "TextViews.View", "utf8", {Converters.importAll})
		END;
		imp := Find("Documents.ImportDocument"); exp := Find("StdTextConv.ImportUtf8");
		IF (imp = NIL) OR (exp = NIL) THEN StdLog.String("PaketDecode: нет конвертеров"); StdLog.Ln; RETURN END;
		loc := Files.dir.This(dir); fi := Files.dir.FileList(loc); n := 0;
		WHILE fi # NIL DO
			k := LEN(fi.name$);
			IF (k > 4) & (fi.name[k - 4] = ".") & (fi.name[k - 3] = "o") & (fi.name[k - 2] = "d") & (fi.name[k - 1] = "c") THEN
				name := fi.name$; name[k - 4] := 0X; s := NIL;
				Converters.Import(loc, fi.name, imp, s);
				IF (s # NIL) & (s IS TextViews.View) THEN
					IF selTitle # "" THEN DevSelectors.ChangeTo(s(TextViews.View).ThisModel(), selTitle, selEntry) END;
					Converters.Export(loc, name, exp, s(TextViews.View)); INC(n)
				ELSE StdLog.String("PaketDecode: не текст " + fi.name); StdLog.Ln
				END
			END;
			fi := fi.next
		END;
		StdLog.String("PaketDecode: utf8 "); StdLog.Int(n); StdLog.Ln
	END ToUtf8;

END PaketDecode.
