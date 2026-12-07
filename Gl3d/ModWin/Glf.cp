MODULE Gl3dGlf;
(**
	Функции OpenGL с аргументом float (SHORTREAL) — публичный вид (Windows x64, вариант ModWin, ADR 0127). Обхода дыры
	компилятора не нужно ([ms64] кладёт float в xmm): процедуры передают аргументы как есть; подписи — как на Linux.
**)

	IMPORT Raw := Gl3dGlRaw, Glx := Gl3dGlx;

	PROCEDURE ClearColor* (r, g, b, a: SHORTREAL); BEGIN Raw.ClearColor(r, g, b, a) END ClearColor;
	PROCEDURE Color3f* (r, g, b: SHORTREAL); BEGIN Raw.Color3f(r, g, b) END Color3f;
	PROCEDURE Color4f* (r, g, b, a: SHORTREAL); BEGIN Raw.Color4f(r, g, b, a) END Color4f;
	PROCEDURE Normal3f* (x, y, z: SHORTREAL); BEGIN Raw.Normal3f(x, y, z) END Normal3f;
	PROCEDURE Vertex3f* (x, y, z: SHORTREAL); BEGIN Raw.Vertex3f(x, y, z) END Vertex3f;
	PROCEDURE TexCoord2f* (s, t: SHORTREAL); BEGIN Raw.TexCoord2f(s, t) END TexCoord2f;
	PROCEDURE Translatef* (x, y, z: SHORTREAL); BEGIN Raw.Translatef(x, y, z) END Translatef;
	PROCEDURE Rotatef* (angle, x, y, z: SHORTREAL); BEGIN Raw.Rotatef(angle, x, y, z) END Rotatef;
	PROCEDURE Scalef* (x, y, z: SHORTREAL); BEGIN Raw.Scalef(x, y, z) END Scalef;
	PROCEDURE LineWidth* (width: SHORTREAL); BEGIN Raw.LineWidth(width) END LineWidth;
	PROCEDURE PointSize* (size: SHORTREAL); BEGIN Raw.PointSize(size) END PointSize;
	PROCEDURE PolygonOffset* (factor, units: SHORTREAL); BEGIN Raw.PolygonOffset(factor, units) END PolygonOffset;
	PROCEDURE Lightf* (light, pname: INTEGER; param: SHORTREAL); BEGIN Raw.Lightf(light, pname, param) END Lightf;
	PROCEDURE Materialf* (face, pname: INTEGER; param: SHORTREAL); BEGIN Raw.Materialf(face, pname, param) END Materialf;
	PROCEDURE Fogf* (pname: INTEGER; param: SHORTREAL); BEGIN Raw.Fogf(pname, param) END Fogf;
	PROCEDURE TexParameterf* (target, pname: INTEGER; param: SHORTREAL); BEGIN Raw.TexParameterf(target, pname, param) END TexParameterf;
	(* расширения: вызывать после Gl3dGlx.Load *)
	PROCEDURE Uniform1f* (loc: INTEGER; x: SHORTREAL); BEGIN Glx.Uniform1fR(loc, x) END Uniform1f;
	PROCEDURE Uniform3f* (loc: INTEGER; x, y, z: SHORTREAL); BEGIN Glx.Uniform3fR(loc, x, y, z) END Uniform3f;
	PROCEDURE Uniform4f* (loc: INTEGER; x, y, z, w: SHORTREAL);
	BEGIN Glx.Uniform4fR(loc, x, y, z, w) END Uniform4f;

END Gl3dGlf.
