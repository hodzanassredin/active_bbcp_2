MODULE Gl3dGlRaw ["libGL.so.1"];
(**
	ОБХОД ДЫРЫ КОМПИЛЯТОРА. Функции OpenGL со скалярным аргументом float (GLfloat). Компилятор amd64 передаёт
	SHORTREAL в [ccall] не в xmm, а в целочисленные регистры (Dev/Mod/CPCamd64.cp, SysVPreCall: xmm — только для
	Real64), и libGL читает мусор. Здесь такие аргументы объявлены REAL (double идёт в xmm); значение float
	кладёт в младшие 32 бита этого REAL модуль Gl3dGlf (процедура F) — libGL читает из xmm именно их.

	Как снять обход после исправления компилятора (ветка cfloat; два места, остальной код не меняется):
	  1. в этом модуле заменить во всех сигнатурах «: REAL» и «, ...: REAL» у параметров на SHORTREAL
	     (sed -i 's/: REAL)/: SHORTREAL)/; s/: REAL;/: SHORTREAL;/' по строкам PROCEDURE; Gl3dGlx — то же для типов Pf-процедур);
	  2. в Gl3dGlf процедуру F заменить на «PROCEDURE F (x: SHORTREAL): SHORTREAL; BEGIN RETURN x END F».
	Проверка — Gl3dTest.Floats (матрица после Translatef/Rotatef/Scalef); пока она красная, обход нужен.
**)

	TYPE PTranslatef* = PROCEDURE [ccall] (x, y, z: SHORTREAL);	(** glTranslatef по адресу (Gl3dTest.Raw): SHORTREAL прямо, без обхода *)

	PROCEDURE [ccall] ClearColor* ["glClearColor"] (r, g, b, a: REAL);
	PROCEDURE [ccall] Color3f* ["glColor3f"] (r, g, b: REAL);
	PROCEDURE [ccall] Color4f* ["glColor4f"] (r, g, b, a: REAL);
	PROCEDURE [ccall] Normal3f* ["glNormal3f"] (x, y, z: REAL);
	PROCEDURE [ccall] Vertex3f* ["glVertex3f"] (x, y, z: REAL);
	PROCEDURE [ccall] TexCoord2f* ["glTexCoord2f"] (s, t: REAL);
	PROCEDURE [ccall] Translatef* ["glTranslatef"] (x, y, z: REAL);
	PROCEDURE [ccall] Rotatef* ["glRotatef"] (angle, x, y, z: REAL);
	PROCEDURE [ccall] Scalef* ["glScalef"] (x, y, z: REAL);
	PROCEDURE [ccall] LineWidth* ["glLineWidth"] (width: REAL);
	PROCEDURE [ccall] PointSize* ["glPointSize"] (size: REAL);
	PROCEDURE [ccall] PolygonOffset* ["glPolygonOffset"] (factor, units: REAL);
	PROCEDURE [ccall] Lightf* ["glLightf"] (light, pname: INTEGER; param: REAL);
	PROCEDURE [ccall] Materialf* ["glMaterialf"] (face, pname: INTEGER; param: REAL);
	PROCEDURE [ccall] Fogf* ["glFogf"] (pname: INTEGER; param: REAL);
	PROCEDURE [ccall] TexParameterf* ["glTexParameterf"] (target, pname: INTEGER; param: REAL);

END Gl3dGlRaw.
