MODULE Crypto_devBigNumbers;
(** Тесты арифметики больших чисел.

	Сложение, вычитание, умножение и возведение в степень по модулю
	сверяются с эталонными значениями CryptoAosBigNumbers. *)

	IMPORT BN := CryptoAosBigNumbers, MX := CryptoModExp, OsRandom := CryptoOsRandom, Streams := CryptoAosStreams, AO := CryptoAosCompat, UnitAssert;

	VAR expCase, expFail, expFirst, expRand: INTEGER;

	PROCEDURE Test1*;
		VAR b1, b2, b3, b4, result, want: BN.BigNumber;
	BEGIN
		BN.AssignHex(b1, "0a66791dc6988168de7ab77419bb7fb0", 32);
		BN.AssignHex(b2, "c001c62710270075142942e19a8d8c51", 32);
		BN.AssignHex(b3, "d053b3e3782a1de5dc5af4ebe9946817", 32);
		BN.AssignHex(b4, "3", 1);

		BN.AssignHex(want, "CA683F44D6BF81DDF2A3FA55B4490C01", 32);
		result := BN.Add(b1, b2);
		UnitAssert.True(result.EQ(want), "big number add");

		BN.AssignHex(want, "B59B4D09498E7F0C35AE8B6D80D20CA1", 32);
		want.Negate;
		result := BN.Sub(b1, b2);
		UnitAssert.True(result.EQ(want), "big number subtract");

		BN.AssignHex(want, "07CCED49A6019FFD6F318DA3F0C56B150E7EC8CE70E1F3EA8B7B1A93E217A6B0", 64);
		result := BN.Mul(b1, b2);
		UnitAssert.True(result.EQ(want), "big number multiply");

		BN.AssignHex(want, "2A5D449E77E846103A5471B0C07C279D", 32);
		result := BN.ModExp(b1, b4, b3);
		UnitAssert.True(result.EQ(want), "big number modular exponentiation")
	END Test1;

	PROCEDURE TestNet64*;
		VAR w: Streams.StringWriter; r: Streams.StringReader;
			buf: ARRAY 16 OF SHORTCHAR; len: AO.SIZE; x, y: AO.SIGNED64;
	BEGIN
		NEW(w); w.InitStringWriter(16);
		x := 123456789ABCDEF0L;
		w.Net64(x);
		len := 0; w.GetRaw(buf, len);
		UnitAssert.EqualInt(8, len, "Net64 writes 8 bytes");
		NEW(r); r.InitStringReader(len); r.SetRaw(buf, 0, len);
		y := r.Net64();
		UnitAssert.True(x = y, "Net64 roundtrip keeps all 64 bits");
		NEW(w); w.InitStringWriter(16);
		x := LONG(-1);
		(* старший бит: значение как SIGNED64 отрицательно, байты те же *)
		w.Net64(x);
		len := 0; w.GetRaw(buf, len);
		NEW(r); r.InitStringReader(len); r.SetRaw(buf, 0, len);
		UnitAssert.True(x = r.Net64(), "Net64 roundtrip with high bit")
	END TestNet64;

	PROCEDURE Test64*;
		(* 64-битные помощники: беззнаковые сравнения, перенос, заём и
		   сдвиги через границу 32 бит. *)
		VAR a, b: AO.UNSIGNED64;
	BEGIN
		UnitAssert.True(AO.ULss32(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(2)),
			"ULss32 same sign");
		UnitAssert.True(AO.ULss32(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(80000000H)),
			"ULss32 across sign bit");
		UnitAssert.True(~AO.ULss32(AO.TOUNSIGNED32(2), AO.TOUNSIGNED32(1)),
			"ULss32 reverse");
		UnitAssert.True(AO.ULss32(AO.TOUNSIGNED32(80000001H), AO.TOUNSIGNED32(80000002H)),
			"ULss32 both high bit");
		UnitAssert.True(~AO.ULss32(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(1)),
			"ULss32 is strict");
		UnitAssert.True(AO.UGtr32(AO.TOUNSIGNED32(2), AO.TOUNSIGNED32(1)), "UGtr32");
		UnitAssert.True(~AO.UGtr32(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(2)),
			"UGtr32 reverse");
		UnitAssert.True(AO.UGtr32(AO.TOUNSIGNED32(80000000H), AO.TOUNSIGNED32(1)),
			"UGtr32 across sign bit");

		a := AO.CDQ(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(0));
		b := AO.CDQ(AO.TOUNSIGNED32(2), AO.TOUNSIGNED32(0));
		UnitAssert.True(AO.ULss64(a, b), "ULss64 same high half");
		a := AO.CDQ(AO.TOUNSIGNED32(0FFFFFFFFH), AO.TOUNSIGNED32(0));
		b := AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(1));
		UnitAssert.True(AO.ULss64(a, b), "ULss64 carries into high half");
		a := AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(1));
		b := AO.CDQ(AO.TOUNSIGNED32(0FFFFFFFFH), AO.TOUNSIGNED32(0));
		UnitAssert.True(AO.UGtr64(a, b), "UGtr64 carries into high half");

		a := AO.CDQ(AO.TOUNSIGNED32(0FFFFFFFFH), AO.TOUNSIGNED32(0));
		b := AO.CDQ(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(0));
		UnitAssert.True(AO.UAdd64(a, b) = AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(1)),
			"UAdd64 carry into high half");
		a := AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(1));
		UnitAssert.True(AO.USub64(a, b) = AO.CDQ(AO.TOUNSIGNED32(0FFFFFFFFH), AO.TOUNSIGNED32(0)),
			"USub64 borrow from high half");

		a := AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(1));
		UnitAssert.True(AO.ULSH64(a, -32) = AO.CDQ(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(0)), "ULSH64 right through 32");
		UnitAssert.True(AO.ULSH64(AO.CDQ(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(0)), 33) = AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(2)),
			"ULSH64 left through 32");
		UnitAssert.True(AO.ULSH64(AO.CDQ(AO.TOUNSIGNED32(0), AO.TOUNSIGNED32(43776)), -40) = AO.CDQ(AO.TOUNSIGNED32(171), AO.TOUNSIGNED32(0)),
			"ULSH64 right by 40");

		a := AO.TOUNSIGNED64(100000000L);	(* 2^32 *)
		UnitAssert.True(AO.UDiv64(a, AO.CDQ(AO.TOUNSIGNED32(3), AO.TOUNSIGNED32(0))) = AO.CDQ(AO.TOUNSIGNED32(55555555H), AO.TOUNSIGNED32(0)),
			"UDiv64 general path");
		UnitAssert.True(AO.UMod64(a, AO.CDQ(AO.TOUNSIGNED32(3), AO.TOUNSIGNED32(0))) = AO.CDQ(AO.TOUNSIGNED32(1), AO.TOUNSIGNED32(0)),
			"UMod64 general path");
		a := AO.TOUNSIGNED64(123456789ABCDEF0L);
		UnitAssert.True(AO.UDiv64(a, AO.TOUNSIGNED64(100000000L)) = AO.CDQ(AO.TOUNSIGNED32(12345678H), AO.TOUNSIGNED32(0)),
			"UDiv64 by 2^32");
		UnitAssert.True(AO.UMod64(a, AO.TOUNSIGNED64(100000000L)) = AO.CDQ(AO.TOUNSIGNED32(9ABCDEF0H), AO.TOUNSIGNED32(0)),
			"UMod64 by 2^32")
	END Test64;

	PROCEDURE Check (IN hm, ha, he, hr, msg: ARRAY OF CHAR);
		VAR a, e, m, want, got: BN.BigNumber; sm, sa, se, sr: ARRAY 700 OF SHORTCHAR; i: INTEGER;
	BEGIN
		i := 0; WHILE hm[i] # 0X DO sm[i] := SHORT(hm[i]); INC(i) END; sm[i] := 0X; BN.AssignHex(m, sm, i);
		i := 0; WHILE ha[i] # 0X DO sa[i] := SHORT(ha[i]); INC(i) END; sa[i] := 0X; BN.AssignHex(a, sa, i);
		i := 0; WHILE he[i] # 0X DO se[i] := SHORT(he[i]); INC(i) END; se[i] := 0X; BN.AssignHex(e, se, i);
		i := 0; WHILE hr[i] # 0X DO sr[i] := SHORT(hr[i]); INC(i) END; sr[i] := 0X; BN.AssignHex(want, sr, i);
		got := MX.ModExp(a, e, m);
		UnitAssert.True(got.EQ(want), msg)
	END Check;

	(* Возведение в степень на массивах фиксированной длины (CryptoModExp): векторы посчитаны Python (pow), основание
	   больше модуля. Эталон CryptoAosBigNumbers.ModExp здесь не годится: на части входов он расходится с Python. *)
	PROCEDURE TestFixedModExp*;
		VAR a, e, m: BN.BigNumber;
	BEGIN
		Check("152e6b439", "65269e0d37", "a6a3b", "970f7fe8", "fixed ModExp vector 0");
		Check("125165e60c5c7fd1", "6892f902bd23f0824", "1767727f", "120535b595c7b04e", "fixed ModExp vector 1");
		Check("b6f675cc81e74ef5e8e25d940ed904759531985d", "f611e20b8f6b0d549b6f03675a1600a35a099950d8", "6cad4a268d116ece1738f7d9", "28192afbd615fe3c64e079e9b44e3abeba9c1ab6", "fixed ModExp vector 2");
		Check("953f48f1a09f76b5a170b33839263059f28c105d1fb17c2390c192cfd3ac94af", "8e80becd7b03898d190f9ebdacc0cb1e29c658cda1495e60af593bd04cf0fd630f1f29d0da9", "1e8a6a63ec24ede6a46b4cb2424a23d5962217beaddbc496cb", "661f2e842773ad7091f624b070ce180d1cb3446c69d4a82c4a35d66681a55a11", "fixed ModExp vector 3");
		Check("9012f037b64ce4228c38fb2918f135d25f557203301850c5a38fd547923a736994e3bf911a61dbe22e44158bae97ba94d0eda82f8f6d05584ef8aa3892276659", "3f4cbd87ad5c90a9587403e430ec66a78795e761d17731af10506bf2efc6f877186d76b07e881ed162ae2eb1547f15052434b9b5df9e7769b10f4205b4907a70c3", "9be4bcfc49b64a0872e6cc3ababced2057ee05cde00902c77ebff206867347214cdd2055930d6eaf14f4733f3e7d1bfbc7a2ea20b2f14c942e05319acb5c7427", "15b96e496af2f13159fe2ccebe6daecd335972cdc88d1c64156bd7b1fbe4460b21c780599a9042c630bb3af721ac60a3a4cd1a88386718102208f2eee4120e1a", "fixed ModExp vector 4");
		Check("919a72d174c9df6acc011cdd9474031b7f26144b98289fcd59a54a7bb1fee08f571242425051c1ccd17f9acae01f5057ca02135e92b1d3f28ede0d7ac3baea9e13deef86ab1031d0f646e1f40a097c976bf46c697d2caf82eeeacbe226e875555790f82ec1d3fcff2a3af4d46b0a18e8830e07bc1e398f1012bd4acefaecbd39", "37e62aa0a1df9fd789c6539382b0537e65affb2297631a992f0ce583505c6af0758d5563dab2cd31ee315128862c33a4fb774eb5248db40af72158370d269a9a5ae658f33fe3b890b93f448b3a5aa3c814f426dcbb394fb36bb2d420f0f88080b10a3d6b2aa05e11ab2715945795e8229451abd81f1d69ed617f5e837d70820fe", "f52ddf5d616499c9e25a7605aec6f0245bd86d40fc891b4a6a50df4db4d66a3a47469a4d8cdb305fdd2e16096e36aab0d1bc52d9230d977ee22571594720771f8ca8181166d2287672fdf2022a96fb1a14a0f9e77f1b103cdf1582b0eab477d26415479c65dc9f503f63af83bd0561e6211c70cf49952399c4aaeac137dc76fb", "51cafb0082bbb7eb5383f0cf509061185411383caec9858c016d048cba404b180a3de0553c2a5a2d31934210f26866cf46f65b83fb257c803a6b7f84fefb78dd4eef33a085a898d6488b378f93168511125fdc557dbb48a2239d12659905c0367c174dd214792b6daf26e6d35cb582834368a51fc25fb29255baac5ac8cb97e7", "fixed ModExp vector 5");
		Check("9a81682c64e50cad66237a0465e7e4236472f1a38f2c6ec8cc4169a3ae3a2b7fdfe01893f3aed0b6c7ac1491def88334e647cb8f74e69a5d0dd27a65bd628881ad1b72dba7abe1c29e1a8ef4f341e07a83f73f16dbf4a8b2b0c4312d20203626f3fe39c0519088f590fbbd119c1caaf75e8766ed88daf4016b4013ef254b0c4e010c4759482c9cbc43435cc52eae05cf96d0cc5fd4c28c2e7c26847f0316909e3bbbe9eaa8948c893b61867626bb7dbd2d1c9af0153e7c2a26a2c0bd3b1287ff", "215fc899e4fd58dbe7bdc968b7afb2c68774b15d7fa529ba3fe3bfada7cf20724d953ee261d87cec31f7296ab7961fd925d39d0a89a2ef80f58ee8571f4998d7c4093f6dea268aa872607679d6050914a9d33a01c353c631cdfd43f371200339d068739fa9d1de2a05d158a2ff2ee4e4519f9919c895fd7b326b94c7f9118bb16000f49c81a358ca00d75985d99c94309570dc1951c2442f9298cb3a570ccec313571810afc132d0d113db17d30cbc97d0fef792866836886a260cd0b7b45145c", "c9d488b1cfbf33609cfc865239194242a2eddbbd5464ecc280b0c08bc77024208aa4248c8857f9a43908f227c59db9165b0ee76f2ac34446e883a1d45de0099784b5a81842d87208d86f40f6b239f3c7174c77a2dd02de92a49636a2fa7f0eab4c4f9b0687322e25c215a82a06ec41adea0575438b0d590bb0a844e52587be6b5c9bcf35873be078f3b7a50df373ca533488f87605e999f3842e7fc229540a6eb12aa1f6d42fddbb7a86f7a243c71b9abd87a86557b6fb7ebfeaa1551a28f7b3", "66dce14d7b7a9a833f98223e9118bfb20a5c1b1a5bd80c89c91e05c1f5dfc0ddeae9c9e3d52c8437aa5793049b40d355fe9c84db41417815a1f6fb927e61865bfaca5a51794bfcc292d4e10c437365f00651507acbd97cb68d3ecfebf667389e6b2a6cfff1b32298b911b1c92de1e5200b4f7b59c8e92c7c9dc60b2a199917663b3fabfdff39afd80a0c278e896ab1c333e4320647938539beb98d6050805ff04e719530fb87c639f26b85ed693deb02ef12d3a6112e92497c43780233647881", "fixed ModExp vector 6");
		Check("e3771407e8e727891eb20109a91c2439d5ab8b4d15b40aeba4a45effccb573d95810d60ea72991b9e8c147437abec539007d1034d726c86b9c3a23cde67a9b75fc3947249fc2d0a17b8f2ab53451d0135675f6ad325b55dd785729763a12917c1a26f88938703800149e259b5d58c705f979d04af47aebdd597a1ecffcf00fecb91ee9e5efe09f07cefe2a1f727d83495822cb77f4de2c089aea6429b1491e243192b7044259405278e4b98d4787f93bca44eb860726e25cfd56a926076b3e36bb2313f55b06258e7e26f36a8483f8b8332dd3313a0b9965cda6c6fdbd68516766934036d17e44973d4882a5ce5b2a9231f51707da45e18ac2216b02fc241d0b", "360dfb85c0dd37ee91531dec4f4df2a8b79fc8e80b36f0e228923a5ef88ef02090bbfdefc1586ce03f91a4f44f9a6511445b9f3635cf88c422bcca2a92b03a56cc1057a40b22188287e8c5c715f8c74fc1e27e9e06f59b44e92effddeeaa842bc19796f74adfaf55496988af3fbd39630d69c9011ef256badf9a7e6529bce76e9f477216e9ee7a46309973f798626b1cffc070d710920859634fe3c9c8f2b855c1f28aaca51b98c67c215bd448ff26149edbe4c5ce666c1494e7691b06f6555abfeb8c9817af8be8831f237e45acd02c5e116353d03551fd8f9a2c68e45ca04c79f6f15b6ad2db3997fe39639be7a605a91330698a1c0093492b6246771c8450070", "8f6f915fe21b37ca1b29fc99c6c80e2bc8c614b27b8444d18e31704187ddaeb784b28054aead44b0537390e50fcf31ca8e752fdf1ece615db9a6442e9e7d6b377936d536243d35702c1eea1f265974a7cc966f46c6aa7d550101b8119bca3cb72ee0289dc6c91b9270ac06acdf70301704c9d78d82b335998604871926debfdb8825ae562179b37d806c10b5e0cfab4ceaefc4d2d3bf6d016bae4b5b844a7034e77ffe48d0a6ec179556585ea997f351754a09cde5cfedfa5a9196f0bd6b881ae8f6e0bd0f977044218e0b7bd58dcdb46b4468068b5ab3ee4265bb31537409029620bf0dc38084a03d93fd4c804c25d64affdcd13678bc8d40783f0a072a98d3", "785b91a3802fda8537cf624b9793ec7f406c39b5fb3b13f098a13fadea2cf6f50f70898ec0dbccf8244adec0d159083344d70d43c1caf4fe3ffafcacb8e1640f0db6a04b607394b42cfeebe9453319197c8903b68454a879111a3fcd1888b5d19e28b75d0b6156c433ee17a68a9ba75e8d3d250fba7f1acce788fee88f576dfe044156d71d088d2a64a6f85b7d5fbef02da4f93c91c7dda7dc7ecd8de79888a8bb044b546e171afb609c51704d711ae0d4f955315ad8db8219c1e4014233ad86aa0c89ae0109ff0c59ff104269f491e31ec5c7cb6ab60643d310242312d4014277d74b9a78af565d966be242b819992c8c7e3fafcc9d71e048f1c0cfc7fa9b6", "fixed ModExp vector 7");
		BN.AssignHex(m, "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", 64);
		BN.AssignHex(a, "0", 1);
		BN.AssignHex(e, "10001", 5);
		UnitAssert.True(MX.ModExp(a, e, m).IsZero(), "zero base");
		BN.AssignHex(a, "1", 1);
		UnitAssert.EqualInt(1, MX.ModExp(a, e, m).d[0], "one^e = 1")
	END TestFixedModExp;

	PROCEDURE ToShort (IN s: ARRAY OF CHAR; VAR d: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO d[i] := SHORT(s[i]); INC(i) END; d[i] := 0X;
		RETURN i
	END ToShort;

	(* a mod m против значения Python; векторы построены на границах (a = m*m, m*m-1, m*k+m-1 ...). *)
	PROCEDURE CheckMod (IN ha, hm, hr: ARRAY OF CHAR);
		VAR a, m, want, got: BN.BigNumber; sa, sm, sr: ARRAY 1100 OF SHORTCHAR; n: INTEGER;
	BEGIN
		n := ToShort(ha, sa); BN.AssignHex(a, sa, n);
		n := ToShort(hm, sm); BN.AssignHex(m, sm, n);
		n := ToShort(hr, sr); BN.AssignHex(want, sr, n);
		got := BN.Mod(a, m);
		UnitAssert.True(got.EQ(want), "Mod agrees with Python")
	END CheckMod;

	PROCEDURE TestModPython*;
	BEGIN
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec200000000000000000000000000000000000000000000000000000000000062c1", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "0");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec200000000000000000000000000000000000000000000000000000000000062c0", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec200000000000000000000000000000000000000000000000000000000000062c0", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec30000000000000000000000000000000000000000000000000000000000006221", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckMod("10000000000000000ffffffffffffffffffffffffffffffffffffffffffffff60ffffffffffffff60", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "62c1");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "9f");
		CheckMod("4105cca7b53302fc154cd2aad7185ddaee82ec3ffee5a5b28d1fe1daff6665896822a6b24735af1ca7a114907513923715c1d2dfa9964aef012d0ea67ff12229", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "cabcc2dbd1e489ade257ecac0d35dd3139128e9efa3834d4a7fa55ab208a4b18");
		CheckMod("902a174f11fa2ac0079dd25a49fe85b0834c687a3acb6266c20ba2c250b601a286f7108e3891ffd58f72f69fe3a4abba8f2417f9e22e7c3e9667027ea32035ec", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "111b8aaa62f28d1a4a789cb3d8b9b45c1b98fbe466809a111ba1192ec42b7170");
		CheckMod("ffffffffed52a24135b00a5436a80bdf0023b682af5570eed8e94b150452ee66f54244bc", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ed52a24135b00a5436a80bdf0023b682af5570eed8e94b150452ef05f542441d");
		CheckMod("100000000ffffffffffffffffffffffffffffffffffffffffffffffffffffff60ffffff60", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckMod("fffffffffffffffffffffffffffffec2000000000000000000000000000062c1", "ffffffffffffffffffffffffffffff61", "0");
		CheckMod("fffffffffffffffffffffffffffffec2000000000000000000000000000062c0", "ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60");
		CheckMod("fffffffffffffffffffffffffffffec2000000000000000000000000000062c0", "ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60");
		CheckMod("fffffffffffffffffffffffffffffec300000000000000000000000000006221", "ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60");
		CheckMod("10000000000000000ffffffffffffff60ffffffffffffff60", "ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "ffffffffffffffffffffffffffffff61", "62c1");
		CheckMod("100000000000000000000000000000000", "ffffffffffffffffffffffffffffff61", "9f");
		CheckMod("6b77730f65bd9acbb57a6a1dfaf8cda9601e5b45785116080d650372e90794df", "ffffffffffffffffffffffffffffff61", "1f4ed1d5a9143a8dc46cec11c98f7a73");
		CheckMod("32d03fdda123f50190f5380e12b2a3f4c6e6f1462fbad75fa47908352a589463", "ffffffffffffffffffffffffffffff61", "563e9bed45100358acc6d8f2c74c7ccf");
		CheckMod("ffffffff03e0d681552454f14fab6e9f164f15b2", "ffffffffffffffffffffffffffffff61", "3e0d681552454f14fab6f3e164f1513");
		CheckMod("100000000ffffffffffffffffffffff60ffffff60", "ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffb8e0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000004f0b1", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "0");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffb8e0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000004f0b0", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffb8e0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000004f0b0", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffb8f0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000004ee77", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6");
		CheckMod("10000000000000000fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6fffffffffffffdc6", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "4f0b1");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "239");
		CheckMod("fd7410696bb6a3de65151c401dd377bf623d8eb7a4ca83b26b52b08d21870f0bc4ff64debb5d6b48fc3b66fa30d0b19482450164728a6fcf303a07b28f2df760ae9ca08b2d7c50487ca07386cc099a1e77064c2c0f552c9402cdf2af19de2bc1b4ff00ae3f1347de2274ea181e34b3f1ec3fbf4dc20ef16468f918d8f6cdb2f8", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "5951adb966e8997288c3e09170ec27fd1d882595573e4248d985c5e9f0e9cea90a633bcb1b6bd16c27ccc2e9e0f6707779fd79057c174e699f434b933fd6cec");
		CheckMod("feef16e964ef2ebe2ff3600735f11af2050684bfe286852cff769e374ddc74c897bdd982cdac6046f9903b72f88ece64dd44fd3645114889001edc8e367e5b373323ed31fc978769084e5b4de0ea19ead6f6774ac520795ca263373627978c41e07f4e31d920e2835933716aa446aa2dc55cd63a20e51ee95585aa37bbdaca90", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "d48dd9f354366c219c3ecb54c5cefdd8027385c9421e7a607108e02236971e1b2577c1ecfd42e0440ac793f519af685d93b3a3d9a44f576a9a1de24edab871d5");
		CheckMod("ffffffff20918fa7740572419f452c075f27ff085e617f8e99edbce703f8670d3e361858a2f7647a952e1b8b356f8bd11711eb571304145212ca3f7062dc069d4bdbf2c9", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "20918fa7740572419f452c075f27ff085e617f8e99edbce703f8670d3e361858a2f7647a952e1b8b356f8bd11711eb571304145212ca3f7062dc08d64bdbf090");
		CheckMod("100000000fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6fffffdc6", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc7", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdc6");
		CheckMod("40000000000000000000000000000000000000000000000000000000ffffffff000000000000000000000000000000000000000000000000fffffffe00000001", "80000000000000000000000000000000000000000000000000000000ffffffff", "0");
		CheckMod("40000000000000000000000000000000000000000000000000000000ffffffff000000000000000000000000000000000000000000000000fffffffe00000000", "80000000000000000000000000000000000000000000000000000000ffffffff", "80000000000000000000000000000000000000000000000000000000fffffffe");
		CheckMod("40000000000000000000000000000000000000000000000000000000ffffffff000000000000000000000000000000000000000000000000fffffffe00000000", "80000000000000000000000000000000000000000000000000000000ffffffff", "80000000000000000000000000000000000000000000000000000000fffffffe");
		CheckMod("40000000000000000000000000000000000000000000000000000000ffffffff800000000000000000000000000000000000000000000000fffffffeffffffff", "80000000000000000000000000000000000000000000000000000000ffffffff", "80000000000000000000000000000000000000000000000000000000fffffffe");
		CheckMod("80000000000000008000000000000000000000000000000000000000ffffffff00000000fffffffe", "80000000000000000000000000000000000000000000000000000000ffffffff", "80000000000000000000000000000000000000000000000000000000fffffffe");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "80000000000000000000000000000000000000000000000000000000ffffffff", "3fffffff800000004");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "80000000000000000000000000000000000000000000000000000000ffffffff", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffff00000001");
		CheckMod("9c461cb5d15b77f23a775505e88e752f4f91540c27756991a0931ed42ecdcc0a62d74145ddd4a05422bfb8e0931719fdd5157e9d7bd55ee6965768e0f589d99a", "80000000000000000000000000000000000000000000000000000000ffffffff", "78ac8acd0b9ce62cc691788dc5115c44254d53928999f463eafa8147e20cfed9");
		CheckMod("46e737a9785f3006d08253cadea575581448ee9e184b63645cd99c762dbe00f677085f7a4ac77f7197cc71c74d1e229b6b66a3857c588ca23609718ff274921a", "80000000000000000000000000000000000000000000000000000000ffffffff", "14186ebf9a8137e97b862eace1d7300f6361b9f8f33c1a7fafdd87333253b562");
		CheckMod("7fffffffc1536363f6724ba08329c05b09e803191bea85931a953ccb0c2282646be49ee8", "80000000000000000000000000000000000000000000000000000000ffffffff", "41536363f6724ba08329c05b09e803191bea85931a953cca0c2282666be49ee7");
		CheckMod("80000000800000000000000000000000000000000000000000000000fffffffffffffffe", "80000000000000000000000000000000000000000000000000000000ffffffff", "80000000000000000000000000000000000000000000000000000000fffffffe");
		CheckMod("fffffffffffffffffffffffffffffffdfffffffffffffffe000000000000000100000000000000020000000000000001", "fffffffffffffffffffffffffffffffeffffffffffffffff", "0");
		CheckMod("fffffffffffffffffffffffffffffffdfffffffffffffffe000000000000000100000000000000020000000000000000", "fffffffffffffffffffffffffffffffeffffffffffffffff", "fffffffffffffffffffffffffffffffefffffffffffffffe");
		CheckMod("fffffffffffffffffffffffffffffffdfffffffffffffffe000000000000000100000000000000020000000000000000", "fffffffffffffffffffffffffffffffeffffffffffffffff", "fffffffffffffffffffffffffffffffefffffffffffffffe");
		CheckMod("fffffffffffffffffffffffffffffffdffffffffffffffff00000000000000010000000000000000ffffffffffffffff", "fffffffffffffffffffffffffffffffeffffffffffffffff", "fffffffffffffffffffffffffffffffefffffffffffffffe");
		CheckMod("10000000000000000fffffffffffffffefffffffffffffffdfffffffffffffffe", "fffffffffffffffffffffffffffffffeffffffffffffffff", "fffffffffffffffffffffffffffffffefffffffffffffffe");
		CheckMod("1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffeffffffffffffffff", "100000000000000020000000000000001");
		CheckMod("1000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffeffffffffffffffff", "10000000000000001");
		CheckMod("852395744b1e943e7db224cb98b20411e7a28cbdd2df2c206bba8d2141c9886e64409ddbb45f51c3bd65693b3d0840fb", "fffffffffffffffffffffffffffffffeffffffffffffffff", "6e904761259a20bf4eb8e4d96b0f16352a2b8b6d5b06015a");
		CheckMod("205bc308119b4fe5fa285a0db869135ccd86a9261b4de3fb8325943810327d93bf417fd5a9e05ab48cd0f9d40d8efada", "fffffffffffffffffffffffffffffffeffffffffffffffff", "9da9b14dda36e0d6a74c46118f32a1f27ab366023a782ebb");
		CheckMod("ffffffffea3a0683ead81dcd365fdcd547bc754912fad8019d42f671", "fffffffffffffffffffffffffffffffeffffffffffffffff", "ea3a0683ead81dcd365fdcd647bc754812fad8029d42f670");
		CheckMod("100000000fffffffffffffffffffffffefffffffefffffffefffffffe", "fffffffffffffffffffffffffffffffeffffffffffffffff", "fffffffffffffffffffffffffffffffefffffffffffffffe");
		CheckMod("100000000000000180000000000000075fffffffffffffec800000000000000a9", "1000000000000000bfffffffffffffff3", "0");
		CheckMod("100000000000000180000000000000075fffffffffffffec800000000000000a8", "1000000000000000bfffffffffffffff3", "1000000000000000bfffffffffffffff2");
		CheckMod("100000000000000180000000000000075fffffffffffffec800000000000000a8", "1000000000000000bfffffffffffffff3", "1000000000000000bfffffffffffffff2");
		CheckMod("100000000000000180000000000000076fffffffffffffed4000000000000009b", "1000000000000000bfffffffffffffff3", "1000000000000000bfffffffffffffff2");
		CheckMod("1000000000000000cfffffffffffffffefffffffffffffff2", "1000000000000000bfffffffffffffff3", "1000000000000000bfffffffffffffff2");
		CheckMod("40000000000000000000000000000000000000000000000000000000000000000", "1000000000000000bfffffffffffffff3", "ffffffffffffe02c0000000000001fd7");
		CheckMod("200000000000000000000000000000000", "1000000000000000bfffffffffffffff3", "fffffffffffffff4000000000000000d");
		CheckMod("3fc2a9087219c1da6953404844e9e4a511b41900043e3ef5bfbd7d143437f5ab", "1000000000000000bfffffffffffffff3", "3c2ebfcac31368323e58bf9a2c6672ee");
		CheckMod("15e68b7ca482ea7709a07953a6e1db37769bc2ed70676e5bcae8836d9f765928e", "1000000000000000bfffffffffffffff3", "1799e72821af214af91acb8d9279b1e9");
		CheckMod("fffffffffb019e007349dbb8e414a89d236eba2c", "1000000000000000bfffffffffffffff3", "fb019df47349dbc4e414a8aa236eba1f");
		CheckMod("1000000010000000c0000000bfffffff2fffffff2", "1000000000000000bfffffffffffffff3", "1000000000000000bfffffffffffffff2");
		CheckMod("fffffffe00000002fffffffe0000000100000001fffffffe00000001fffffffe00000001fffffffefffffffffffffffffffffffe000000000000000000000001", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "0");
		CheckMod("fffffffe00000002fffffffe0000000100000001fffffffe00000001fffffffe00000001fffffffefffffffffffffffffffffffe000000000000000000000000", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "ffffffff00000001000000000000000000000000fffffffffffffffffffffffe");
		CheckMod("fffffffe00000002fffffffe0000000100000001fffffffe00000001fffffffe00000001fffffffefffffffffffffffffffffffe000000000000000000000000", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "ffffffff00000001000000000000000000000000fffffffffffffffffffffffe");
		CheckMod("fffffffe00000002fffffffe0000000100000001fffffffe00000001ffffffff00000000fffffffffffffffffffffffffffffffeffffffffffffffffffffffff", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "ffffffff00000001000000000000000000000000fffffffffffffffffffffffe");
		CheckMod("ffffffff00000001ffffffff00000001000000010000000000000000fffffffefffffffffffffffe", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "ffffffff00000001000000000000000000000000fffffffffffffffffffffffe");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "4fffffffdfffffffffffffffefffffffbffffffff0000000000000003");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "fffffffeffffffffffffffffffffffff000000000000000000000001");
		CheckMod("4fd26ec4b372c56b5b8349cee903aefa798c06fe0494b6d2ec7038c908fb09a0970216fc23edcb04f2650b71959de095859dcac8b0f3e5fdbb9fab2ba82cb2cd", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "ccccb65144030035e202dad9e119a7f76102cf59d04c25cf64d86dce2c123004");
		CheckMod("1138a4e46a3b2813a8ed24660b287da3097a438d2057eb9717c7b64e067b809d17c023772777be7904d3d997658f1c978041ce124c327bca470ba13bc489c134", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "73fdc19413446df8128ae84affd5e6d822f8990951a3b9904fa1d41fbb01ea75");
		CheckMod("fffffffebcb5d0e5bcb1cec3efae0b46e6733cb90b620dc5bcac64625e268f9f8bcce7ce", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "bcb5d0e3bcb1cec4efae0b46e6733cb80b620dc6bcac64625e268fa08bcce7cd");
		CheckMod("1000000000000000000000001000000000000000100000000fffffffffffffffefffffffe", "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", "ffffffff00000001000000000000000000000000fffffffffffffffffffffffe");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdfffffffe0000000000000001fffffffe000000000000000000000000000000010000000200000000fffffffe000000000000000200000000fffffffe00000001", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "0");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdfffffffe0000000000000001fffffffe000000000000000000000000000000010000000200000000fffffffe000000000000000200000000fffffffe00000000", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000fffffffe");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdfffffffe0000000000000001fffffffe000000000000000000000000000000010000000200000000fffffffe000000000000000200000000fffffffe00000000", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000fffffffe");
		CheckMod("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffdfffffffe0000000000000001ffffffff000000000000000000000000000000010000000200000000fffffffdffffffff0000000100000000fffffffeffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000fffffffe");
		CheckMod("10000000000000000fffffffffffffffffffffffffffffffffffffffffffffffefffffffefffffffeffffffffffffffff00000000fffffffe", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000fffffffe");
		CheckMod("1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "10000000200000000fffffffe000000000000000200000000fffffffe00000001");
		CheckMod("1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "100000000ffffffffffffffff00000001");
		CheckMod("a98a372e9ffd6a1803b8676692a383287ffb20e6dd0c8b9407bfc096ca604e28f1b9ab7c6aca8c4adb77b923df007dfa13e222b8e69d2f3b7928c6a1af65b9a415bdc39d5a11cca557740511ea3d9be7f6a00758cb1386532129d338b4251188", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "300d93dedfe9de67cf09f70a942e2aa61e5089c57ef4a7dfc8532fb26459c362a963edce00382942d4852c7f7ff742e3");
		CheckMod("41d812cdfe4a5ce01d96ac56a3b000431734bc4414881edc127eeabe9bdeb397c157aa15550802044530ab7ee272026377fbf68b6455895ed441c62b59e071980ff92f2421c8131a824ebd5707cf48a6849ecc7b86530a7f6b5e054e7f596d67", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "766e690070c61508752f7bd994b953edb1b43d07bc2b75cdef2b1ae56370903f5484b3dbba6bc77c6a8f1dd4e13a0996");
		CheckMod("ffffffff05b4d7567b1ffc6a16759ecb99edd4d14f6b8f6007a04e6483b852d6c00dc63d84c955f21572c0748a8f7aedd69f6b17", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "5b4d7567b1ffc6a16759ecb99edd4d14f6b8f6007a04e6483b852d7c00dc63d84c955f11572c0738a8f7aefd69f6b16");
		CheckMod("100000000fffffffffffffffffffffffffffffffffffffffffffffffffffffffefffffffdffffffff00000000fffffffffffffffe", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000fffffffe");
		CheckMod("503762befcacd878e7e451fb2fea35425fd425f579beb069", "8f4d3e27dda1494c73cf256d", "0");
		CheckMod("503762befcacd878e7e451fb2fea35425fd425f579beb068", "8f4d3e27dda1494c73cf256d", "8f4d3e27dda1494c73cf256c");
		CheckMod("503762befcacd878e7e451fb2fea35425fd425f579beb068", "8f4d3e27dda1494c73cf256d", "8f4d3e27dda1494c73cf256c");
		CheckMod("503762befcacd878e7e451fbbf37736a3d756f41ed8dd5d5", "8f4d3e27dda1494c73cf256d", "8f4d3e27dda1494c73cf256c");
		CheckMod("8f4d3e27dda1494d031c6394dda1494c73cf256c", "8f4d3e27dda1494c73cf256d", "8f4d3e27dda1494c73cf256c");
		CheckMod("1000000000000000000000000000000000000000000000000", "8f4d3e27dda1494c73cf256d", "4a0616b457d5d7ca15435d06");
		CheckMod("1000000000000000000000000", "8f4d3e27dda1494c73cf256d", "70b2c1d8225eb6b38c30da93");
		CheckMod("c7aa8cf37f4bd0521ce606fdb2c60fddf517e3823aefce2e", "8f4d3e27dda1494c73cf256d", "599f159ee21ae4ea58de44d5");
		CheckMod("83e774962f67a201a74c3d9f58cacd929bdbfebf245372f8", "8f4d3e27dda1494c73cf256d", "4d1079ab5e320f4a02e50777");
		CheckMod("8f4d3e2779bf6af31ae35eb7c00cc53e", "8f4d3e27dda1494c73cf256d", "2b6b5fce84b5829733dbeaab");
		CheckMod("8f4d3e286cee877451706eb973cf256c", "8f4d3e27dda1494c73cf256d", "8f4d3e27dda1494c73cf256c");
		CheckMod("e7ee9e2ac9146c11f4234650ec2841ed0b8a8452267e094bdc017057780862506cf838a9b9525c39", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "0");
		CheckMod("e7ee9e2ac9146c11f4234650ec2841ed0b8a8452267e094bdc017057780862506cf838a9b9525c38", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "f3ab48767734d7c1c7fde805ec99108ddb5b5faa");
		CheckMod("e7ee9e2ac9146c11f4234650ec2841ed0b8a8452267e094bdc017057780862506cf838a9b9525c38", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "f3ab48767734d7c1c7fde805ec99108ddb5b5faa");
		CheckMod("e7ee9e2ac9146c11f4234650ec2841ed0b8a84531a2951c25336481940064a565991493794adbbe3", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "f3ab48767734d7c1c7fde805ec99108ddb5b5faa");
		CheckMod("f3ab48767734d7c2bba9307c63cde84fa35947b0ec99108ddb5b5faa", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "f3ab48767734d7c1c7fde805ec99108ddb5b5faa");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "7d33864db5391df43bf8f870ae9a056643ffa894");
		CheckMod("10000000000000000000000000000000000000000", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "c54b78988cb283e380217fa1366ef7224a4a055");
		CheckMod("53b3b0ff3dd1e044e448373c7f914fe871227cb2ee283c1ea8f51ac557afaba6e7dd5eedc0f727ad", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "373e38df68e53309fcadff9eb64bd3e23ebf1a7");
		CheckMod("9a8743ea8e34de7d3ba363f4b37b7d3750430b5797a39a1b2ccab369474f8d23356e9438622a74ef", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "ea0a668ac12f694dce554174cdc02ecd6e4f2724");
		CheckMod("f3ab4875bbbfc987b33253985b704487d01b9ce157eaf485", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "38363a3c6269435436d51bffe1594dc433465430");
		CheckMod("f3ab48776ae020383f32bfc7b496f893c7f47038db5b5faa", "f3ab48767734d7c1c7fde805ec99108ddb5b5fab", "f3ab48767734d7c1c7fde805ec99108ddb5b5faa");
		CheckMod("f3bdbc56766c5b7a2fd351c0e483ed5e1d2db0c7e1c8c58bf77490a2839d7684170b801678ad98250c5c3dc668241313b6ffc638a549bec04c15826b824c3f89", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "0");
		CheckMod("f3bdbc56766c5b7a2fd351c0e483ed5e1d2db0c7e1c8c58bf77490a2839d7684170b801678ad98250c5c3dc668241313b6ffc638a549bec04c15826b824c3f88", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bc");
		CheckMod("f3bdbc56766c5b7a2fd351c0e483ed5e1d2db0c7e1c8c58bf77490a2839d7684170b801678ad98250c5c3dc668241313b6ffc638a549bec04c15826b824c3f88", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bc");
		CheckMod("f3bdbc56766c5b7a2fd351c0e483ed5e1d2db0c7e1c8c58bf77490a2839d768510d71e9cfbba09e7da28a6ef9769f98be79d31b23ba898f326f9c7bc044e2245", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bc");
		CheckMod("f9cb9e86830c71c3c79807afb252583afe69d4a2c5a4c0ab0b81b0ca1860bcefdae445508201e2bc", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bc");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "e1dce1cafd098e4a6455311bd2d72eda61fc17e52d3d0a97c97f21bfc7641749");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "63461797cf38e3d323396d6d0ba1987cf62948669a125cd251bbaaf7dfe1d43");
		CheckMod("faf8dfcdf33335b6106b6a04b6125e0c0a62f486d945bbf3e5498256d64be5f059ca6ef07f1876d322720c5422dc73ab35bb849851054839ebb9c59695468325", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "ee15d5f123afc3b4ed9e0452cb5e0d98e9ed5126e30915245b3b0ec771fd1fcd");
		CheckMod("e73e596cc903d39a0cdca4210811dd9e159ba0cd38006efa41efc74fdd199adb6428b860b047a9c08746a37606e5bbf5d25f2208d820c21def24d6813c88d2af", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "ac11d8717e6e9dbe851d1a33a030130961eeac3769fae866d4b59c0536cdf8a1");
		CheckMod("f9cb9e85db4308f8be958583016ad508fcbe43a03d4853201b55e1ee5e7b845eceba4f6b", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "520235bc73d58e1c9ff157b9fb66be9ed786e466d6d076d0b75de6f250bc3228");
		CheckMod("f9cb9e877cd8104950d8daebfd124fa15fe351f1c6fc45ac71431f835ce6280d8201e2bc", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bd", "f9cb9e86830c71c2cdcc69292f45e678309d6b79965eda32dae445508201e2bc");
		CheckMod("5ac36fc93a31b281b2b282a5bbe38c3b650392c4a1c182f6ef007734a594741717b114eb7d1b840187bb83ca797242fd6ac67f7cca15ce4963e53f91d975255a30789f6e42490dead0d9db71e4560dd3820d39e329cacc05c4ef2dbbe68f4b001dcc1a07fd7878b44f3209f1d0a191e85d775325cf8892eb586c181d6e825531", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "0");
		CheckMod("5ac36fc93a31b281b2b282a5bbe38c3b650392c4a1c182f6ef007734a594741717b114eb7d1b840187bb83ca797242fd6ac67f7cca15ce4963e53f91d975255a30789f6e42490dead0d9db71e4560dd3820d39e329cacc05c4ef2dbbe68f4b001dcc1a07fd7878b44f3209f1d0a191e85d775325cf8892eb586c181d6e825530", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe78");
		CheckMod("5ac36fc93a31b281b2b282a5bbe38c3b650392c4a1c182f6ef007734a594741717b114eb7d1b840187bb83ca797242fd6ac67f7cca15ce4963e53f91d975255a30789f6e42490dead0d9db71e4560dd3820d39e329cacc05c4ef2dbbe68f4b001dcc1a07fd7878b44f3209f1d0a191e85d775325cf8892eb586c181d6e825530", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe78");
		CheckMod("5ac36fc93a31b281b2b282a5bbe38c3b650392c4a1c182f6ef007734a594741717b114eb7d1b840187bb83ca797242fd6ac67f7cca15ce4963e53f91d975255ac8e726394d01b95273455ad495db3cfb65fd33a3f90fa9454ed6ff1afdc57a254218c9a44b242d35c185f7b7e8ba0b7b8d20674b9a891b3ef598800b0fc253a9", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe78");
		CheckMod("986e86cb0ab8ab683ada062dbc3dda8f865b792380ca0c676dd7cb1fe67b0c64ae3480fb64e1e3a696a09d6265c42e14a1fd01ebe31901e6ccd57c136c4086cc9d2c67eda13ffe78", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe78");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "8a539c0b06cb456ca132ef50ee6f9992d3ceea85bd5ddba18d855cf74881698ad77d52ea3684d7a6cc5fd41dcad8b99da9e1b6c5b1699b668507bfe94bfde936");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "67917934f54754985d94809d4e7ad0d81c10063f30bb22c076182ea0e8c9d0dadbb35063b2544b7e8dac1239e7e7866cd056ebda34ff77ac62d398125ec00187");
		CheckMod("fbe840360c046d96cbfe2f8d24105a49c77d357f3cc6d62d44339c10d4652689c4eb26e0065479e4309e7f98746fe5b967ba784822c91b83a417a0fe04e4a7fa9064dbd9caa0a141a637a18a4f1c9ce25aadd0d29211a8d847f439f3b568d623ada219c60a9efbc19b88b1e5df71b99447331d97080f73bbd42779f5131e2d48", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "2306083701c20130f57f343ccca034cf926188e4a71c961fd2cd7f9cce7a3be332c1dfd87501112f5f81810178e7a363fa066740e0fd9960b54936d87c2e23f8");
		CheckMod("7d943b88d8f49e8830d5a3638e142d3097c9f421715ac096424851548ebd717caa023ee9af9e9ee71114d1e7911215fb9566b3590b6e6a8a456e5345d3fc910b6bd532b8cd90dbed2f81a756da07234d983d2c3848213f3274818aee3e97a12431bfd5209bdb69a94f875ea8ad98c8aac7c67dc3c11781f7b4efad9cd0f43aba", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "8a29110d588262d5c751459f45b90d8c39f90f812dd96b620942c3fbb6d3e87988ebd52478e21103c14b051002c19aa9b6d750312dbe5f3d418bfbb079a2ed17");
		CheckMod("986e86cadb5f8166ae063347486cb12e1a69f0529e7a6159855f06426696d27271d3fada521fd993e63eff07a4f367e4b4dd0bc11b72b7ed57664fd1f6764df911430448", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "69155cca16535f4c39530168e7ff25b9b3257ddacabc1222d94874ac64bd7a6328c0d4aec196c5c2ff2edc179d4c712e801b43bf853a7037f262b76db28302c1");
		CheckMod("986e86cba3273232ad242aca53f0ae8a957528e8b334d700592cae9ea11e00843b82dec171f8641dbfffa2478a6c675947c18db8faa99c79682cf0413e6c6666a13ffe78", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe79", "986e86cb0ab8ab67a26b7f62b1852f27e3eff9c0cf44dd3f89e7d15f17362f25244caf9c4dabb4817253edc6181879932fa91425cb0088539d2c67eda13ffe78");
		CheckMod("a1740789eea874f52a0a5dbda67385de124d6f06ae6d5f622bad11fa34ed1ec9388842f0fb7bf3c089377156617a679ab0fd81a565f06ef53815975701411980241da583a5b52e6a180722a3346689c813448f82eda50531ea2595581716146f05852f560cb012f4b1e25ed9d6d654e4e391cab1fd95f0ee29df69c498767e417d4602f5c53f8fa9965f34418d6ddf6efe694bae8ca5ff7f91d29f099c25ae05aaa471ad558ff88830c81e1268de4772a19e97038650681be26e1c21789604f2c68b73fb4ae4edc2201a92414b938232b86426056274b8f2f0e7311ecaeef8a5d76d568f791a0eafae28fa5de6549835ee38daf7ab0d42639629833d4afdf0f9", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "0");
		CheckMod("a1740789eea874f52a0a5dbda67385de124d6f06ae6d5f622bad11fa34ed1ec9388842f0fb7bf3c089377156617a679ab0fd81a565f06ef53815975701411980241da583a5b52e6a180722a3346689c813448f82eda50531ea2595581716146f05852f560cb012f4b1e25ed9d6d654e4e391cab1fd95f0ee29df69c498767e417d4602f5c53f8fa9965f34418d6ddf6efe694bae8ca5ff7f91d29f099c25ae05aaa471ad558ff88830c81e1268de4772a19e97038650681be26e1c21789604f2c68b73fb4ae4edc2201a92414b938232b86426056274b8f2f0e7311ecaeef8a5d76d568f791a0eafae28fa5de6549835ee38daf7ab0d42639629833d4afdf0f8", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710734");
		CheckMod("a1740789eea874f52a0a5dbda67385de124d6f06ae6d5f622bad11fa34ed1ec9388842f0fb7bf3c089377156617a679ab0fd81a565f06ef53815975701411980241da583a5b52e6a180722a3346689c813448f82eda50531ea2595581716146f05852f560cb012f4b1e25ed9d6d654e4e391cab1fd95f0ee29df69c498767e417d4602f5c53f8fa9965f34418d6ddf6efe694bae8ca5ff7f91d29f099c25ae05aaa471ad558ff88830c81e1268de4772a19e97038650681be26e1c21789604f2c68b73fb4ae4edc2201a92414b938232b86426056274b8f2f0e7311ecaeef8a5d76d568f791a0eafae28fa5de6549835ee38daf7ab0d42639629833d4afdf0f8", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710734");
		CheckMod("a1740789eea874f52a0a5dbda67385de124d6f06ae6d5f622bad11fa34ed1ec9388842f0fb7bf3c089377156617a679ab0fd81a565f06ef53815975701411980241da583a5b52e6a180722a3346689c813448f82eda50531ea2595581716146f05852f560cb012f4b1e25ed9d6d654e4e391cab1fd95f0ee29df69c498767e424893876a6929b7f6d22f6788125330cf3069e099644f4d6d291bbd2d0cec53bdfe2c67c0cc546136f7fa3ad27091c5873b1f2928c4406254c39947b0a94781fdcfabfe605a23ab95304625ccd2d780e98d4e8bd5664bcf77906c89c4f340810d7dd863c816af932e6b5291b18dbc0fcc623053a2a207a01bfb9440b0466ef82d", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710734");
		CheckMod("cb4d8474a3ea284e071db7bb28cf79ad6dd0c8315c8e9f4dc949b30e486ff3a5ead11436e78b0e671aba12d37e77e6c360b2aee545a3784d7aabbdb46ea17743ea4bb5f43ff03ade194c1df09682bc89e515f95b8b1b153b746fbe762c289eec45f065dec5e70ce66394a48c44fcfc1531210ffe9e61d54ed962361df26b64ed656abd72fb710734", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710734");
		CheckMod("100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "69332a88bbfc3841293ae87c353261bc5cddc7de92784ff2facd78d841b49e5250e8e6840556aee72d1a85628eaef2644a98ba5650e48ec2b448a7584a43433b3942627b3c8acf05e0fbeda6219ad8b2a4158d98046e0975a87b3babf296e38ed6adebcb6d42d6d55df7f8cc7f18acc47ee5ca1ff8a99c8461c38bcb15d5c488");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "34b27b8b5c15d7b2c42fccb97b1aae9fcdff6b152856b21268b6e1dc8f395a47ac7809ec893b975138cde33ff84c81eb667f6ddac21005c71ed4d470cf4e82f4f6df759af0c1422cefd46c7478bc01492b159a2ffc28e97b607aa759d7ae77985994f2c7626a7b8142d668ac589888698c0887550905a2479a95428d048ef8cb");
		CheckMod("46773aadc4aaf35a6be1fcde8ce096585790db4f70dee6930981abb61530959b813547e25937c1f0040182fcdb14a009b7e06d03e8f51608430ac63152056395eea93b6fca71067bfa0c31f68975fcdb4f52d3fefa342b15167cd62efb01996463e5a05be665559b3e06d750369a9ad71f9ca6ceb7b8b1a0ec9a5dc8a440f745cc5dcd5fd17f17d2ddbc8dddb8d0c65d1955bf313473f51ffb7a3b3ba6bd134853935c5576b58cc157d53e43f1bae498d1c778e6cbf8f01a80adb24ae11b2b6da715a0fb919dcc0f8ccda80c6076256001b8d526e8f37d7ee327c967a023ecd532668377741af2157354293c2141c6d163522556b8edb5e1e484a550eebf1fce", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "9e69a26f559446e47cd415f51ee433cc4cb539151e6cbc65912052a0531d9d24476a39547f6e7b5c6d962da39fb1cbfd12e87d1b7246ac59827fa80a48f284f3b3ac018c854dbf09becec45ed2d6467a6c0891b56eab7b58b8936d6386ef55765a9e267fdbe723fe1c65732c5fc6fff785331d0d64c8d0df1b443fc49cfdc8b3");
		CheckMod("75b3cfcb58160c3ff6a12dee95bc5e72da484e2582e068f0c3c2aebe319551040622acbd751e7c6793e2f5b33f664b32892d3777e013aa58ffc711c980eeda4182452d649de91fc1a12a4a156f8f699b49c1fa6b6ee91b178c3ebbdddce5808ae50984a12895cf63839165a43ac5cc3c5d047096860ad5a0000ba97967b849f7b7a5278baa35fd7c908c1d849fc30dbc13a4a7e5e3e6b0d1adafe7065d4ccc4d452ca52fc1ffbea9fb087cdc899be701f4371dbb28e65c04ffa4c3b617d82b4e4311fdbe7f71d01898314147fe32e44c920b5f6168668442ff3ca34fb678ac32e20572c1531b3e6b74d96e75415f940c18eaec840551844a93c9a22500d01523", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "24226d81d9cc24c34df0d47a354f305b9c03e73be688cf0bdebce607d862ff16f46cc2ff61976f87abda3a974fcb694e41aadc8c8f5a43e4e83f0c55d7f7b3fa83a3980885d516a82a12dc9da38d0f398fc0819eba9577c2d4c6e1b84a488f588f0be06386d369a0707df76f38ae994ec201bf981605a2edb06670aaf2fbc7f9");
		CheckMod("cb4d84748c59e768b90a6da58bb3135c99f9cd91ad306b705dce2c1b44e4742a13c44b2e3f0a8d36a1a2aec8c6e696220bcb20708ff5b73289c5feed3f0faaf7a941e288ecbf3cd96ff2544dce0dbd706e2759c5ad2455bd14cf5ed3c7d839eac304b6b55ea1747b0bf93e73b7248149c1851d286ebb53efd85d78f30b830aec8e783a19", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "b3bd4390212462ac429df542ecde8a070787b26d9e2e5be56b66ec953102fad31bce1a9b5134fab7866534cd79fe0c5feb864f1ee68acd96ef89597bd0d2d52ee6a1096b6f057e9556f552452080f2ac7e37a50879211cb23f0c0a2944eb31e46776fd34ec652b9ecce6a106f4f51c13ebb86ee269ed1938757cc12a89e9414e");
		CheckMod("cb4d84756f37acc1dfba5b93c0b584a6b6e5e64b09a9e2d86ef26c11080fc3dbc44e9bcbca4c5ec23df6856ecee59ad4a1341039d7708c5e1f1b25c811dca89a39d20770185f48381f6a515e976f92425c2e6486d8c17c54a35c6f2ac7d6e10dcebc95a0440091b75abf1bd264910eea1b5ef0416af1d6635c651b2b60dbc4a7fb710734", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710735", "cb4d8474a3ea284d3bd0334684e55160320094ead7a94ded97491e2370c6a5b85387f61376c468aec7321cc007b37e14998092253deffa38e12b2b8f30b17d0b09208a650f3ebdd3102b938b8743feb6d4ea65d003d716849f8558a628518867a66b0d389d95847ebd299753a767779673f778aaf6fa5db8656abd72fb710734");
		CheckMod("fffffffffffffffffffffffffffffffe00000000000000000000000000000001", "ffffffffffffffffffffffffffffffff", "0");
		CheckMod("fffffffffffffffffffffffffffffffe00000000000000000000000000000000", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe");
		CheckMod("fffffffffffffffffffffffffffffffe00000000000000000000000000000000", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe");
		CheckMod("fffffffffffffffffffffffffffffffeffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe");
		CheckMod("10000000000000000fffffffffffffffefffffffffffffffe", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "ffffffffffffffffffffffffffffffff", "1");
		CheckMod("100000000000000000000000000000000", "ffffffffffffffffffffffffffffffff", "1");
		CheckMod("307784d3a2daad027d0c0a431b0f869091eb5ff05d54cb2fa2f0afdc77f7935", "ffffffffffffffffffffffffffffffff", "c262e4c4002f78321ffcba1f930719e");
		CheckMod("b93e081b5273fb7148b988aaafe17663c674d0204c35063af5dbd54cab16908b", "ffffffffffffffffffffffffffffffff", "7fb2d83b9ea901ac3e955df75af806ef");
		CheckMod("ffffffff950d76cebb1bda5d7feacb051ad9c6d9", "ffffffffffffffffffffffffffffffff", "950d76cebb1bda5d7feacb061ad9c6d8");
		CheckMod("100000000fffffffffffffffffffffffefffffffe", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe");
		CheckMod("4000000000000001000000010000000200000002000000030000000200000001", "80000000000000010000000100000001", "0");
		CheckMod("4000000000000001000000010000000200000002000000030000000200000000", "80000000000000010000000100000001", "80000000000000010000000100000000");
		CheckMod("4000000000000001000000010000000200000002000000030000000200000000", "80000000000000010000000100000001", "80000000000000010000000100000000");
		CheckMod("4000000000000001000000010000000280000002000000040000000300000001", "80000000000000010000000100000001", "80000000000000010000000100000000");
		CheckMod("800000000000000180000001000000020000000100000000", "80000000000000010000000100000001", "80000000000000010000000100000000");
		CheckMod("10000000000000000000000000000000000000000000000000000000000000000", "80000000000000010000000100000001", "800000003fffffffffffffffc");
		CheckMod("100000000000000000000000000000000", "80000000000000010000000100000001", "7ffffffffffffffefffffffeffffffff");
		CheckMod("b38cd305329e5b83b7baf0a6402448989f9f656382ae1988da1757a51f6ebaa5", "80000000000000010000000100000001", "3206731f9492f63f5138eb6037d2e395");
		CheckMod("2f9db3637e846c8f66dfd0439a6d6008e0fd2ec601f5b7aa09f11652b37b99d", "80000000000000010000000100000001", "375701be87951cb537e56031a3729599");
		CheckMod("7fffffffd8fc0a19cf7d77e7a0bd016bbda334ad", "80000000000000010000000100000001", "58fc0a18cf7d77e7a0bd016bbda334ae");
		CheckMod("8000000080000001000000020000000200000000", "80000000000000010000000100000001", "80000000000000010000000100000000");
	END TestModPython;

	PROCEDURE CheckExp (IN hm, ha, he, hr: ARRAY OF CHAR);
		VAR a, e, m, want, got: BN.BigNumber; sm, sa, se, sr: ARRAY 700 OF SHORTCHAR; n: INTEGER;
	BEGIN
		n := ToShort(hm, sm); BN.AssignHex(m, sm, n);
		n := ToShort(ha, sa); BN.AssignHex(a, sa, n);
		n := ToShort(he, se); BN.AssignHex(e, se, n);
		n := ToShort(hr, sr); BN.AssignHex(want, sr, n);
		INC(expCase);
		got := BN.ModExp(a, e, m);
		IF ~got.EQ(want) THEN INC(expFail); IF expFirst = 0 THEN expFirst := expCase END; IF expCase <= 24 THEN INC(expRand) END END;
		got := MX.ModExp(a, e, m);
		UnitAssert.True(got.EQ(want), "CryptoModExp agrees with Python")
	END CheckExp;

	PROCEDURE TestModExpPython*;
	BEGIN
		expCase := 0; expFail := 0; expFirst := 0; expRand := 0;
		CheckExp("1e715dfe5", "26950dd1af0", "150a314eb", "1a91ca3df");
		CheckExp("1ec3a74cd", "31c37d84e3a", "ff941dcd", "1dc67a7ea");
		CheckExp("1e335eeaf", "38e224961dc", "3d45e04f", "81fd2f78");
		CheckExp("12d2143eba00eb1b", "6634d585b426e6ddf", "1aa11fe66f4edf09", "40c36326b19c7fd");
		CheckExp("1d7dff73f0f1d8db", "2dca393bf18b142f96", "66bb0ce2041c033", "13ca6f6aed2776ad");
		CheckExp("14188429671c82fb", "1cc81f272af6a3e68", "66e0d4618972e45", "a0a03db3d0c77df");
		CheckExp("db8adc51aeb0a94c91e4f835", "b8f7e7a342d22b5aa4e94fbd20", "81744e12b467fb8a1d8b8695", "531a79229720b1f664de048e");
		CheckExp("d7ef69aac21668aaa2792e75", "1aaaf88e590ffa3601380b68be5", "120fb44ecd872ab43062c81f", "8f1162e6a86f2835dab181ca");
		CheckExp("8638d57b1b2e2cd77b692cdb", "13a8d3a57efc3123f99099565a2", "9199165ce7b4b57e83cb86df", "63c2857229f147aced7da6e");
		CheckExp("9d6d2a932f3dc5543087bbf925849de27b34f6d9", "90fd8464202874799ad71848a12c2869b63433b58e", "fdba219946c61bc186211cbac45a7a5ed48d09d", "18f6406159e4d94ec583fcac08b210f3ccba93c6");
		CheckExp("93ddf702764a44b4ae53c374f3952c0b226b5501", "da778aae876410ff8753aaf3b718c23ef0c3c4b8a0", "99d6891135c823a26e19ce135ac51cc883e9db77", "3f4978e0d20c721a7900bd9f72a6cf20d5b4800e");
		CheckExp("8a76f50ab376b549a24e3cd3036417125f870447", "b8743621bb686fcb682e67a8533344f557d8219c9d", "31f3c57cebff2ec167c1e0bc5ec50631bd450233", "1583608e3210876fd0b585273d4183aeade16795");
		CheckExp("e4a7c5b952ddc9ac03f26964cad764c483372f2a1844ebd12a4276e79ad8e8b1", "1e1a11f7657e8a33edbdc58eafbe0291bc8b4655ab0d7872ca2cd3c9d6e15b7193e", "574a1b8efb90eed495a951a08119101e30e1f52d997fb91691d6cedc678df63f", "cd4b20013f2e24f6b6f4b9a03751594016d8243da28d5948d94e4ce1f6f815ed");
		CheckExp("be33c26cbe9349241dc42276e94ae4a7478e5850421d9b0ac32c4da8ce08c67d", "1c254750733e583fa5d221a61a167d7cdf6ef0d3b89d08c5c0a28f82e74c72a386f", "67def0052e7a07f2c3e60e906e803472c46bcb235eafacd4b1de553289f3a393", "64c70bdce8e8df6f1d24464235ab250c6dfe81b5f22381d2ffd53fd8fda34d86");
		CheckExp("f805ec944d3b8462577adfd3cc1e0437120fac4a2f5031f8b8fe90a634f2bae5", "199fbfcb0ae717a666a382a266fd9697445b0b09cfe3571fe602b653e419d22b97", "374ee8d7567b159a4c8281a2aa851bb4f61fe913f1d643e645e1b9523b6b6093", "3373e5b0747f3446eca36841231ee5e07abd696eb247ac6f0ae85efa5ada947b");
		CheckExp("e537437fc3015f9f1e9eca4fb3852a64369580ffa46b7f177f6262b4fff8987d83c3417f63bc6fea13ab64108877e8e72e95050791cfb3fa67f8388ba8e61cb5", "c0a5e3f4d03208c155c2e4e6be0ceabec78138093c66cc59ee7192d0d741b2bb993cae11a6bd21a9561ba9a6b59d8a9ea91d617a4c05d790b6932d823ffae6f67d", "febf3621d8acacfd91670a0b854af08cf7963e486a6a7ad6820074248a5d63c38cd094b85741cca6e7d83cb64693bb1f403a290b4230d4e81933f5a302c27e4b", "6419cfcd9b721ef2f7ad456cd0c8482d9c3b26e267ed773b94f4a5f7bb9f063c652a5f2302b0e47bae1068aaa618def5016dec4bacec17b130d93d88da1b04a");
		CheckExp("a8f1469af0484de3ee1e8faf62ec9eae0b8c90f1f4916c21c25e175dab1e2d9198f8285a8ca6802413819483a5081794cf3d3dcd71c08716a354cb3a1981fcb5", "cc86d9a0d348d0ca3e6bb33fb57e99b910f1fd70376df8d8160efcd38b98b84db39c75bdf38abd7a2f7eda7522db0d58692b4b9f2cf85680d178c55d1f62ca815b", "6e062024bc94f65bf6c7424b77336dfa9e1374e4895526bedf218f08f866186450eb763a7b563e57bb5c9e74926f07787c8d1985d9658534ff916f1990b84c5", "9822100a86b90baaa8e16c24835ed3e20ed8cd9fd5a7e213475a649a8b35810d6aae09d8096424459b4691e86c83bbfeb3e6bcfb062c21a61e2cbd47dba9bdce");
		CheckExp("e5d45380bf94b9a150ad479ee5c551f80d83bd8563d420baaf3031e2c130620a68a77ed028161d1ba20bcd9c0af33cc295f782c53eb9d0abc5c1c59f03965227", "7cc16864fdf9218af2403c7afd7a448c01b8188fd96df4be4f3944babfe7d22e79cc2ef6d412d12d3051b9b419f1c7f4ccb91adc4dfd1ffe8794ed581c0cd72b2b", "1d76c09bb4d7072c9a870e443ec460c4d112fdfdf5bf77aafa93ffce24f5133977e5cf1ee8d33780b905579fcf67329feff0fd26193585f885fae26b0ba18f33", "66d23a16fe50fe047523b8e4a805691073bdd405077e54e5bb6d5affb32572fa48afe068a41c26be8631ed929c3a59fa562640f3259b5b81569390523743469e");
		CheckExp("f3dfe3132310b11eff64fb1bd0ac7bb887e04c32be6e0ec5c728d4205d3068a36b666ff6ae97f76b950d7616a3bc6081431ae9a999de7a2f749f265f6abec276aafaebfe23c881e9715f8ae15d015d211fd3d299279c003c87318ae15b507fdc0d5385d2dc72f57f3422dc671e32f28974a8039f6acadd579fceb71a0ce6ff6d", "14efacefc74808cd7793fbbe91bf3af6fdb3097bea73d4bae13c0db84e14754feb6a212e20c30a5746d977804a0b2f4432f909ca87eb99e8c2caf5eb4919c1c6a5e4581ccd946565bb65bf379c4d8b843a49ffe747c81e1d213c8c876664f008cc7e487f65580c13adc1d267d547b299f4a3d08814d20fdbaeebbfa15354a45e625", "5aa640157a829d0a7be80c9d5f88f5d0fb42efaca1901fe23c18d8108cf5ff3a292df063ad20b0d0e9b2ebf716210cc5c17b558b128ee3f5473de8558aa9746638f9c6381a3b72a809bd54919f93cf9c06e32b276cd9727e426fd48d455c49ac026d01480f8fba2fa0df72530a1d3045aee4438ee0f77d81322b9969ea6cc217", "cf2a541f1852c5ee5a57da169322ac27164ced3dc8dc4f4cd969990d0ae5f189d4d0458747eb0303aec8e0f1ca7d3e37efd2c5408b3ba5e38f1bc1b11468d0828332272e50e5c0f8c6cd3f23a07d185e46d79e67fac7984be1fb6fe4855981ce3d41a90b1ea3ecccdc3144f6a1458eebd5a52ba00c665cdde4173672d19248eb");
		CheckExp("98be768bfd3af032d61aa2f7a7561c512749959b5e7381ce26934caccf5418e963df45ca421105debf506a796ca2e0f971c02d3e3691f577c4d91f76c4ccddd1d68678559facee45d27158eecf269e1f7282e11f1eaa75e2cd606cdb130861dbde9ea6ead6ab77a622240b7cbeacf87b7e91601b57fcc1f15697e72035ec0529", "6d4f65b7181379eed002610099c687605dd2d0a6784c82c9dc76a8be8aaf7195dcd0b78bc47c1f943c916658f590707ac66e96cb4c1540e4678b2b88341419134252fbbadbe00bad837646b25e18d61a2594a1851e5e87db5aa75fdb6e6d7aa3452f11ee8cebbb3073d37f05b6bf00b8aec24cd92a8c71eebf4a777bc4534ccc9f", "e9d2f6b2afe2946ff09fa24fe703013feb2686c49842bdd191bbfa2b70e41c13b59309c7528bc4f91e0cc26ce801c67e5dcc06db53ba9764b9d989c9a84266115b98e36a38002d3a24964847e1b7cc2e486d210753f47cf1b1a8ba71c39f4143b99969f87ea8ac6b4dc62e13b1f266ea14eae0539a8d53cfa97f45cde92295bd", "8df8be1ee7b482a042e56441541e7f3753e44f5678e54cec2219a2bb2f5610accba890eb21d7d0247f0b771cc059d4d9130bddb7d2bb54e2d300b591d5943f0cafca18ef70b1e111e0fdfeb8e948c64741dada7f159ef419d1609151d32104c9a99dcc09547153ca2a70c824a0999eb4f4e8faff6a510b8e3152ddb6bc5bee25");
		CheckExp("cc0d9ea15e4576c89055811fbd241f8b31e8ed0dcbcf324863386f4595b605746546ab8aad502d035d020032062c8cac5d959e33d41a224a5c97fdc11593d7243f90ee4f842374f6e50cdb10bad35b8eef4645f2f7bfc49b664ba43738a17111514f7eb07551913f4e050c8bfe0babf5cd94a5b187bbec7070204a294779c8a1", "9c8bfc23a794fb57511066014b6c3904b6cde7d967d778dac7a6b5503105b816d3f7670afa4bbebcfb91453934289f87198b4d861b0ec73bf68401115f38a331e505b0df09cfd589bd480d6e49dace715de1828c1274518a51c24a5fb016f92d8e2d35256c2d62c4b090124c47975508c4d61cc2ca27a0170a8a623c5863e7281c", "59b676c264f641a275859e3cc3c3fd285692318585849351e86175dfc3ee2d027d2fae96386f66b4b652f0893ed5d3a16c0b98ada625161fd0f5e23dbeec31bd18f271ef24d52f5fa74e4b48a25636a306a54dcb15aee4ad5055aaeae62992ca1afbdbfdbcaff59d460d8c7114e87ee955a32d7215840cb18ba2f285c9be7d01", "9c9f07aabe6cbce4b78f56298cfa414a5bcf6df62e6c7aa31a15e42df203851e20abe6cf31f281658bb2ed858e3b869e35042ec44632c3d7e1b1f99f7bbd44b10adcebfea758d30e67213c08ef002ec21b4bb4cef209cd6a832e6a6864ad94fb8099c21814f5ad767f3bac40df680a63b68ac85787733369ed91a935db410b1");
		CheckExp("f8b09bd10f2830f8e2d698acf842359946277d8d4ac21c0c877138f06cc934e163aaef9334513f8352252a1f2aeb77bdaf1f1a3260223aaba29b728efdb2db3b29896d3cbdc165763ee7878b256cabc5ea624d076ba30b97ec6e8dac6beeb1761c242d37cd607afd029914ebb5c839135caf7c5c861b6fd3063ba5e4a3e8f4698a955f72f531835b76f3e181e37e5d8a16d95469d575bbf560c311e0ce4ff02100fd823fda7f3dac5962e66aaaaf3d17fc56a5bad383f380c1cdcb4d691d71a50bd66defea3bec349e3fa055b548b46d128d4be6b88f3458ce062c7c898f1a817cf043d77e60a15922ffc9ccac21941d553d49e7f7e0a3c1cea99bc1567af36b", "71dcd1debb7b8c8eac17a8c7a6f4ff3847c58cd8908c1f1705a906283f579239def4a88795ea0c7c146711d224e32de4457c193d3c42adcbd2da77c86b7abfee3c8ce7b4e9d12f5382f126abd58c5919cca07313a14fcd8a97eff6475bc1ebc600e92234f12c29d5e567095dce47f3ac9ae4ff53ee2f5b4f607123d64d395565fd823444ef9843e60278cf417db79d490a999b53103c43c005969e272137a5307a5bfc687f2f3e04e2329781d81bd22f3450035016094fd95ecce7406ee8c78d6d7b27eff6958560a304654177757143b0c0cd76a80ff5cf57e985a65d2def4fe1eb736da1c6a3ad8b27cfd9eea5e209d64db2220e1d645dadbb13c04c4ef639bc", "d27462bc26268350d89f702bea8ddc09d248745a344d2a4200597a512da5060cc537799292666db7269138120d8d8f2888da007284146a534439f2569e975ee4fe3d09a4bdde6946a3103d722190d8d58420ca1dcf5cb233de86e0c8e879989242699143250d9d0a5261bb1fc59d5725282b43706a70153128442ee2dff4c1539b279d756be362c2b69a02523f1e1c8dcbf9512c73346f535f1e97a1e7bd139f78ff5416dfc1ccad02c8d84be466e9d83cd4452aec9c1b02a85568f00ed4fe4afd80bd72c9a548e14648ea58c63009a6840cab34cb71fd43870fe3aaf9dd055b628dd2b9cc5c0b22cd29b5132260fa54f290ae9637a8d7e70cb996d26640bffb", "258a48ae908f0f446a1f7cf7ddba99cd650e7de6b9156f3c365728b76023c10c3f04ea10d1c76c5a4c6d5d4c17ab9a037927211a72d3d9a2c2f4287b3adfc275c21903ebab3c746fecbd4c209cfd5634dbe469ec074e4b3f8b308f9d5c6378be6e56ac31c430a250af31332701fc70fd0821704ed82e255c24d98da02bc6ab177bc547644bae1c911b2a3325b574419b24b2027ee8bba6de5cd2cfc626501702e6f0b64e28ac929e2801b8948476d5441bc584c87fdd7274801f7bc2c87abe18b79e9ac78fb41edace41c8cc473de0b63fece297cfdce6234670b1318f8c1be897863f995abc0dbeb72dec7232fc8bcf2ea2de5dc07f81c81331761930937ee3");
		CheckExp("f7874d9cbf238f9e7635d387ad05129664ecabc0aaebd4561b12907023fb5957afe56a3a1308416a5c15ebe011298ea3b713ca71aaca2235779c24d6ff4cf75b4e4271c58e6f9f1c1376617367cc51404f8d182d50ebd1a64fb87266f6c46637d4fe8ca7f254002928554bd27e82c90f86927da069c42a9e8b1a628a09876038355a3f3070b0561dd38a1c17c80afdf017483127aea69667eab0a8cc316d105c6abe942f30113672ca10fbe804df3d1f4db8581e81872b09db7afedd8b1cd95e962d9c5fbfa3f751f49b41e215363de777fa588bb195ca4d7ae7f8c9e3c0626d18dfef1587279875b76e0b359d67ac8b4519864f5a0ad3aa1519e70820dfcf27", "43182a5d2e9f2914ca240cf0ef1a13cd5b179f400561e7768ed3aebcb17265302054e791bda3ec6c73b94a6f6b78460e4c901434a546183915f1edfa6b4f49769b54536dc81c0db0f1bb3fe4d86065911a332f92ed304bd90741a67f2e1640c391aaac1e2c8e3ab72464673b00c142920a565f2ac1f43f2fad4c5738d4bfee52c68a2e359deffcb2c96040cbc8a0b5a8534a573d4726f21fce9db68d49e6cae02e34ec4392b81f6b08cca8c1c4d831a508fddb1598db271f2402ae3ce5c5960b2e75453e661d02d9419069e6794b20bce53ccb5ac279aa6564b5c2f75cb635ddda608b60eadd1a10820329402f71ffe40ea768614d1f346b0dd469ed0ac8cfad9a", "70f4abbfa695bcef4e89021c579cd2d53052925154bd6db342be2d5304bf22ea87a7028c9bcd793efc4cc944a904cb913ebbaf28ca27e135c9ebdf9bfb61256f5154f7d1b32b61699cf3cbcc6694ce5bba18a1ca03f2ec8a9f7eae7e69820a38ebdbee4e54d751b97b951ffb62cd52d8b0fa66fed234219825e198acc451077c349894caa5b203de239908e982f5f362ed491ba56d50b44fd2c0fd63ebad75505776b591129b5236c56d7e236826bd576f0e7c6c1fc58d83fcc72d612836c42c0848a1e53a01579719b5ebe41710d182b435311497bdc76a7691f9bdd6405f2c095684c166fbc20131734cef2e0c00392de2f7fbb5526b53a161660aad7d71af", "1ba9c559a0d31e767326486f1856c097d66c46eaea4adb8a43d63e94b042b4e71f7d95242749198c524b8edf9853fe72f3494d17bff5a3353cd7052f70f0d5b1c6d96704e2505d5575efeb84d8f7dc9b33206a06a9a40836a86781cf046cb47ab4330ca746b9be1454187b69f728ff4a41e9535f01eacdc151633edf6054be63e2da0ec88a1ac4befdfed1d9bd3f3e50297a52b4ca6e0ce13f53b56cff04b98483a760ed4250fa0a3d24e54231f9bbb4e04d3559b30b062124579bf92ac464a88ab142c911ddf2b4ed4864953342589a0b789e8f7e9a9ed9cb70a8f0c91d9dba059702ab7eb681b92eb85ae53847e71a5badafa79d762dea141a5155fff5a0a1");
		CheckExp("bad2faa0f93c6dd373c915e71fc03d1ee20b315a76895a5f442392df5c7787d2df5cddd0edd6e10b177d678b5445717855655edfb2753bab6ae1036a9394a0e67a56a8f03e9e105b22e2f303154f1b79c6d0326432a98520a8d13f0aa08aa16d06d65ac2f1e4575c913f1c4c327be7bdef97c321d5e4d234b4f252d1b7238b1cff948c0f841af54feefa5d5dfc9d803b32bb39c6b6a2c54e92fbdff2244a038a83712c1f801b3cc29cace1cb5a416f043be1dd1d8c5a5b374c6988d7e72acbc989f14b62c43a2d2d40fe34f4288919f7b6a387c79c8726511a4822a1d33f8fab4b215375c9deb1ad552f70b982658fd43473330d60ab34bc8ea4dd511b35069d", "662896b929042f7579c369545ecdc6f60aa3ec4c509786a1609d7f11c761b342cbe80cc12abcd88934d8eca651abd60783c1901f2c4ec2205b23646ddfa88b21a1ffb4f77af07f7184ee0d6873fcac6edfc86007be2e18ecb86744959e0832858874505d46138684f6cfae2b028c40564098fb212e2f81c6b42a76d3bdd4ac57625cf4179392d66d56c2219f283da919795d171bd3e5a253faaf60e09b49e051f700f8f6d3d31c63b5ef19f3871f662f0b25489de799fc4c5355af2279d1486821e59f4efefdfc4f50bee78a66e8c9ea0b2b25166743ad9f76ea436cff8f72fdd110473e148f8bde608bd074108b1df0ac91bf3cbde7704d123d16e30e22b6fc43", "6ea645f0854b10e9866679c45492c29986a5f395f05e25dee7be54871d582a2a90e331371e0be6656f17c688d33ac1ad68b59065b0b65d5cdae45ff3e7ca6404d696ffad76a81643fe9f144fe3a130447c5caf754814c6e8c0707264682e86f8c20e8d98909522e4b076894ae9be076d9fb188bbe58dfb76695325c2586f1a06784c02401a3ebb01999fb71e7f5f9647f596aab26736a982250e27ccc99a2642abc64d2db8bcad8e09b166c2c8b2b51ea446d25e0db068cd55045bb4ee845931916ab11a3e7f6eab437f1a9321a84055850fb0605613f8692c76d71767de2f0d91cbe42e1e475ace62e9a7408721c0fc249ac6580876b34d77d0696d6979367f", "b9ed8c0efdf4cbb7ea554c824ae5ce71dc2f02586131ee06c3a1a88c60c37e0b8ce1ba8a868a74e3c88952146f11af52e44f0d7cf9828180a4082a6a60120e107894e912f2fc5a369f947fa66af9ef758a1c64d72edc9f8ff7396a6c64fa8e35cd27525d5c601da4de87c2ea616a232d05dca549a053922e938f7e6189df208c5049adec57106a5c349a5f715d2700868c25c68ee476fd91a5c1a16fcd84bcdc9a717defbef2c6c1af7f36ebdcd875efd403526be0901d34a3a64f120f96e6cfd88f990dfe6953d30c0672bb910869f52dde408e07714c09ecfea53828a0e3f68b52362af4da76f218c01b9c60bcaf361eccf132769884a6ea292059cbee0e07");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "1", "10001", "1");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "1", "3", "1");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "1", "10000000000000001", "1");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "2", "10001", "e9e38d8dd5ccb501acabebc8be5623047da45354ad2b109b2d353c56f02f3383");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "2", "3", "8");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "2", "10000000000000001", "74c728b48ba89622f9c5a98a890847cf2ef9a6cf523377edeb74f1a3fdfe5f6d");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "3", "10001", "77abb38b92978614535eac36a7129ec7e51e182a15f6246a7900caed4c75802c");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "3", "3", "1b");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "3", "10000000000000001", "9ee6f81c3235f6ced5def1e509322f7f7d393f2b75cb85c63e2331ad3819aa9d");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60", "10001", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60", "3", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60", "10000000000000001", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff60");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff5f", "10001", "161c72722a334afe5354143741a9dcfb825bacab52d4ef64d2cac3a90fd0cbde");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff5f", "3", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff59");
		CheckExp("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff5f", "10000000000000001", "8b38d74b745769dd063a567576f7b830d1065930adcc8812148b0e5c02019ff4");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "1", "10001", "1");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "1", "3", "1");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "1", "10000000000000001", "1");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "2", "10001", "7dfa5f345e3bdb014f50fb9005f0764b7706b860d43fe66ac175674a3d24558d");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "2", "3", "8");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "2", "10000000000000001", "26f46f17edc06d88084090c4c0ecad2a28e8abd884c4658e382d152c0d68cd1b");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "3", "10001", "3f04683df34a517220db397a217b1c0bcb428a45104be9bf3f8db540f66d7f2");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "3", "3", "1b");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "3", "10000000000000001", "2866881997db9ac7b52d6adb20e2527b47af0f267c3050e412330be9f53b7705");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec", "10001", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec", "3", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec", "10000000000000001", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeb", "10001", "205a0cba1c424feb0af046ffa0f89b488f9479f2bc019953e8a98b5c2dbaa60");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeb", "3", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe5");
		CheckExp("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffed", "7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeb", "10000000000000001", "590b90e8123f9277f7bf6f3b3f1352d5d71754277b3b9a71c7d2ead3f29732d2");
		CheckExp("ffffffffffffffffffffffffffffff61", "1", "10001", "1");
		CheckExp("ffffffffffffffffffffffffffffff61", "1", "3", "1");
		CheckExp("ffffffffffffffffffffffffffffff61", "1", "10000000000000001", "1");
		CheckExp("ffffffffffffffffffffffffffffff61", "2", "10001", "f3633acfb53b3180913d3a4ab39d460c");
		CheckExp("ffffffffffffffffffffffffffffff61", "2", "3", "8");
		CheckExp("ffffffffffffffffffffffffffffff61", "2", "10000000000000001", "591a7026564e48acf272cf7e7e0dfa77");
		CheckExp("ffffffffffffffffffffffffffffff61", "3", "10001", "94ac13083771c10639e733c538e4741a");
		CheckExp("ffffffffffffffffffffffffffffff61", "3", "3", "1b");
		CheckExp("ffffffffffffffffffffffffffffff61", "3", "10000000000000001", "a2cec885a48ace81f407a1bb72d8bc7c");
		CheckExp("ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60", "10001", "ffffffffffffffffffffffffffffff60");
		CheckExp("ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60", "3", "ffffffffffffffffffffffffffffff60");
		CheckExp("ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff60", "10000000000000001", "ffffffffffffffffffffffffffffff60");
		CheckExp("ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff5f", "10001", "c9cc5304ac4ce7f6ec2c5b54c62b955");
		CheckExp("ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff5f", "3", "ffffffffffffffffffffffffffffff59");
		CheckExp("ffffffffffffffffffffffffffffff61", "ffffffffffffffffffffffffffffff5f", "10000000000000001", "a6e58fd9a9b1b7530d8d308181f204ea");
		UnitAssert.EqualInt(0, expFail, "failing count"); UnitAssert.EqualInt(0, expFirst, "first failing case index")
	END TestModExpPython;

	PROCEDURE CheckMul (IN ha, hb, hr: ARRAY OF CHAR);
		VAR a, b, want, got: BN.BigNumber; sa, sb, sr: ARRAY 700 OF SHORTCHAR; n: INTEGER;
	BEGIN
		n := ToShort(ha, sa); BN.AssignHex(a, sa, n);
		n := ToShort(hb, sb); BN.AssignHex(b, sb, n);
		n := ToShort(hr, sr); BN.AssignHex(want, sr, n);
		got := BN.Mul(a, b);
		UnitAssert.True(got.EQ(want), "Mul agrees with Python")
	END CheckMul;

	(* Произведения на разрядах из одних единиц: перенос старшей половины 0xFFFFFFFF раньше терялся. *)
	PROCEDURE TestMulPython*;
	BEGIN
		CheckMul("ffffffff", "ffffffff", "fffffffe00000001");
		CheckMul("ffffffff", "fffffffe", "fffffffd00000002");
		CheckMul("ffffffff", "3", "2fffffffd");
		CheckMul("ffffffffffffffff", "ffffffff", "fffffffeffffffff00000001");
		CheckMul("ecc3f80c", "c7859fae", "b887eb4fd67e0c28");
		CheckMul("ffffffff", "946f", "946effff6b91");
		CheckMul("1ffffffff", "1ffffffff", "3fffffffc00000001");
		CheckMul("1ffffffff", "1fffffffe", "3fffffffa00000002");
		CheckMul("1ffffffff", "3", "5fffffffd");
		CheckMul("1ffffffffffffffff", "1ffffffff", "3fffffffdfffffffe00000001");
		CheckMul("1e47682e6", "156393d8", "287a2a5a4e1a8410");
		CheckMul("ffffffff", "d8f5", "d8f4ffff270b");
		CheckMul("ffffffffffffffff", "ffffffffffffffff", "fffffffffffffffe0000000000000001");
		CheckMul("ffffffffffffffff", "fffffffffffffffe", "fffffffffffffffd0000000000000002");
		CheckMul("ffffffffffffffff", "3", "2fffffffffffffffd");
		CheckMul("ffffffffffffffffffffffff", "ffffffffffffffff", "fffffffffffffffeffffffff0000000000000001");
		CheckMul("87b3d90e611244c0", "215b88925bab1eec", "11aeb44e2318edce878953c5cd25e100");
		CheckMul("7fffffffffffffff", "44732494", "22399249ffffffffbb8cdb6c");
		CheckMul("ffffffffffffffffffffffff", "ffffffffffffffffffffffff", "fffffffffffffffffffffffe000000000000000000000001");
		CheckMul("ffffffffffffffffffffffff", "fffffffffffffffffffffffe", "fffffffffffffffffffffffd000000000000000000000002");
		CheckMul("ffffffffffffffffffffffff", "3", "2fffffffffffffffffffffffd");
		CheckMul("ffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffff", "fffffffffffffffffffffffeffffffff000000000000000000000001");
		CheckMul("9ec2d776389605fe039a7b88", "65720cee6d30f0a747d0a2b", "3ee999ca95ed8d3faa3054a964ab3eb96767b86952e0fd8");
		CheckMul("ffffffffffffffffffffffff", "ff19b5c318e9", "ff19b5c318e8ffffffffffff00e64a3ce717");
		CheckMul("ffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe00000000000000000000000000000001");
		CheckMul("ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffe", "fffffffffffffffffffffffffffffffd00000000000000000000000000000002");
		CheckMul("ffffffffffffffffffffffffffffffff", "3", "2fffffffffffffffffffffffffffffffd");
		CheckMul("ffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffeffffffff00000000000000000000000000000001");
		CheckMul("a0aeb4e5833bfa0305032a7e6bd6eed6", "c55176d55be72f6e6e6944d3bbf5204a", "7bd993124d09308a78492dd08ceee9881010352b0287dc25bf5afd90eec9c9dc");
		CheckMul("7fffffffffffffffffffffffffffffff", "15e7db53096d0cbff", "af3eda984b6865ff7ffffffffffffffea1824acf692f3401");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe0000000000000000000000000000000000000000000000000000000000000001");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffd0000000000000000000000000000000000000000000000000000000000000002");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "3", "2fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffd");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000000000000000000000000000000000000000000000000001");
		CheckMul("c281601790c68e935cdff86dbc36c297f8821a96374ebe5a9ef94bda2c03a513", "507bef95f9810e12a918a1dc4801920e9271a86ff7f3a6835e620fe9dc3260fd", "3d26983944256e2ec9056c925249f22f274cc7d1506c6156aed83e3ec4a5d8d2c94007046efed89422b3d442aff1c53172eaa964997c31ee5884dcfc6f3743c7");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "a472ea5facfc4403728c2f7bca9f211e", "a472ea5facfc4403728c2f7bca9f211dffffffffffffffffffffffffffffffff5b8d15a05303bbfc8d73d0843560dee2");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffd00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000002");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "3", "2fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffd");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001");
		CheckMul("91691c4d09f786366d17abfb193e1ff7151364291d42d810951179a032135b3485232575d0dd15d6ac61e3a652cb26d88899230b2db4cb47cc8ba3e32e99777f", "746911c2c70fa585e50086cd4e068c8e8acac02449da1bd7e66e99915ea1a3d71bea6f2354afa07e9707d5aed216fb7147d4270192a474bbf0a9fed6468b6467", "421f4f0621b7678f0b6e784aff19427b571577ee5c17b66ad90b601775a453524ce8eb2fed9fb083e0ddbf0ccfa52c1d943525c377f6fea54224a19b82246d69189d5726a85f21c686ea6c6e7040347d979834d5cc95b30e23686d10c631657407acdbf8fede442341bde5577b0fad29f235adec4aabf5ad1efcd8c64e61b019");
		CheckMul("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "1730633e12ad18910620e900cf20a16ce19b0696397bae876becce65aeb32c0a6", "b98319f09568c4883107480679050b670cd834b1cbdd743b5f66732d75996052fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe8cf9cc1ed52e76ef9df16ff30df5e931e64f969c68451789413319a514cd3f5a");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffd0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000002");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "3", "2fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffd");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001");
		CheckMul("136cae06097866f3317d04e77d97c6496083044bc9c94c23f971b2c90416811e589ccc6317c2b360bfbf67df71f0a740fcfbd387f1d3e07c89e16f700e8f4045f2e66649bd946b64ce121a6638e2406ff946bd510342a992afecb0c539c3162bcf3f89d9299e2a6405fb1adf64b4aca86a8d9c97a17f75710e50c2a608a5c0be", "e46faa23a816718c57c02ebec30d72c271d75e960303f311e69f6ada2a38e5966bf7e9d7199a543c40c8b1dc3d176ac0d01676818ed860998b2c899db0cbc92a2b702514a645d691876a93a78e6c4c521a7f33c11776a2b8374892794baf4fc4f350eed875801765eefef9e5c1445bf33257521a8c5bb389774902b843aa4480", "11554405b53a2a2b04fd8d466cb80983fb21695e58abb69b1f4ced4ba0a87a2c19b9f4bfab1aad284e612f84030d4468039f8bfa09489a9035b52a1958b8885069704e5a250fe7a7e0c72d1fdfcf1eb794f53e68915bbb5e061653884e829ad83171fd67de0f762cef1ba6bc8f3b678baddcc011f6d2ae7cb0b7d63ed98eb2c89be30b9c3cb9e5ca40c1beb641735e79ba0ee38fc66b3f9fca4c0d52bb8d75badf57435d6eb86914f49551b5d00130320a6f07704c39682151a97de20834f855d7b47f575d9596624f8be53f8bd0b4ad1a2f286c34423cfd0e7cdf2f6b7a858a53bcbfcc0550b4a62c2a89c67f91d55861fe827ebbb11bd91d6c9164123ed700");
		CheckMul("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "8ab461f2b04455af8fe0a060567f4887141d8477a91e6cfdf396af902a52cfb33f9402e06e3251f7d5d97679ba8ed7288f31e726f705d6d6551edef123a36a8e", "8ab461f2b04455af8fe0a060567f4887141d8477a91e6cfdf396af902a52cfb33f9402e06e3251f7d5d97679ba8ed7288f31e726f705d6d6551edef123a36a8dffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff754b9e0d4fbbaa50701f5f9fa980b778ebe27b8856e193020c69506fd5ad304cc06bfd1f91cdae082a268986457128d770ce18d908fa2929aae1210edc5c9572");
	END TestMulPython;

	PROCEDURE TestModExpPythonMore*;
	BEGIN
		expCase := 0; expFail := 0; expFirst := 0; expRand := 0;
		CheckExp("18f93bf92e30d8db9", "7318a797ccae55c8", "205", "12ce2dce8f37e33eb");
		CheckExp("7a721908c91d24d0060db799608ea96f", "bf", "3dcf534ae5e5979cb28223a341e8365", "5c51af55568f93c1ed2726e712842d60");
		CheckExp("f306e5b2a794fcd3", "af466ae1d6c2c409b", "46fab51eb3196c07", "d8a052ca0c00cac2");
		CheckExp("ad8e4d8d3fb86f1f198a04a4e1fdf3993fb062ef1a98eb288d", "1cfd161db1f5fe6e2904e614b57143f2f7734c3c434f884d9973", "3", "5ab60b4be0cc7fb28a689b2ff6b4c61ca5e628d515ae5cf070");
		CheckExp("e99ae619be74f3065cac61c2280491f694c6e614416099ae9d", "234d5b20dfce03af1e5970fa926848ed7351d48214ae65e67f", "5227", "7e140eb37a2f0e5462742c19fd00143cef78b9f076b2680621");
		CheckExp("d105bef7e30acc5f6b683f960af46a9b", "20e225ff3f8dc2b67cc183e00f7a4e666d", "161cf", "260add1ed56d1beb343e4faa1dc71cc2");
		CheckExp("b7624f1915", "6dfcf040cf", "11", "49471dd866");
		CheckExp("7eb0e49d767500e69ed69f731c42769b", "47", "212fdc22097ba24edbb8869b01f17629", "3d590a0e3e4d98c3d187a76933453039");
		CheckExp("c33f62e1e3", "3c18a2599765", "1", "9b5238c43b");
		CheckExp("b34690c649", "1290b4e92d", "1", "1290b4e92d");
		CheckExp("9fecd4691409f09bfc6f23ec4b065dd85c754189adeff0d29c600b62654e3d43", "17bee4694ee96ce33d1ec9cf7ff9e7b4880a7ffc282b7050b99ae20063a79dcf2c", "1", "1bce1b5eff32c15a64a7a6cd6f5c66a511841b859d2917664a04fc89e00b73a");
		CheckExp("91d4b87c556b5853aaee58b6cca78083bb14b66588abb5d256ceea56f59239f7218aed6ed41", "d2", "3", "8d4fc8");
		CheckExp("b4c36d9ecffdb60abe328f7efc317ad5d7259bc21332253b95b0781f69953ad0a1d1a3794ed", "37df053250fdbea05b19643b5978889638738f48cf39ea0b295c1ed449c51168ae0fdf7aa80", "11035", "914a9745a878401448a581b7577eb4f07e627a8f72cc7ba54c23d7720c880a666cd3cca5bb4");
		CheckExp("18f97a6a0beab6193", "e274dc5ca04fd42213", "b", "11bc11ac70196c744");
		CheckExp("d4be13574f740544c6242e7bfb632fb7", "7d", "c21e92d535d9a051b962487059ab2233", "66c0d94677221ad3072a82a3c36436b0");
		CheckExp("d0d08ae10a69a53b0efccea26c35ef0168248da050dc5c8c35e6de02296a4837", "1f5dd5beee6a13deddee58dbcd96dea27a290896bad2ac315578f7848b6d680822", "11f5", "5736f4df9f753d09c162918fbe068bef02f6df19396061cd3b59cfc94610de9a");
		CheckExp("ac51d68bd1880a9b72099285", "49adc2a05e0a18ccd25d0fbe", "895085d9042d6849f7af5605", "10af96120fb5bcf1fa47a410");
		CheckExp("a9330b54a90fb35d38470ae72f1eb38bd4d2e83eb529bb877bfd055265d6d7a58bca19ccd41", "74412cbc8a61e81877a3184c3b6434335600cee78ad71742bd74d6c9ed100bd6c6fb2b435d", "1", "74412cbc8a61e81877a3184c3b6434335600cee78ad71742bd74d6c9ed100bd6c6fb2b435d");
		CheckExp("bd965fdef169a694f987e01659aa134d", "22dfb79eb9ab1f495cfafe6289b5743b49", "5", "3d0b7908b00821dbc5f4d84e1237b859");
		CheckExp("9f0c03d10ff8ae12b7d76d4aea383b4edfccfc4b254968c2f5bc04ec3a21045908afbe4701b", "6c", "c00048a21539ee289e41e0bae144f3dc00fcc739b0ca43660b4faa0570b25446623afbdcfb9", "73c8a83f634ff1ed27aca11cd7a44af25fb5f1e971e634cd93bb4ba089870c147a5afb1521e");
		CheckExp("c86b983258e1629dda185d2c3283a846a5427e978815d67b3564e6f59b3f6d7d", "7803412a8bc3a307e988a5667e47dd3d6e289b3048c9bbaeb42798a444c0f3d2", "ad25", "af01f3e6d0f61a8b0a724152dbb69a3b9b686ec3baf07e1cc225e116359e8a0e");
		CheckExp("1385f09a1", "c991d9c1b8", "3", "13029f0e5");
		CheckExp("ed368347aac42cdb", "b2", "1f075", "e8a3f08e629ca6df");
		CheckExp("d3c7d8dff48d3d0c1c5da707", "7b14cf97a8d44ba293144ee27a", "3", "1a1680e78d2ad9cccfe87cf8");
		CheckExp("c543ab195c82fea45b0909103da1c617fbefb9dd43f50a3821", "701101c2041fa58bdff2a29a3414fe11bc0f6bfbcd0692a6a792", "1d", "ab9b9f44da32ab40aee3b75903c6c79297510eded28c7a281d");
		CheckExp("d1a82fbbe5", "2d", "f", "4ad8832a2");
		CheckExp("1bc873b7d", "42", "3", "46308");
		CheckExp("c22208e491bda47f0baae9b5c258cd17", "2a2e8a40a0bb979eacc484d856bd8a523", "5", "4389adf6e5c96c6e1c7ad35589c995d4");
		CheckExp("15a97c5a1", "83f0c49d84", "10224f627", "53866927");
		CheckExp("9cb7d58034abaac259493fba46537fcb1674dcdcdd14f13d47", "d5", "7", "46aac8cd6d055d");
		CheckExp("cbadc60ed75aa8e1cddf89f5", "24", "5", "39aa400");
		CheckExp("cf3325a3b7c81c1fcdbc08f81396d8e5942d6a9dfaf9d1d7e9b1c6752bcf9c2699aab4e60dd", "85", "1b", "5a0c57c223b92cf123c2aaf6214611042743e479daa6891d");
		CheckExp("a8442601f3", "695a19559cec", "3", "766b95bacf");
		CheckExp("fbcd322060dcacbd80346dcaad7c99593483cfa4106ef9485b9642d76e25bd61", "50c20c205ea20a5b25ce4dfa3f6b3ce2b60d42431960bf92cff4aa7ac4ad8319", "55d771143f4a37e4cb0fec338cd9a2958f05aefe28d665cf37937a0975a19e07", "75b9aa7ae05e10486ffcd37c1b96b13437a672b4f4af9ed1c03a65e7dad74788");
		CheckExp("19052b331", "c6", "17", "740957d7");
		CheckExp("8fcc604711ff188f", "4054e5da30d9128", "1", "4054e5da30d9128");
		CheckExp("129bc7f7d", "5963b89d", "f", "29768b55");
		CheckExp("76c936cacd40aa3217ab95264cfa8b13", "19d71ed81abb0f31cae5b266ca29548b", "224bcf4bb8fa950a43544d96055d591", "649d56d4ed58701c631cf727b264b1d9");
		CheckExp("e14bff5f90bef1eb", "3115e0681f1c393f1", "3", "b7935b84cf4a5bd9");
		CheckExp("6cf588aa1b1c54c12588eaf0b168bc3f", "36a053bb90a77c56b8c58c5a24ab16df9c", "1e4d7", "25130857f9a7b8e9817a1fffba714564");
		CheckExp("b31f7302ecce41b1f2c64478a233d951", "68", "4157", "6c2619b46c73aa25c9e72715bb46312d");
		CheckExp("9f0e290acfc555d2a2ccfd7698ea2099f3ed65888b12d71d85ce23ea4648f021", "4c2d87e666bd4afc5bacd4dfd96681c80b830dfc06f211537aa1dabce59f0b9280", "ce0b", "4875e6265c95c00ef323a3c1059c821744cada0e1a81ff4f631c6a70615e6393");
		CheckExp("41656538d0f4197627572934ba19f463", "532b8c98c7285ac4cda6820c96c34ee", "76875384b74e6b6459d42c107accb6f3", "57af8aa3c3378be3cd7457ffc9ffde0");
		CheckExp("1c7d0097d", "d8c1c28d8d", "1", "1506e1178");
		CheckExp("84e1a5cd1dc47159", "733a3bd5839c6073f8", "d999", "13e32b6cbb9908e5");
		CheckExp("117fea74c9a38c2f1", "42b161c4c8860dd45a", "1e3fb", "ec3eb912ff3cb5ed");
		CheckExp("136c11031f91fa3a7", "fb", "f", "c025436aa0ec8fd");
		CheckExp("7441c6e0bb5c7a04c57f2230bef7cb8f", "25a2e50a38a87f478b16e3ca5ec273ee", "5fa09ad20d2cfdecbea94e31d9969e03", "d3962b349b8bc6b9638aafa876a5311");
		CheckExp("caa387c69758851f509b75c9e5f3904f", "e209e43e90fcae78010a48b361ddaf213", "3", "4d54b843f991d5f80461714c4673efca");
		CheckExp("daea427f202f7ad7dd9e6b1f48b88453", "19", "aa53", "11bb829296e7a05abfbd562a9687eda1");
		CheckExp("bf6478c0de27461e923859a7", "7fe3c3cbbbb860daead7cacc", "1b", "6c675a1c264f3314e339e8c8");
		CheckExp("897812d4249fdad6911483f84f59966df54bf0d23d799474457e6b5122065916b89c3295a6f", "32b6f8a81cac6750497e8d3166b0509bc618fd7d3dc30a3f8c96abaf866a429b37c8fc8df8aa6", "1", "3ce1be3739b4f5803904bc398d6b5f66071b100b3065bcdb124047bbebede4dfffa1fb055e4");
		CheckExp("a3d92c5724c831b740e9dbf4135c842046ba0d9ff5036c5faf", "5ba8443d43240a3e23e2b43a158b0e18cc3ac7f38dc77f1828", "17", "5617844b845ee8511fe7889905f6926a51efcf76dc2bc922d0");
		CheckExp("147d0f4dd", "1c31ae9c49", "1fad7", "c3635844");
		CheckExp("c144f5922fce70f28f00cfda63c23649cfe362cbf596557545", "37fdd286ef9cc846d3d92c8ea02c1534d27b10dd5285bb4513", "63efe0c50c349e1063b5b6fe571da509cc335f9eddca3dbd35", "8f0a0737817a0ea20a1b0ced4a846a6b36ffc2a77d2670faea");
		CheckExp("1de693369", "f6", "5c2f", "1acee75e0");
		CheckExp("b99fbc72d0e013a2d4ebee27", "3d", "3", "376a5");
		CheckExp("ea2994b63385e13683a3af07", "f6", "d", "a9a9da11fcddc6d80739e176");
		CheckExp("1e9705ebd32b3de23", "ce", "3", "8563b8");
		CheckExp("100c5a769", "9f32307", "3", "331b204");
		UnitAssert.EqualInt(0, expFail, "BigNumbers.ModExp / CryptoModExp disagree with Python in this many cases")
	END TestModExpPythonMore;

	(* Ни одна операция не меняет свои аргументы (иначе числа, взятые из одного источника, «срастаются»). *)
	PROCEDURE CheckImmutable (IN hm, ha, he: ARRAY OF CHAR);
		VAR a, e, m, a1, e1, m1, r: BN.BigNumber; sm, sa, se: ARRAY 700 OF SHORTCHAR; n: INTEGER;
	BEGIN
		n := ToShort(hm, sm); BN.AssignHex(m, sm, n); BN.AssignHex(m1, sm, n);
		n := ToShort(ha, sa); BN.AssignHex(a, sa, n); BN.AssignHex(a1, sa, n);
		n := ToShort(he, se); BN.AssignHex(e, se, n); BN.AssignHex(e1, se, n);
		r := BN.ModExp(a, e, m);
		UnitAssert.True(a.EQ(a1) & e.EQ(e1) & m.EQ(m1), "BigNumbers.ModExp leaves its arguments unchanged");
		r := MX.ModExp(a, e, m);
		UnitAssert.True(a.EQ(a1) & e.EQ(e1) & m.EQ(m1), "CryptoModExp leaves its arguments unchanged");
		r := BN.Mod(a, m);
		UnitAssert.True(a.EQ(a1) & m.EQ(m1), "Mod leaves its arguments unchanged");
		r := BN.Mul(a, e);
		UnitAssert.True(a.EQ(a1) & e.EQ(e1), "Mul leaves its arguments unchanged")
	END CheckImmutable;

	PROCEDURE TestArgumentsUnchanged*;
	BEGIN
		CheckImmutable("c164d8399f767c45", "195bc8fbbcbde5c099", "a6eb8c9f");
		CheckImmutable("c164d8399f767c45", "bd69fe29d76d4330", "a6eb8c9f");
		CheckImmutable("bfc1ea36f17fd374c6a5387777330bdbd7210dff076ce2ef87b0b125ec1d7da1", "7de5271007814e8a25f2dd97f1cfb10f62827688de6a16a3b0d464138a6233255", "ea959c212e9c82b1478c281d687c966d");
		CheckImmutable("bfc1ea36f17fd374c6a5387777330bdbd7210dff076ce2ef87b0b125ec1d7da1", "377b9aa2bb2edb20035b73993fd4235992edcf451a1afe878b33e968617959ce", "ea959c212e9c82b1478c281d687c966d");
		CheckImmutable("ad864c44e049548e8a0a8c9632ea6928f6236bf2504b74ba4a0fe75d2a9eba0cdf561d802a759159fb7ff337f5cae3bf3729c619c60a3cab359eeefb015c33b2df1461aaf8eb18b90074513021da8978206f5c6671e0c07e9e115e4b9e30691c238642ea126a1e48cc11d357c30d8b7628dbd25e63b229f1c4069545de11cc9d", "b4f59672710e6d8e6568068b9b52a43abad8d194a9892139600ddb74d960d5a8f9a656aafd14125844d25deb354f46a6910acff0043892dfc254cb864ef901b932a7c18806a3753915c76f18a0585a01c4c7d6df0621aef57e4cc4132f7108e96f770c2263266aa3bb0cde917f7f35634f0e3cd972e81d66d346c6e2ba02fdaa1", "2547f19c6bf84914a6a5bc9974a677c6400db00dd3881a5058056ed0980dc6ffbd953dc23cc217790825c7cc67e84707ec717f158895787f99c4258bfc985001");
		CheckImmutable("ad864c44e049548e8a0a8c9632ea6928f6236bf2504b74ba4a0fe75d2a9eba0cdf561d802a759159fb7ff337f5cae3bf3729c619c60a3cab359eeefb015c33b2df1461aaf8eb18b90074513021da8978206f5c6671e0c07e9e115e4b9e30691c238642ea126a1e48cc11d357c30d8b7628dbd25e63b229f1c4069545de11cc9d", "14b9adb50c6dea3db85a5cd22959fea37bd9e8a1ff297d0e4f2e84fcb06dbee0b89c4e56261c374ba07657d61404ab1ecc7c6d812d6f2efc4e613a365119cdccaf9b74f84ffcbf4217921e6c8b8e8f4eb3de08f9ec9837044692ba035707967025f02628eb07c30d5cd5061c9c5f319e834c1b69573ac59a355f2af41757905e", "2547f19c6bf84914a6a5bc9974a677c6400db00dd3881a5058056ed0980dc6ffbd953dc23cc217790825c7cc67e84707ec717f158895787f99c4258bfc985001");
	END TestArgumentsUnchanged;

	(* NewRand: числа одной серии не совпадают ни целиком, ни хвостами, биты распределены (источник — /dev/urandom). *)
	PROCEDURE TestNewRandDistinct*;
		VAR x: ARRAY 12 OF BN.BigNumber; i, j, k, ones, bits: INTEGER; same, tailSame: BOOLEAN; bin: ARRAY 300 OF SHORTCHAR; t: BN.BigNumber;
			tails: ARRAY 12 OF INTEGER;
	BEGIN
		bits := 1024;
		FOR i := 0 TO 11 DO x[i] := BN.NewRand(bits, 0, 0) END;
		same := FALSE; tailSame := FALSE;
		FOR i := 0 TO 11 DO
			FOR j := i + 1 TO 11 DO
				IF x[i].EQ(x[j]) THEN same := TRUE END;
				(* младшие 16 разрядов (512 бит) двух чисел не должны совпадать *)
				k := 0;
				WHILE (k < 16) & (x[i].d[k] = x[j].d[k]) DO INC(k) END;
				IF k >= 4 THEN tailSame := TRUE END
			END
		END;
		UnitAssert.True(~same, "NewRand gives distinct numbers");
		UnitAssert.True(~tailSame, "NewRand numbers do not share low digits");
		ones := 0;
		FOR i := 0 TO 11 DO
			FOR k := 0 TO 31 DO
				FOR j := 0 TO 31 DO IF j IN BITS(x[i].d[k]) THEN INC(ones) END END
			END
		END;
		(* 12 * 1024 бит: около половины единиц (6144 +- 5 сигм = 6144 +- 277) *)
		UnitAssert.True((ones > 5800) & (ones < 6500), "NewRand bits are balanced");
		(* NewRand(bits, 1, 1): старший бит и младший бит выставлены *)
		t := BN.NewRand(256, 1, 1);
		UnitAssert.True((31 IN BITS(t.d[7])) & ODD(t.d[0]), "NewRand top and bottom bits")
	END TestNewRandDistinct;

	(* Источник энтропии отвечает на каждый из многих вызовов (дескриптор постоянный, не fopen на вызов) и не повторяется. *)
	PROCEDURE TestOsRandomManyCalls*;
		VAR a, b: ARRAY 32 OF SHORTCHAR; i, k: INTEGER; allOk, differ: BOOLEAN;
	BEGIN
		allOk := TRUE; differ := TRUE;
		FOR i := 1 TO 3000 DO
			allOk := OsRandom.Fill(a, 0, 32) & allOk;
			allOk := OsRandom.Fill(b, 0, 32) & allOk;
			k := 0; WHILE (k < 32) & (a[k] = b[k]) DO INC(k) END;
			IF k = 32 THEN differ := FALSE END
		END;
		UnitAssert.True(allOk, "OsRandom.Fill succeeds on every call");
		UnitAssert.True(differ, "two OsRandom.Fill blocks differ")
	END TestOsRandomManyCalls;

END Crypto_devBigNumbers.
