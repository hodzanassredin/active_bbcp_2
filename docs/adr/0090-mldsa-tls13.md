# 0090. ML-DSA в TLS 1.3: схемы подписи, закрытый ключ PKCS#8, сервер и клиент

Статус: принято (решение владельца от 03.12.2026, хвост ADR 0087; ветка `web`).

## Задача

Сертификаты ML-DSA проверялись (ADR 0087), но TLS 1.3 не умел подписывать и проверять CertificateVerify схемой ML-DSA, а
закрытый ключ ML-DSA нельзя было загрузить. Без этого сервер с сертификатом ML-DSA и клиент с таким сертификатом невозможны.

## Решение

1. **Схемы подписи** `mldsa44`, `mldsa65`, `mldsa87` (0x0904, 0x0905, 0x0906; draft-ietf-tls-mldsa): чистый ML-DSA с пустым
   контекстом над содержимым CertificateVerify TLS 1.3 (64 пробела, строка контекста, нулевой байт, хеш стенограммы). Клиент
   называет их в `signature_algorithms` (по умолчанию все три, в режиме CNSA — `mldsa87` третьей после ECDSA P-384 и RSA-PSS
   SHA-384), сервер называет их в CertificateRequest. В TLS 1.2 схемы не используются.
2. **Сервер**: `ServerScheme13` при ключе ML-DSA берёт схему набора сертификата, если клиент её назвал; набор ключа обязан
   совпасть с набором сертификата; в режиме CNSA — только `mldsa87`. Клиент с ключом ML-DSA подписывает так же
   (`ClientSignScheme13`). Подпись — `CryptoMLDSA.SignRandom` (hedged). Проверка — `CryptoMLDSA.Verify` по ключу сертификата:
   набор сертификата и схемы совпадают, длина подписи точная. Предел длины подписи `MaxSignatureLength` поднят с 512 до 5000
   (ML-DSA-87 — 4627).
3. **Закрытый ключ** (`CryptoX509.ReadPemMlDsaPrivateKey` / `ReadDerMlDsaPrivateKey`; `Context.LoadMlDsaPrivateKeyPem/File`,
   `LoadClientMlDsaPrivateKeyPem/File`): PKCS#8 с OID ML-DSA, `privateKey` по draft-ietf-lamps-dilithium-certificates — seed
   (`[0]`, 32 байта), расширенный ключ (OCTET STRING, FIPS 204 skEncode) или обе части (SEQUENCE). Из seed ключ выводится
   KeyGen; при обеих частях расширенный ключ обязан совпасть с выведенным (иначе отказ). Все три формы openssl 3.5.4
   (`ml-dsa.output_formats` seed-only, priv-only, seed-priv) дают один и тот же ключ.
4. **CNSA**: `CryptoCnsa.SchemeOk` признаёт 0x0906; сервер и клиент в режиме CNSA отвергают `mldsa44` и `mldsa65`.
5. **Проверка**: `Crypto_devTlsMlDsa` (сервер и клиент в памяти: три набора, три формы ключа, CNSA в обе стороны, ключ не того
   набора, порча ключа, обрубок PEM; данные `Crypto_devTlsMlDsaData` — `make-tlsmldsa-data.py`); совместимость с openssl 3.5.4 в обе
   стороны — `tools/test-crypto-mldsa-tls.sh` (s_client к нашему серверу с mldsa44/65/87 и ключами во всех формах; наш клиент к
   s_server с ключами 44/65/87; режим CNSA: 87 принимается, 65 отвергается с обеих сторон; клиентский сертификат ML-DSA-65 при
   `s_server -Verify`). Без openssl с ML-DSA скрипт пишет SKIP.

## Не сделано

- Ключ ML-DSA в PKCS#8 с шифрованием паролем (`ENCRYPTED PRIVATE KEY`) и ключ без сертификата-пары не разбирались.
- Схемы ML-DSA в TLS 1.2 и в PKCS#1-подписях сертификатов TLS не предусмотрены стандартом.
- Проверка клиентского сертификата ML-DSA нашим сервером (`requireClientCert`) проверена только кодом общего пути
  `ReceiveCertificateVerify13` (схема в списке допустимых), отдельного теста с клиентом openssl нет.
