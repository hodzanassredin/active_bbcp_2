MODULE StdMenuTool;
(**
	project	= "BlackBox 2.0"
	organization	= "www.oberon.ch, blackbox.oberon.org"
	contributors	= "Oberon microsystems, Anton Dmitriev"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)

	IMPORT
		Kernel, Files, Fonts, Ports, Models, Stores, Views, Dialog, Properties, Containers,
		Documents, StdLinks, StdCmds, StdDialog, Strings, 
		TextModels, TextMappers, TextViews, TextControllers;

	CONST
		char = TextMappers.char; string = TextMappers.string; keyword = 100;
		menuFile = "Menus"; rsrcDir = "Rsrc"; sysDir = "System";
		
	TYPE
		LangNotifier = POINTER TO RECORD (Dialog.LangNotifier) END;
		
		Directory* = POINTER TO ABSTRACT RECORD END;
		ShortcutMatcher* = ABSTRACT RECORD END;
		
	VAR
		noerr, showerr, gen: BOOLEAN;
		includes: Files.LocInfo;
		langNotifier: LangNotifier;
		
		dir-: Directory;
		encodeShortcut*: PROCEDURE (IN shortcut: ARRAY OF CHAR; OUT code: INTEGER);
	
	
	PROCEDURE (VAR m: ShortcutMatcher) Match* (it: StdDialog.Item; code: INTEGER; mod: SET): BOOLEAN, NEW, ABSTRACT;
	(** Returns TRUE if it matches some criteria. The criteria is to be specified by extenders. This is intended to check shortcut matches - that is, check if it's shortcut matches the most recently pressed key *)
	
	PROCEDURE (d: Directory) FirstMatch* (VAR m: ShortcutMatcher): StdDialog.Item, NEW, ABSTRACT;
	(** Returns the first Item that matches some criteria thru m *)
	PROCEDURE (d: Directory) Execute* (it: StdDialog.Item), NEW, ABSTRACT;
	PROCEDURE (d: Directory) AddSeparator*, NEW, ABSTRACT;
	PROCEDURE (d: Directory) AddItem* (IN item, cmd, shortcut, filter: Dialog.String), NEW, ABSTRACT;
	PROCEDURE (d: Directory) Open* (IN menu: Dialog.String; IN category: Stores.TypeName), NEW, ABSTRACT;
	(** Start forming a new menu *)
	PROCEDURE (d: Directory) Close*, NEW, ABSTRACT;
	(** Finish forming the menu being formed since last Open *)
	(* Redundant? A next Open and final InitMenus is siffucient to detect the end of menu formation *)
	PROCEDURE (d: Directory) DeleteAll*, NEW, ABSTRACT;
	(** Deletes all menus and items *)
	PROCEDURE (d: Directory) InitMenus*, NEW, ABSTRACT;
	(** To be called after all menu items have been entered into the menu (that is, the menu is formed) *)
	PROCEDURE (d: Directory) RevalidateGuards*, NEW, ABSTRACT;
	(** All item guards that have been invalidated (failed = not found, or trapped) are made valid again *)
	PROCEDURE (d: Directory) PopupMenu*, NEW, ABSTRACT;
	PROCEDURE (d: Directory) PrimaryVerb*, NEW, ABSTRACT;
	
	PROCEDURE SetDir* (d: Directory);
	BEGIN ASSERT(d # NIL, 20); dir := d
	END SetDir;

	PROCEDURE UnsetDir* (d: Directory);
	(** Модуль, поставивший d, снимает его при выгрузке (CLOSE): dir больше не указывает в выгружаемый код.
		Если dir — уже другой каталог, ничего не меняется. ADR 0119. *)
	BEGIN
		IF dir = d THEN dir := NIL END
	END UnsetDir;
	
	PROCEDURE PopupMenu*;	(* seldom referenced, could be replaced with StdMenuTool.dir.PopupMenu *)
	BEGIN dir.PopupMenu
	END PopupMenu;
	
	PROCEDURE PrimaryVerb*;	(* seldom referenced, could be replaced with StdMenuTool.dir.PrimaryVerb *)
	BEGIN dir.PrimaryVerb
	END PrimaryVerb;
	
	PROCEDURE Scan (VAR s: TextMappers.Scanner);
		VAR ch: CHAR; p: INTEGER;
	BEGIN
		s.Scan;
		IF s.type = string THEN
			p := s.rider.Pos() - 1;
			IF ~s.rider.eot THEN DEC(p) END;
			s.rider.SetPos(p); s.rider.ReadChar(ch); s.rider.Read;
			IF ch # '"' THEN s.type := keyword END
		END
	END Scan;
	
	PROCEDURE Comp (IN s1, s2: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER; a, b: CHAR;
	BEGIN
		i := 0; a := Strings.Upper(s1[0]); b := Strings.Upper(s2[0]);
		WHILE (a # 0X) & (a = b) DO
			INC(i); a := Strings.Upper(s1[i]); b := Strings.Upper(s2[i])
		END;
		RETURN ORD(a) - ORD(b)
	END Comp;
	
	PROCEDURE Sort (VAR list: Files.LocInfo);
		VAR inc, last, i1, i2: Files.LocInfo;
	BEGIN
		inc := list; list := NIL;
		WHILE inc # NIL DO
			i1 := inc; inc := inc.next;
			i2 := list; last := NIL;
			WHILE (i2 # NIL) & (Comp(i1.name, i2.name) > 0) DO last := i2; i2 := i2.next END;
			IF last = NIL THEN
				i1.next := list; list := i1 ELSE i1.next := last.next; last.next := i1
			END
		END
	END Sort;


	PROCEDURE ParseMenus (VAR s: TextMappers.Scanner; view: Views.View; loc: Files.Locator; name: Files.Name);
		VAR menu: Dialog.String; category: Stores.TypeName; n: INTEGER;

		PROCEDURE Error (VAR s: TextMappers.Scanner; err: ARRAY OF CHAR);
			VAR end: INTEGER;
		BEGIN
			IF noerr & showerr THEN
				IF loc # NIL THEN Views.Open(view, loc, name, NIL) END;
				end := MAX(s.rider.Pos() - 1, s.start + 1);
				end := MIN(end, s.rider.Base().Length());
				TextControllers.SetSelection(s.rider.Base(), s.start, end);
				TextViews.ShowRange(s.rider.Base(), s.start, end, TextViews.focusOnly);
				Dialog.ShowMsg(err)
			END; 
			noerr := FALSE
		END Error;

		PROCEDURE Category (VAR s: TextMappers.Scanner; VAR c: ARRAY OF CHAR);
		BEGIN
			IF (s.type = char) & (s.char = "(") THEN
				Scan(s); IF s.type # string THEN Error(s, "string expected") END;
				c := s.string$;
				Scan(s);
				IF (s.type # char) OR (s.char # ")") THEN Error(s, ") expected") END;
				Scan(s)
			ELSE c := ""
			END
		END Category;

		PROCEDURE Item (VAR s: TextMappers.Scanner);
			VAR item, str, shortcut, filter: Dialog.String;
		BEGIN
			IF s.type = keyword THEN
				IF gen THEN dir.AddSeparator END;
				Scan(s)
			ELSE
				IF s.len < LEN(item) THEN item := s.string$
				ELSE item := ""; Error(s, "string too long")
				END;
				IF item = "" THEN Error(s, "nonempty string expected") END;
				Scan(s);
				shortcut := "";
				IF s.type = string THEN
					IF s.len < 8 THEN shortcut := s.string$
					ELSE Error(s, "string too long")
					END
				ELSE Error(s, "string expected")
				END;
				Scan(s); IF s.type # string THEN Error(s, "string expected") END;
				IF s.len < LEN(str) THEN str := s.string$
				ELSE str := ""; Error(s, "string too long")
				END;
				IF str = "" THEN Error(s, "nonempty string expected") END;
				Scan(s); IF s.type # string THEN Error(s, "string expected") END;
				IF s.len < LEN(str) THEN filter := s.string$
				ELSE filter := ""; Error(s, "string too long")
				END;
				IF gen THEN dir.AddItem(item, str, shortcut, filter) END;
				Scan(s)
			END
		END Item;
		
		PROCEDURE IncludeSub (sub: ARRAY OF CHAR);
			VAR loc: Files.Locator; view: Views.View;
				t: TextModels.Model; s: TextMappers.Scanner;
		BEGIN
			loc := Files.dir.This(sub); IF loc.res # 0 THEN RETURN END;
			loc := loc.This(rsrcDir); IF loc.res # 0 THEN RETURN END;
			view := Views.OldView(loc, menuFile);
			IF (view # NIL) & (view IS TextViews.View) THEN
				t := view(TextViews.View).ThisModel();
				IF t # NIL THEN
					s.ConnectTo(t); Scan(s); ParseMenus(s, view, loc, menuFile)
				END
			END
		END IncludeSub;
		
		PROCEDURE Include (sub: ARRAY OF CHAR);
			VAR inc, last: Files.LocInfo;
		BEGIN
			IF sub = "*" THEN	(* wildcard include *)
				IF ~gen THEN	(* first pass: generate complete list *)
					IF includes # NIL THEN Error(s, "only one wildcard include allowed") END;
					includes := Files.dir.LocList(Files.dir.This(""))					
				ELSE	(* second pass: sort reduced list *)
					Sort(includes)
				END;
				inc := includes;
				WHILE (inc # NIL) & noerr DO
					IF Comp(inc.name, sysDir) # 0 THEN IncludeSub(inc.name) END;
					inc := inc.next
				END
			ELSE	(* spedific includes *)
				IncludeSub(sub);
				inc := includes; last := NIL;
				WHILE (inc # NIL) & (Comp(inc.name, sub) # 0) DO
					last := inc; inc := inc.next
				END;
				IF inc # NIL THEN	(* remove from wilcard list *)
					IF last = NIL THEN includes := inc.next ELSE last.next := inc.next END
				END
			END
		END Include;
		
	BEGIN
		n := 0;
		WHILE noerr & (s.type = keyword) & ((s.string = "MENU") OR (s.string = "INCLUDE")) DO
			IF s.string = "INCLUDE" THEN
				Scan(s);
				IF s.type # string THEN Error(s, "string expected") END;
				Include(s.string);
				Scan(s);
				INC(n)
			ELSE
				INC(n); Scan(s);
				IF s.type # string THEN Error(s, "string expected") END;
				menu := s.string$;
				IF menu = "" THEN Error(s, "nonempty string expected") END;
				Scan(s);
				Category(s, category);
				IF gen THEN dir.Open(menu, category) END;
				WHILE noerr & ((s.type = string) OR (s.type = keyword) & (s.string = "SEPARATOR")) DO
					Item(s)
				END;
				IF (s.type # keyword) OR (s.string # "END") THEN Error(s, "END expected") END;
				IF gen THEN dir.Close END;
				Scan(s)
			END
		END;
		IF (s.type # TextMappers.eot) OR (n = 0) THEN Error(s, "MENU expected") END;
	END ParseMenus;
	
	
	PROCEDURE InitNotifier;
	BEGIN
		IF langNotifier = NIL THEN
			NEW(langNotifier); Dialog.RegisterLangNotifier(langNotifier)
		END
	END InitNotifier;

	PROCEDURE UpdateFromText* (text: TextModels.Model);
		VAR s: TextMappers.Scanner;
	BEGIN
		InitNotifier;
		ASSERT(text # NIL, 20);
		s.ConnectTo(text); s.SetPos(0);
		Scan(s); 
		noerr := TRUE; showerr := FALSE; gen := FALSE; ParseMenus(s, NIL, NIL, "");
		IF noerr THEN
			s.SetPos(0); Scan(s); gen := TRUE;
			dir.DeleteAll; ParseMenus(s, NIL, NIL, ""); dir.InitMenus
		END;
		includes := NIL
	END UpdateFromText;

	PROCEDURE UpdateMenus*;
		VAR t: TextModels.Model; s: TextMappers.Scanner;
	BEGIN
		InitNotifier;
		t := TextViews.FocusText();
		IF t # NIL THEN
			s.ConnectTo(t); s.SetPos(0); Scan(s); 
			noerr := TRUE; showerr := TRUE; gen := FALSE; ParseMenus(s, NIL, NIL, "");
			IF noerr THEN
				s.SetPos(0); Scan(s); gen := TRUE;
				dir.DeleteAll; ParseMenus(s, NIL, NIL, ""); dir.InitMenus
			END
		END;
		includes := NIL
	END UpdateMenus;

	PROCEDURE UpdateAllMenus*;
		VAR view: Views.View; t: TextModels.Model; s: TextMappers.Scanner;
			loc: Files.Locator;
	BEGIN
		ASSERT(dir # NIL, 20);
		Dialog.FlushMappings;
		InitNotifier;
		loc := Files.dir.This(sysDir); IF loc.res # 0 THEN RETURN END;
		loc := loc.This(rsrcDir); IF loc.res # 0 THEN RETURN END;
		view := Views.OldView(loc, menuFile);
		IF (view # NIL) & (view IS TextViews.View) THEN
			t := view(TextViews.View).ThisModel();
			IF t # NIL THEN
				s.ConnectTo(t); Scan(s);
				noerr := TRUE; showerr := TRUE; gen := FALSE;
				ParseMenus(s, view, loc, menuFile);
				IF noerr THEN
					s.SetPos(0); Scan(s); gen := TRUE;
					dir.DeleteAll; ParseMenus(s, NIL, NIL, ""); dir.InitMenus
				ELSE
					Dialog.ShowMsg("errors detected in menu file");
				END
			END
		ELSE Dialog.ShowMsg("cannot open menu file")
		END;
		includes := NIL
	END UpdateAllMenus;


	PROCEDURE InsertLink (VAR w: TextMappers.Formatter; path: ARRAY OF CHAR);
		VAR a0: TextModels.Attributes; cmd: ARRAY 256 OF CHAR;
	BEGIN
		a0 := w.rider.attr;
		w.rider.SetAttr(TextModels.NewStyle(w.rider.attr, {Fonts.underline}));
		w.rider.SetAttr(TextModels.NewColor(w.rider.attr, Ports.blue));
		cmd := "StdCmds.OpenDoc('" + path + "')";
		w.WriteView(StdLinks.dir.NewLink(cmd));
		w.WriteString(path);
		w.WriteView(StdLinks.dir.NewLink(""));
		w.rider.SetAttr(a0);
	END InsertLink;
	
	PROCEDURE ListAllMenus*;
		VAR sub: Files.LocInfo; loc: Files.Locator; f: Files.File; t: TextModels.Model;
			w: TextMappers.Formatter; path: Files.Name; v: Views.View;
			c: Containers.Controller; p: Properties.BoundsPref;
	BEGIN
		t := TextModels.dir.New(); w.ConnectTo(t);
		w.WriteString("Menu Files:"); w.WriteLn; w.WriteLn;
		path := sysDir + "/" + rsrcDir + "/" + menuFile;
		InsertLink(w, path); w.WriteLn; w.WriteLn;
		sub := Files.dir.LocList(Files.dir.This(""));
		Sort(sub);
		WHILE sub # NIL DO
			IF Comp(sub.name, sysDir) # 0 THEN
				loc := Files.dir.This(sub.name);
				loc := loc.This(rsrcDir);
				IF loc.res = 0 THEN
					path := menuFile;
					Files.dir.GetFileName(path, Files.docType, path);
					f := Files.dir.Old(loc, path, Files.shared);
					IF f # NIL THEN
						path := sub.name + "/" + rsrcDir + "/" + menuFile;
						InsertLink(w, path); w.WriteLn;
					END
				END
			END;
			sub := sub.next
		END;
		v := TextViews.dir.New(t);
		c := v(Containers.View).ThisController();
		c.SetOpts(c.opts + {Containers.noCaret});
		p.w := Views.undefined; p.h := Views.undefined; Views.HandlePropMsg(v, p);
		v := Documents.dir.New(v, p.w, p.h);
		Views.OpenAux(v, "All Menus")
	END ListAllMenus;
	
	PROCEDURE ThisMenu*;
		VAR s: TextMappers.Scanner; c: Models.Context; v: Views.View;
			name: ARRAY 256 OF CHAR;
	BEGIN
		IF StdLinks.par # NIL THEN
			c := StdLinks.par.context;
			WITH c: TextModels.Context DO
				s.ConnectTo(c.ThisModel()); s.SetPos(c.Pos() + 1);
				s.rider.ReadView(v);	(* right link view *)
				s.Scan;
				IF s.type = string THEN
					IF s.string = "*" THEN ListAllMenus
					ELSE
						name := s.string + "/" + rsrcDir + "/" + menuFile;
						StdCmds.OpenDoc(name)
					END
				END
			ELSE
			END
		END
	END ThisMenu;	

	PROCEDURE (n: LangNotifier) Notify;
	BEGIN
		UpdateAllMenus
	END Notify;

END StdMenuTool.
