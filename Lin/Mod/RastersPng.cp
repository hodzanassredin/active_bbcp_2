MODULE LinRastersPng;
(**
	project	= "BlackBox 2.0"
	organizations	= "Oberon microsystems, BBWFC, OberonCore, BBCP Team"
	contributors	= "Oberon microsystems, Anton Dmitriev, Ivan Denisov"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)

	IMPORT SYSTEM, 
		Ports, Utf, Strings, Views, Files, 
		GLib := LinGtk2GLib, Gdk := LinGtk4Gdk, Pixbufs := LinGdkPixbuf, GObject := LinGtk2GObject, 
		LinPorts, LinPrintPorts, Cairo := LinCairo,  
		StdRasters, StdRastersPng;

	CONST
		cap = 4;	(** how many scaled pixbufs are cached by Raster for different target units *)
		defDPI = 96;

	TYPE
		Pixels = INTEGER;

		Raster = POINTER TO RECORD (StdRasters.Raster)
			pixbuf: Gdk.GdkPixbuf;
			pwid, phei: Pixels;	(** pixel width and height *)
			xppi, yppi: INTEGER;	(** x- and y-pixels-per-inch *)
			scaled: ARRAY cap OF RECORD 
				unit: INTEGER;
				pixbuf: Gdk.GdkPixbuf
			END;	(** .scaled[i].pixbuf is .pixbuf scaled for resolution of scaled[i].unit per pixel *)
			bytes: POINTER TO ARRAY OF BYTE
			(* raw array of raster, preserved in memory until Gdk allows it to be released, cf. FINALIZE *)
		END;
		
		Directory = POINTER TO RECORD (StdRasters.Directory) END;

	PROCEDURE Dispose (r: SYSTEM.PTR);
		VAR i: INTEGER; p: Gdk.GdkPixbuf;
	BEGIN
		WITH r: Raster DO 
			r.bytes := NIL;
			IF r.pixbuf # NIL THEN GObject.g_object_unref(r.pixbuf); r.pixbuf := NIL END;
			i := 0; REPEAT 
				IF i < cap THEN p := r.scaled[i].pixbuf;
					IF p # NIL THEN
						GObject.g_object_unref(p); r.scaled[i].pixbuf := NIL
					END
				ELSE p := NIL
				END;
				INC(i)
			UNTIL p = NIL
		END
	END Dispose;

	PROCEDURE (r: Raster) FINALIZE;
	BEGIN Dispose(r)
	END FINALIZE;

	PROCEDURE ThisDpi (p: Gdk.GdkPixbuf; x: BOOLEAN): INTEGER;
		VAR a: POINTER TO ARRAY [untagged] OF SHORTCHAR; b: ARRAY 256 OF CHAR; 
			dpi, len, res: INTEGER;
	BEGIN
		IF x THEN a := Pixbufs.get_option(p, "x-dpi") 
		ELSE a := Pixbufs.get_option(p, "y-dpi") 
		END;
		dpi := 0;
		IF a # NIL THEN 
			len := 1 + LEN(a$); 
			IF len <= LEN(b) THEN 
				Utf.Utf8ToString(SYSTEM.THISARRAY(SYSTEM.ADR(a[0]), len), b, res);
				IF res = 0 THEN Strings.StringToInt(b, dpi, res); IF res # 0 THEN dpi := 0 END
				END
			END
		END;
		IF dpi = 0 THEN dpi := defDPI END;
		RETURN dpi
	END ThisDpi;

	PROCEDURE Prepare (r: Raster);
		VAR len: INTEGER; error: GLib.GError; stream: Pixbufs.GInputStream;
			bytes: Pixbufs.GBytes;
	BEGIN
		IF r.pixbuf = NIL THEN
			len := r.end - r.beg;
			ASSERT(r.bytes = NIL, 100); NEW(r.bytes, len); 
			r.rd.SetPos(r.beg); r.rd.ReadBytes(r.bytes, 0, len);
			bytes := Pixbufs.g_bytes_new(r.bytes, len); r.bytes := NIL;
			ASSERT(bytes # NIL);
			stream := Pixbufs.g_memory_input_stream_new_from_bytes(bytes);
			ASSERT(stream # NIL);
			error := NIL; r.pixbuf := Pixbufs.new_from_stream(stream, NIL, error);
			GObject.g_object_unref(SYSTEM.VAL(GObject.GObject, stream)); Pixbufs.g_bytes_unref(bytes);
			IF error # NIL THEN GLib.g_error_free(error) END;
			(* The pixbuf owns its decoded pixels; the input stream and bytes are no longer needed. *)
			IF r.pixbuf # NIL THEN 
				r.pwid := Pixbufs.get_width(r.pixbuf); r.phei := Pixbufs.get_height(r.pixbuf);
				r.xppi := ThisDpi(r.pixbuf, TRUE); r.yppi := ThisDpi(r.pixbuf, FALSE)
			END;
		END;
		ASSERT(r.pixbuf # NIL)
	END Prepare;

	PROCEDURE ThisUnitPixbuf (r: Raster; u: INTEGER): Gdk.GdkPixbuf;
		VAR i, portppi, w, h: INTEGER; res: Gdk.GdkPixbuf;
	BEGIN
		portppi := Ports.inch DIV u;
		IF (r.xppi = portppi) & (r.yppi = portppi) THEN res := r.pixbuf
		ELSE
			i := 0; WHILE (i < cap) & (r.scaled[i].pixbuf # NIL) & (r.scaled[i].unit # u) DO INC(i) END;
			IF i < cap THEN res := r.scaled[i].pixbuf END
		END;
		IF res = NIL THEN 
			w := r.pwid * Ports.inch DIV r.xppi DIV u;
			h := r.phei * Ports.inch DIV r.yppi DIV u;
			res := Pixbufs.scale_simple(r.pixbuf, w, h, Pixbufs.GDK_INTERP_BILINEAR);
			ASSERT(res # NIL, 60);
			IF i < cap THEN r.scaled[i].pixbuf := res; r.scaled[i].unit := u END
		END;
		RETURN res
	END ThisUnitPixbuf;

	PROCEDURE (r: Raster) Draw (rdr: Ports.Rider; x, y: INTEGER);
		VAR cr: Gdk.t; p: Gdk.GdkPixbuf; rd: LinPorts.Rider;
	BEGIN 
		ASSERT(r # NIL, 20);
		IF r.pixbuf = NIL THEN Prepare(r) END;
		WITH rdr: LinPrintPorts.Rider DO
			rdr.Begin(Ports.black);
			Cairo.cairo_translate(rdr.Base()(LinPrintPorts.Port).cr, x, y);
			Cairo.cairo_scale(rdr.Base()(LinPrintPorts.Port).cr,
				Ports.inch/r.xppi/rdr.Base().unit,
				Ports.inch/r.yppi/rdr.Base().unit);
			Gdk.gdk_cairo_set_source_pixbuf(SYSTEM.VAL(Gdk.t, rdr.Base()(LinPrintPorts.Port).cr), r.pixbuf, 0, 0);
			Cairo.cairo_paint(rdr.Base()(LinPrintPorts.Port).cr); rdr.End;
			RETURN
		ELSE END;
		rd := rdr(LinPorts.Rider);
		rd.Begin(Ports.black);
		cr := SYSTEM.VAL(Gdk.t, rd.port.cr);
		IF rd.port.Scale() > 1 THEN
			(* HiDPI: the backing surface has more device pixels than BlackBox pixels, so the original
			   pixbuf is scaled by Cairo straight to the device resolution instead of through a pixbuf
			   already reduced to BlackBox pixels (that one would be stretched back and blurred) *)
			Cairo.cairo_translate(rd.port.cr, x, y);
			Cairo.cairo_scale(rd.port.cr, Ports.inch/r.xppi/rd.Base().unit, Ports.inch/r.yppi/rd.Base().unit);
			Gdk.gdk_cairo_set_source_pixbuf(cr, r.pixbuf, 0, 0);
			Cairo.cairo_paint(rd.port.cr); rd.End;
			RETURN
		END;
		p := ThisUnitPixbuf(r, rd.Base().unit);
		Gdk.gdk_cairo_set_source_pixbuf(cr, p, x, y);
		Cairo.cairo_paint(rd.port.cr); rd.End
	END Draw;

	PROCEDURE (r: Raster) GetSize (OUT w, h: INTEGER);
	BEGIN
		w := Views.undefined; h := Views.undefined;
		IF r.pixbuf = NIL THEN Prepare(r) END;
		IF r.pixbuf # NIL THEN
			IF r.xppi # 0 THEN w := r.pwid * Ports.inch DIV r.xppi END;
			IF r.yppi # 0 THEN h := r.phei * Ports.inch DIV r.yppi END
		END
	END GetSize;

	PROCEDURE (dir: Directory) New (): Raster;
		VAR png: Raster;
	BEGIN
		NEW(png); RETURN png
	END New;

	PROCEDURE (dir: Directory) HandlesFType (IN ftype: Files.Type): BOOLEAN;
		VAR t: Files.Type;
	BEGIN
		Strings.ToUpper(ftype, t);
		RETURN t = "PNG"
	END HandlesFType;

	PROCEDURE Install*;
		VAR d: Directory; pngLoader: StdRastersPng.ImageLoader;
	BEGIN
		NEW(d);
		NEW(pngLoader);
		StdRasters.AddDirectory(d, "png", pngLoader);
	END Install;

END LinRastersPng.