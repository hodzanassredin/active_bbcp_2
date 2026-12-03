MODULE Crypto_devBigNumbers;
(** Тесты арифметики больших чисел.

	Сложение, вычитание, умножение и возведение в степень по модулю
	сверяются с эталонными значениями CryptoAosBigNumbers. *)

	IMPORT BN := CryptoAosBigNumbers, MX := CryptoModExp, Streams := CryptoAosStreams, AO := CryptoAosCompat, UnitAssert;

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

END Crypto_devBigNumbers.
