MODULE DevLibrarian;
(**
	project	= "BlackBox 2.0, new module"
	organizations	= "Oberon microsystems, BBWFC, OberonCore, BBCP Team"
	contributors	= "Oberon microsystems, I.A. Denisov"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)

	IMPORT Librarian, Strings, Files;

	TYPE
		DevLibrarian = POINTER TO RECORD (Librarian.Librarian)
			from, to: Files.Locator;
			modDirectory: ARRAY 64 OF CHAR
		END;

	PROCEDURE (lib: DevLibrarian) SplitName (IN name: ARRAY OF CHAR; VAR head, tail: ARRAY OF CHAR);
		VAR i, j: INTEGER; ch, lch: CHAR;
	BEGIN
		i := 0; ch := name[0];
		IF ch # 0X THEN
			REPEAT
				head[i] := ch; lch := ch; INC(i); ch := name[i]
			UNTIL (ch = 0X) OR (ch = ".") OR Strings.IsUpper(ch) & ~Strings.IsUpper(lch);
			IF ch = "." THEN i := 0; ch := name[0] END;
			head[i] := 0X; j := 0;
			WHILE ch # 0X DO tail[j] := ch; INC(i); INC(j); ch := name[i] END;
			tail[j] := 0X;
			IF tail = "" THEN tail := head$; head := "System" END;
		ELSE
			head := "System"; tail := ""
		END
	END SplitName;

	PROCEDURE (lib: DevLibrarian) GetSpec (IN mod, cat: ARRAY OF CHAR; OUT loc: Files.Locator; OUT name: Files.Name);
		VAR head, tail: ARRAY 256 OF CHAR; fi: Files.FileInfo; modLoc: Files.Locator;
			dir: ARRAY 64 OF CHAR; i, j: INTEGER;
		
		PROCEDURE FileExists (filesInfoList: Files.FileInfo; IN name: ARRAY OF CHAR): BOOLEAN;
			VAR fi: Files.FileInfo;
		BEGIN
			fi := filesInfoList;
			WHILE (fi # NIL) & (fi.name # name) DO fi := fi.next END;
			RETURN fi # NIL
		END FileExists;
	
	BEGIN
		lib.SplitName(mod, head, tail);
		
		IF cat = "Code" THEN
			loc := lib.to.This(head);
			loc := loc.This("Code"); name := tail + ".ocf"
		ELSIF cat = "Mod" THEN
			loc := lib.from.This(head);
			(* Фильтр — цепочка каталогов-вариантов через ":" ("Mod64Active:Mod64"):
			   берётся первый, где есть исходник; затем <Sub>/Mod. Фильтр без ":"
			   работает как раньше. *)
			name := ""; i := 0;
			WHILE (name = "") & (lib.modDirectory[i] # 0X) DO
				j := 0;
				WHILE (lib.modDirectory[i] # 0X) & (lib.modDirectory[i] # ":") DO
					dir[j] := lib.modDirectory[i]; INC(i); INC(j)
				END;
				dir[j] := 0X;
				IF lib.modDirectory[i] = ":" THEN INC(i) END;
				IF dir # "" THEN
					modLoc := loc.This(dir);
					fi := Files.dir.FileList(modLoc);
					IF FileExists(fi, tail + ".odc") THEN
						name := tail + ".odc"; loc := modLoc
					ELSIF FileExists(fi, tail + ".cp") THEN
						name := tail + ".cp"; loc := modLoc
					END
				END
			END;
			IF name = "" THEN
				loc := loc.This("Mod");
				fi := Files.dir.FileList(loc);
				IF FileExists(fi, tail + ".odc") THEN
					name := tail + ".odc"
				ELSIF FileExists(fi, tail + ".cp") THEN
					name := tail + ".cp"
				ELSE
					name := tail + ".odc"
				END
			END
		ELSIF cat = "Sym" THEN
			loc := lib.to.This(head);
			loc := loc.This("Sym"); name := tail + ".osf"
		ELSIF cat = "Docu" THEN
			loc := lib.from.This(head);
			loc := loc.This("Docu"); name := tail + ".odc"
		ELSIF cat = "Rsrc" THEN
			loc := lib.from.This(head);
			loc := loc.This("Rsrc"); name := tail + ".odc"
		ELSIF cat = "Root" THEN
			loc := lib.from; name := "";
		ELSE
			loc := loc.This(cat); name := tail + ".odc"
		END;
		lib.res := 0
	END GetSpec;

	(* i-й (с нуля) каталог-вариант цепочки фильтра, имя которого оканчивается на
	   "Active" (ADR 0070): компилятор добавляет такие каталоги к <Sub>/Mod при обходе
	   подсистемы, чтобы модуль, которого нет в Mod, но есть в ModActive, попал в
	   список. FALSE — больше нет или фильтр не цепочка DevLibrarian. *)
	PROCEDURE ActiveDir* (i: INTEGER; OUT dir: ARRAY OF CHAR): BOOLEAN;
		VAR lib: DevLibrarian; p, j, n: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		dir := "";
		IF Librarian.lib IS DevLibrarian THEN
			lib := Librarian.lib(DevLibrarian); p := 0; n := 0;
			WHILE lib.modDirectory[p] # 0X DO
				j := 0;
				WHILE (lib.modDirectory[p] # 0X) & (lib.modDirectory[p] # ":") DO
					name[j] := lib.modDirectory[p]; INC(p); INC(j)
				END;
				name[j] := 0X;
				IF lib.modDirectory[p] = ":" THEN INC(p) END;
				IF (j > 6) & (name[j - 1] = "e") & (name[j - 2] = "v") & (name[j - 3] = "i")
						& (name[j - 4] = "t") & (name[j - 5] = "c") & (name[j - 6] = "A") THEN
					IF n = i THEN dir := name$; RETURN TRUE END;
					INC(n)
				END
			END
		END;
		RETURN FALSE
	END ActiveDir;

	PROCEDURE NewLibrarian* (from, to: Files.Locator; modDirectory: ARRAY OF CHAR);
		VAR librarian: DevLibrarian;
	BEGIN
		IF modDirectory # "" THEN
			NEW(librarian);
			librarian.from := from;
			librarian.to := to;
			librarian.modDirectory := modDirectory$;
			Librarian.SetLib(librarian)
		END
	END NewLibrarian;

	PROCEDURE EnableDevLib* (directory, filter: ARRAY OF CHAR);
	BEGIN
		NewLibrarian(Files.dir.This(""), Files.dir.This(directory), filter);
	END EnableDevLib;

	PROCEDURE DisableDevLib*;
	BEGIN
		Librarian.SetLib(Librarian.stdLib);
	END DisableDevLib;

CLOSE
	(* ADR 0119: библиотекарь своего типа в Librarian.lib после выгрузки указывал бы на описатель выгруженного
	   модуля; прежний вернуть нечем, по умолчанию — stdLib *)
	IF Librarian.lib IS DevLibrarian THEN Librarian.SetLib(Librarian.stdLib) END
END DevLibrarian.

