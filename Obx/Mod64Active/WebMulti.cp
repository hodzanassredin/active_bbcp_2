MODULE ObxWebMulti;
(** Пример WebForm (ADR 0126): две формы на одной странице WebElm, поля первой — из записи через Meta (без ручного
	описания), вторая — с файлом, загрузка файла по multipart потоком (WebUpload) и письмо сессиям о полученном файле.

	Профиль: запись Profile (имя, возраст, подписка) — FromRecord строит поля по записи; правила — обычными методами;
	принятая форма (Store) пишет значения обратно в запись сессии. Обращение: тема и документ (вид file; не больше
	maxDoc байт). У форм свои диапазоны кодов событий (baseA, baseB) и приставки id ("p", "f"): у двух форм на странице
	одинаковые имена полей не мешают друг другу.

	Файл браузер шлёт запросом POST multipart/form-data на /multi/up (поле «doc»); получатель считает байты по мере
	прихода, по итогу рассылает сессиям письмо Uploaded, а Update ставит State.SetFile: размер из загрузки, а не от
	браузера. Рассылка — всем сессиям приложения (пример без привязки загрузки к одной сессии: связь — дело приложения,
	например жетон сессии в адресе загрузки).

	Запуск: ObxWebMulti.Run — слушает 127.0.0.1:8080, страница http://127.0.0.1:8080/multi/. *)

	IMPORT Console, ActorV, WebHttp, WebMultipart, WebServer, WebUpload, WebReply, WebElm, WebForm;

	CONST
		baseA* = 100; baseB* = 300;
		maxDoc* = 10000000;
		maxUpload = 12000000;

	TYPE
		Profile* = RECORD
			name*: ARRAY 24 OF CHAR;
			age*: INTEGER;
			news*: BOOLEAN
		END;

		Uploaded = RECORD (ActorV.Msg)
			name: ARRAY 48 OF SHORTCHAR;
			size, pad: INTEGER		(* письмо — одной раскладки на i386 и amd64: размер кратен 8 (ActorV.Check) *)
		END;

		Page = RECORD (WebElm.Model)
			pa, pb: WebForm.State;
			rec: Profile;			(* принятый профиль *)
			saved: INTEGER;			(* принятых профилей *)
			sent: INTEGER			(* принятых обращений *)
		END;

		Recv = POINTER TO RECORD (WebUpload.Receiver)
			name: ARRAY 48 OF SHORTCHAR;
			size: INTEGER
		END;

	VAR
		app-: WebElm.App;
		fa-, fb-: WebForm.Form;
		sample: Page;
		recv: Recv;
		fSubject, fDoc: INTEGER;

	PROCEDURE Describe;
		VAR p: Profile; n, i: INTEGER;
	BEGIN
		fa.Init(baseA, "Save profile"); fa.SetId("p");
		n := fa.FromRecord(p);
		i := fa.Index("name"); fa.Required(i); fa.MinLen(i, 2); fa.MaxLen(i, 20);
		i := fa.Index("age"); fa.Required(i); fa.Range(i, 18, 120);
		fb.Init(baseB, "Send"); fb.SetId("f");
		fb.Add("subject", "Subject", WebForm.text, fSubject); fb.Required(fSubject); fb.MinLen(fSubject, 3);
		fb.Add("doc", "Document", WebForm.file, fDoc); fb.Required(fDoc); fb.MaxSize(fDoc, maxDoc)
	END Describe;

	PROCEDURE (VAR m: Page) Start (IN self: ActorV.Ref);
	BEGIN
		m.pa.Init(fa); m.pb.Init(fb); m.saved := 0; m.sent := 0
	END Start;

	PROCEDURE (VAR m: Page) Update (IN self: ActorV.Ref; IN e: ActorV.Msg): BOOLEAN;
		VAR ok: BOOLEAN;
	BEGIN
		WITH e: WebElm.Event DO
			IF fa.Owns(e) THEN
				IF m.pa.Handle(fa, e) = WebForm.hSubmit THEN
					IF m.pa.accepted & m.pa.Store(fa, m.rec) THEN INC(m.saved) END
				END
			ELSIF fb.Owns(e) THEN
				IF m.pb.Handle(fb, e) = WebForm.hSubmit THEN
					IF m.pb.accepted THEN INC(m.sent) END
				END
			ELSE RETURN FALSE END;
			RETURN TRUE
		| e: Uploaded DO
			m.pb.SetFile(fb, fDoc, e.name, e.size);
			RETURN TRUE
		ELSE RETURN FALSE
		END
	END Update;

	PROCEDURE (VAR m: Page) View (VAR h: WebReply.Html);
	BEGIN
		h.Open("h2"); h.Text("Profile"); h.Close;
		m.pa.Render(fa, h);
		IF m.saved > 0 THEN
			h.Open("p"); h.Attr("id", "saved"); h.Text("saved="); h.Int(m.saved); h.Text(" age="); h.Int(m.rec.age);
			IF m.rec.news THEN h.Text(" news") END; h.Close
		END;
		h.Open("h2"); h.Text("Request"); h.Close;
		m.pb.Render(fb, h);
		IF m.pb.Int(fDoc) > 0 THEN h.Open("p"); h.Attr("id", "docsize"); h.Text("doc="); h.Int(m.pb.Int(fDoc)); h.Close END;
		IF m.sent > 0 THEN h.Open("p"); h.Attr("id", "sent"); h.Text("sent="); h.Int(m.sent); h.Close END
	END View;

	PROCEDURE (r: Recv) Begin (IN p: WebMultipart.Parser): BOOLEAN;
	BEGIN
		IF p.isFile THEN r.name := p.file$; r.size := 0; RETURN TRUE END;
		RETURN FALSE	(* форма загрузки принимает только файл *)
	END Begin;

	PROCEDURE (r: Recv) Data (IN x: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN;
	BEGIN
		INC(r.size, end - beg);
		RETURN TRUE
	END Data;

	PROCEDURE (r: Recv) End (): BOOLEAN;
	BEGIN
		RETURN TRUE
	END End;

	PROCEDURE (r: Recv) Done (c: WebServer.Conn);
		VAR u: Uploaded; n: INTEGER;
	BEGIN
		u.name := r.name$; u.size := r.size; u.pad := 0;
		n := app.Broadcast(u);
		c.ReplyStr(200, "text/plain", "stored")
	END Done;

	PROCEDURE Build* (srv: WebServer.Server): WebElm.App;
		(** Приложение под /multi/ и загрузка на /multi/up. *)
	BEGIN
		app := WebElm.NewApp(sample, "ObxWebMulti");
		WebElm.Mount(srv, "/multi/", app);
		srv.Handle("/multi/up", {WebHttp.mPost}, TRUE, WebUpload.NewHandler(recv, maxUpload, maxDoc, 1024, 4));
		RETURN app
	END Build;

	PROCEDURE Run*;
		VAR srv: WebServer.Server; a: WebElm.App;
	BEGIN
		srv := WebServer.NewServer();
		a := Build(srv);
		ActorV.Attach;
		IF srv.Listen("127.0.0.1:8080") THEN Console.WriteStr("ObxWebMulti: http://127.0.0.1:8080/multi/"); Console.WriteLn
		ELSE Console.WriteStr("ObxWebMulti: порт 8080 занят"); Console.WriteLn END
	END Run;

BEGIN
	NEW(recv); recv.name := ""; recv.size := 0;
	Describe
END ObxWebMulti.
