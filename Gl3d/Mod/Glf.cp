MODULE Gl3dGlf;
(**
	Функции OpenGL с аргументом float (SHORTREAL) — публичный вид; внутри — обход дыры компилятора (см. Gl3dGlRaw).
	Подпись процедур остаётся прежней после снятия обхода: меняются только Gl3dGlRaw и процедура F ниже.
**)

	IMPORT SYSTEM, Raw := Gl3dGlRaw, Glx := Gl3dGlx;

	PROCEDURE F (x: SHORTREAL): REAL;
	(* float в младших 32 битах REAL (старшие — нули) *)
		VAR r: REAL; i: INTEGER;
	BEGIN
		i := SYSTEM.VAL(INTEGER, x);
		r := 0; SYSTEM.PUT(SYSTEM.ADR(r), i);
		RETURN r
	END F;

	PROCEDURE ClearColor* (r, g, b, a: SHORTREAL); BEGIN Raw.ClearColor(F(r), F(g), F(b), F(a)) END ClearColor;
	PROCEDURE Color3f* (r, g, b: SHORTREAL); BEGIN Raw.Color3f(F(r), F(g), F(b)) END Color3f;
	PROCEDURE Color4f* (r, g, b, a: SHORTREAL); BEGIN Raw.Color4f(F(r), F(g), F(b), F(a)) END Color4f;
	PROCEDURE Normal3f* (x, y, z: SHORTREAL); BEGIN Raw.Normal3f(F(x), F(y), F(z)) END Normal3f;
	PROCEDURE Vertex3f* (x, y, z: SHORTREAL); BEGIN Raw.Vertex3f(F(x), F(y), F(z)) END Vertex3f;
	PROCEDURE TexCoord2f* (s, t: SHORTREAL); BEGIN Raw.TexCoord2f(F(s), F(t)) END TexCoord2f;
	PROCEDURE Translatef* (x, y, z: SHORTREAL); BEGIN Raw.Translatef(F(x), F(y), F(z)) END Translatef;
	PROCEDURE Rotatef* (angle, x, y, z: SHORTREAL); BEGIN Raw.Rotatef(F(angle), F(x), F(y), F(z)) END Rotatef;
	PROCEDURE Scalef* (x, y, z: SHORTREAL); BEGIN Raw.Scalef(F(x), F(y), F(z)) END Scalef;
	PROCEDURE LineWidth* (width: SHORTREAL); BEGIN Raw.LineWidth(F(width)) END LineWidth;
	PROCEDURE PointSize* (size: SHORTREAL); BEGIN Raw.PointSize(F(size)) END PointSize;
	PROCEDURE PolygonOffset* (factor, units: SHORTREAL); BEGIN Raw.PolygonOffset(F(factor), F(units)) END PolygonOffset;
	PROCEDURE Lightf* (light, pname: INTEGER; param: SHORTREAL); BEGIN Raw.Lightf(light, pname, F(param)) END Lightf;
	PROCEDURE Materialf* (face, pname: INTEGER; param: SHORTREAL); BEGIN Raw.Materialf(face, pname, F(param)) END Materialf;
	PROCEDURE Fogf* (pname: INTEGER; param: SHORTREAL); BEGIN Raw.Fogf(pname, F(param)) END Fogf;
	PROCEDURE TexParameterf* (target, pname: INTEGER; param: SHORTREAL); BEGIN Raw.TexParameterf(target, pname, F(param)) END TexParameterf;
	(* расширения: вызывать после Gl3dGlx.Load *)
	PROCEDURE Uniform1f* (loc: INTEGER; x: SHORTREAL); BEGIN Glx.Uniform1fR(loc, F(x)) END Uniform1f;
	PROCEDURE Uniform3f* (loc: INTEGER; x, y, z: SHORTREAL); BEGIN Glx.Uniform3fR(loc, F(x), F(y), F(z)) END Uniform3f;
	PROCEDURE Uniform4f* (loc: INTEGER; x, y, z, w: SHORTREAL);
	BEGIN Glx.Uniform4fR(loc, F(x), F(y), F(z), F(w)) END Uniform4f;

END Gl3dGlf.
