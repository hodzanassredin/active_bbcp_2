MODULE ObxVisitor;
(** Визитор без выделений: Visitor — абстрактная запись с методом на каждый тип фигуры, Visit выбирает метод
	через WITH. Сам визитор — запись на стеке вызывающего, фигуры — любые записи (стек, модуль, куча через p^).
	Тип, которого нет в WITH, — ловушка: набор типов закрыт, операции добавляются новыми визиторами. *)

	TYPE
		Circle* = RECORD r*: INTEGER END;
		Rect* = RECORD w*, h*: INTEGER END;

		Visitor* = ABSTRACT RECORD END;

		Area* = RECORD (Visitor) sum*: INTEGER END;	(* целая «площадь»: круг — 3*r*r *)

	PROCEDURE (VAR v: Visitor) DoCircle* (VAR c: Circle), NEW, ABSTRACT;
	PROCEDURE (VAR v: Visitor) DoRect* (VAR r: Rect), NEW, ABSTRACT;

	PROCEDURE Visit* (VAR v: Visitor; VAR s: ANYREC);
	BEGIN
		WITH s: Circle DO v.DoCircle(s)
		| s: Rect DO v.DoRect(s)
		END	(* без ELSE: неизвестный тип — ловушка *)
	END Visit;

	PROCEDURE (VAR a: Area) DoCircle* (VAR c: Circle);
	BEGIN
		INC(a.sum, 3 * c.r * c.r)
	END DoCircle;

	PROCEDURE (VAR a: Area) DoRect* (VAR r: Rect);
	BEGIN
		INC(a.sum, r.w * r.h)
	END DoRect;

END ObxVisitor.
