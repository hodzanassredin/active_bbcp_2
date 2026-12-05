#!/bin/sh
# Сертификаты узлов для TLS сети ActorV (ActorVTls, ADR 0100).
#
#   tools/vtls-certs.sh [--cnsa | --slhdsa] КАТАЛОГ УЗЕЛ...
#
# Создаёт в КАТАЛОГЕ:
#   ca.pem, ca.key              — корень кластера (CA:TRUE);
#   <узел>.pem, <узел>.key      — сертификат и ключ узла, имя узла — в SAN (DNS),
#                                 EKU serverAuth и clientAuth;
#   foreign-ca.pem, foreign-ca.key — чужой корень (порча «чужой корень»);
#   foreign-<узел>.pem/.key     — тот же узел, подписанный чужим корнем;
#   stolen-<узел>.key           — чужой ключ к сертификату узла (порча «чужой ключ»);
#   <узел>-next.pem, <узел>-next.key — второй сертификат узла (новый ключ, то же имя, тот же корень):
#                                 им заменяют <узел>.pem/.key при смене сертификата без перезапуска;
#   <узел>-expired.pem/.key     — сертификат узла с истёкшим сроком (2020-01-01 .. 2021-01-01), тот же корень;
#   <узел>-future.pem/.key      — сертификат узла, срок которого ещё не начался (2099 .. 2100);
#   crl-<узел>.pem              — CRL корня кластера с отозванным <узел>.pem;
#   crl-empty.pem               — CRL корня без отозванных;
#   crl-expired.pem             — CRL корня с истёкшим nextUpdate (отзывает первый узел);
#   crl-foreign.pem             — CRL чужого корня (другой издатель) с первым узлом;
#   crl-forged.pem              — CRL с именем издателя корня кластера, но подписью другого ключа;
#   crl-all.pem                 — CRL корня со всеми узлами (их первыми сертификатами <узел>.pem);
#   ica.pem, ica.key            — промежуточный центр под корнем кластера (CA, pathlen 0, cRLSign) — только ECDSA;
#   i-<узел>.pem, i-<узел>.key  — сертификат узла от ica: в файле лист, затем ica (его кладут как сертификат узла);
#   crl-ica-<узел>.pem          — CRL ica с отозванным i-<узел>.pem; crl-ica-empty.pem — CRL ica без отозванных;
#                                 crl-ica-x.pem — CRL ica с номером первого узла, выданного корнем (ничего не отзывает);
#   ica-short.pem/.key, is-<узел>.pem/.key — центр на 10 лет и узел от него (лист на 100 лет: цепочка стареет раньше листа);
#   rsa-ca/rsa-ica (.pem, .key) — корень и центр с RSA-2048 (подписи RSA), только P-256; rsa-<узел>.pem/.key — лист
#                                 ECDSA от rsa-ica (в файле лист и rsa-ica); crl-rsa-<узел>.pem — CRL rsa-ica (подпись RSA);
#                                 crl-rsa-ica.pem — CRL rsa-корня с центром rsa-ica.
# Серийный номер сертификата для списка отозванных: openssl x509 -in <узел>.pem -noout -serial
# Ключи — ECDSA P-256 (SHA-256); с --cnsa — P-384 (SHA-384), как требует режим CNSA; с --slhdsa — SLH-DSA-SHA2-128s
# (FIPS 205, RFC 9909; подпись чистая, без хеша: рукопожатие ActorVTls с ней подписывает схема slhdsa_sha2_128s, ADR 0109).
# Режимы --cnsa и --slhdsa несовместимы: SLH-DSA в список CNSA 2.0 не входит (ADR 0102).
# --slhdsa требует openssl 3.5 и новее (SLH-DSA); без него скрипт отказывается. Ветка --slhdsa прогнана с openssl 3.5.10
# (05.12.2026, OPENSSL=путь): корень и лист проверены Crypto_devO35.TestVtlsChain; Actor_devVTls.TestProcSlhDsa проверяет
# тот же путь на сертификатах, собранных кодом.
# openssl нужен только для выдачи, не для работы.
set -eu
CURVE=prime256v1; MD=sha256; MDOPT=-sha256; MDCNF=sha256; ALG=ec
if [ "${1:-}" = "--cnsa" ]; then CURVE=secp384r1; MD=sha384; MDOPT=-sha384; MDCNF=sha384; shift
elif [ "${1:-}" = "--slhdsa" ]; then ALG=slh; MD=""; MDOPT=""; MDCNF=default; shift; fi
[ $# -ge 2 ] || { echo "vtls-certs: нужен каталог и хотя бы один узел" >&2; exit 2; }
DIR=$1; shift
OPENSSL=${OPENSSL:-openssl}
mkdir -p "$DIR"; DIR=$(cd "$DIR" && pwd)

if [ "$ALG" = slh ]; then
	"$OPENSSL" list -signature-algorithms 2>/dev/null | grep -qi "SLH-DSA-SHA2-128s" \
		|| { echo "vtls-certs: --slhdsa: нужен openssl 3.5 или новее с SLH-DSA (OPENSSL=путь)" >&2; exit 2; }
fi

key() {
	if [ "$ALG" = slh ]; then "$OPENSSL" genpkey -algorithm SLH-DSA-SHA2-128s -out "$1"
	else "$OPENSSL" ecparam -name "$CURVE" -genkey -noout | "$OPENSSL" pkcs8 -topk8 -nocrypt -out "$1"
	fi
}

root() {	# key pem cn
	key "$1"
	"$OPENSSL" req -x509 -new -key "$1" $MDOPT -days 36500 -subj "/CN=$3" \
		-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" -out "$2"
}

node() {	# san key pem ca cakey
	ext=$DIR/.ext.$$
	key "$2"
	"$OPENSSL" req -new -key "$2" -subj "/CN=$1" -out "$DIR/.csr.$$"
	printf '%s\n' "basicConstraints=critical,CA:FALSE" "keyUsage=critical,digitalSignature" \
		"extendedKeyUsage=serverAuth,clientAuth" "subjectAltName=DNS:$1" > "$ext"
	"$OPENSSL" x509 -req -in "$DIR/.csr.$$" -CA "$4" -CAkey "$5" -CAcreateserial -days 36500 $MDOPT \
		-extfile "$ext" -out "$3" 2>/dev/null
	rm -f "$ext" "$DIR/.csr.$$"
}

root "$DIR/ca.key" "$DIR/ca.pem" "ActorV cluster root"
root "$DIR/foreign-ca.key" "$DIR/foreign-ca.pem" "Foreign root"
for n in "$@"; do
	case "$n" in *[!A-Za-z0-9_.-]*|'') echo "vtls-certs: недопустимое имя узла '$n'" >&2; exit 2;; esac
	node "$n" "$DIR/$n.key" "$DIR/$n.pem" "$DIR/ca.pem" "$DIR/ca.key"
	node "$n" "$DIR/$n-next.key" "$DIR/$n-next.pem" "$DIR/ca.pem" "$DIR/ca.key"
	node "$n" "$DIR/foreign-$n.key" "$DIR/foreign-$n.pem" "$DIR/foreign-ca.pem" "$DIR/foreign-ca.key"
	key "$DIR/stolen-$n.key"
done
# --- сертификаты с несвоевременным сроком и CRL: openssl ca ----------------------------------------
CA=$DIR/.ca.$$; mkdir -p "$CA"
cat > "$CA/ca.cnf" <<EOF
[ca]
default_ca = CA_default
[CA_default]
database = $CA/index
serial = $CA/serial
crlnumber = $CA/crlnumber
new_certs_dir = $CA
default_md = $MDCNF
default_crl_days = 36500
policy = pol
unique_subject = no
[pol]
commonName = supplied
EOF
: > "$CA/index"; echo 01 > "$CA/crlnumber"; "$OPENSSL" rand -hex 16 > "$CA/serial"
dated() {	# san key pem start end
	ext=$DIR/.ext.$$
	key "$2"
	"$OPENSSL" req -new -key "$2" -subj "/CN=$1" -out "$DIR/.csr.$$"
	printf '%s\n' "basicConstraints=critical,CA:FALSE" "keyUsage=critical,digitalSignature" \
		"extendedKeyUsage=serverAuth,clientAuth" "subjectAltName=DNS:$1" > "$ext"
	"$OPENSSL" ca -batch -config "$CA/ca.cnf" -cert "$DIR/ca.pem" -keyfile "$DIR/ca.key" -in "$DIR/.csr.$$" \
		-startdate "$4" -enddate "$5" -extfile "$ext" -notext -out "$3" 2>/dev/null
	rm -f "$ext" "$DIR/.csr.$$"
}
index_of() {	# сертификат -> запись index об отозванном
	ser=$("$OPENSSL" x509 -in "$1" -noout -serial | cut -d= -f2)
	printf 'R\t991231235959Z\t261204000000Z\t%s\tunknown\t/CN=x\n' "$ser"
}
crl() {	# out ca cakey начало конец сертификат...
	out=$1; cacert=$2; cakey=$3; from=$4; to=$5; shift 5
	: > "$CA/index"
	for c in "$@"; do index_of "$c" >> "$CA/index"; done
	"$OPENSSL" ca -config "$CA/ca.cnf" -cert "$cacert" -keyfile "$cakey" -gencrl -crl_lastupdate "$from" \
		-crl_nextupdate "$to" -out "$out" 2>/dev/null
}
for n in "$@"; do
	dated "$n" "$DIR/$n-expired.key" "$DIR/$n-expired.pem" 20200101000000Z 20210101000000Z
	dated "$n" "$DIR/$n-future.key" "$DIR/$n-future.pem" 20990101000000Z 21000101000000Z
done
NOW=$(date -u -d "1 day ago" +%Y%m%d%H%M%SZ)
for n in "$@"; do crl "$DIR/crl-$n.pem" "$DIR/ca.pem" "$DIR/ca.key" "$NOW" 21261101000000Z "$DIR/$n.pem"; done
crl "$DIR/crl-empty.pem" "$DIR/ca.pem" "$DIR/ca.key" "$NOW" 21261101000000Z
crl "$DIR/crl-expired.pem" "$DIR/ca.pem" "$DIR/ca.key" 20200101000000Z 20210101000000Z "$DIR/$1.pem"
crl "$DIR/crl-foreign.pem" "$DIR/foreign-ca.pem" "$DIR/foreign-ca.key" "$NOW" 21261101000000Z "$DIR/$1.pem"
root "$CA/forger.key" "$CA/forger.pem" "ActorV cluster root"
crl "$DIR/crl-forged.pem" "$CA/forger.pem" "$CA/forger.key" "$NOW" 21261101000000Z "$DIR/$1.pem"
crl "$DIR/crl-all.pem" "$DIR/ca.pem" "$DIR/ca.key" "$NOW" 21261101000000Z $(for n in "$@"; do echo "$DIR/$n.pem"; done)
# --- промежуточный центр: узлы ведут к корню через ica, CRL выдаёт ica (ADR 0111) --------------------------
if [ "$ALG" = ec ]; then
	inter() {	# key pem cn ca cakey: центр второго уровня (CA, pathlen 0, cRLSign)
		ext=$DIR/.ext.$$
		key "$1"
		"$OPENSSL" req -new -key "$1" -subj "/CN=$3" -out "$DIR/.csr.$$"
		printf '%s\n' "basicConstraints=critical,CA:TRUE,pathlen:0" "keyUsage=critical,keyCertSign,cRLSign" > "$ext"
		"$OPENSSL" x509 -req -in "$DIR/.csr.$$" -CA "$4" -CAkey "$5" -CAcreateserial -days "${6:-36500}" $MDOPT \
			-extfile "$ext" -out "$2" 2>/dev/null
		rm -f "$ext" "$DIR/.csr.$$"
	}
	chainnode() {	# san key pem ica icakey метка: сертификат узла от ica, в файле — лист и затем ica
		node "$1" "$2" "$CA/leaf-$6-$1.pem" "$4" "$5"
		cat "$CA/leaf-$6-$1.pem" "$4" > "$3"
	}
	inter "$DIR/ica.key" "$DIR/ica.pem" "ActorV cluster intermediate" "$DIR/ca.pem" "$DIR/ca.key"
	for n in "$@"; do
		chainnode "$n" "$DIR/i-$n.key" "$DIR/i-$n.pem" "$DIR/ica.pem" "$DIR/ica.key" ica
		crl "$DIR/crl-ica-$n.pem" "$DIR/ica.pem" "$DIR/ica.key" "$NOW" 21261101000000Z "$CA/leaf-ica-$n.pem"
	done
	crl "$DIR/crl-ica-empty.pem" "$DIR/ica.pem" "$DIR/ica.key" "$NOW" 21261101000000Z
	# CRL ica с номером сертификата, выданного не ica, а корнем (первый узел): номер чужого издателя ничего не отзывает
	crl "$DIR/crl-ica-x.pem" "$DIR/ica.pem" "$DIR/ica.key" "$NOW" 21261101000000Z "$DIR/$1.pem"
	# центр с коротким сроком (10 лет) под листом на 100 лет: срок цепочки кончается раньше срока листа
	inter "$DIR/ica-short.key" "$DIR/ica-short.pem" "ActorV cluster short intermediate" "$DIR/ca.pem" "$DIR/ca.key" 3650
	for n in "$@"; do chainnode "$n" "$DIR/is-$n.key" "$DIR/is-$n.pem" "$DIR/ica-short.pem" "$DIR/ica-short.key" short; done
	# цепочка с RSA-подписями (RSA-2048 корень и центр, лист ECDSA P-256): CRL центра подписан RSA
	if [ "$CURVE" = prime256v1 ]; then
		rsakey() { "$OPENSSL" genrsa 2048 2>/dev/null | "$OPENSSL" pkcs8 -topk8 -nocrypt -out "$1"; }
		rsaca() {	# key pem cn ca cakey
			ext=$DIR/.ext.$$
			rsakey "$1"
			"$OPENSSL" req -new -key "$1" -subj "/CN=$3" -out "$DIR/.csr.$$"
			printf '%s\n' "basicConstraints=critical,CA:TRUE${6:-}" "keyUsage=critical,keyCertSign,cRLSign" > "$ext"
			if [ -z "$4" ]; then
				"$OPENSSL" x509 -req -in "$DIR/.csr.$$" -signkey "$1" -days 36500 -sha256 -extfile "$ext" -out "$2" 2>/dev/null
			else
				"$OPENSSL" x509 -req -in "$DIR/.csr.$$" -CA "$4" -CAkey "$5" -CAcreateserial -days 36500 -sha256 \
					-extfile "$ext" -out "$2" 2>/dev/null
			fi
			rm -f "$ext" "$DIR/.csr.$$"
		}
		rsaca "$DIR/rsa-ca.key" "$DIR/rsa-ca.pem" "ActorV RSA root" ""
		rsaca "$DIR/rsa-ica.key" "$DIR/rsa-ica.pem" "ActorV RSA intermediate" "$DIR/rsa-ca.pem" "$DIR/rsa-ca.key" ",pathlen:0"
		for n in "$@"; do
			chainnode "$n" "$DIR/rsa-$n.key" "$DIR/rsa-$n.pem" "$DIR/rsa-ica.pem" "$DIR/rsa-ica.key" rsa
			crl "$DIR/crl-rsa-$n.pem" "$DIR/rsa-ica.pem" "$DIR/rsa-ica.key" "$NOW" 21261101000000Z "$CA/leaf-rsa-$n.pem"
		done
		crl "$DIR/crl-rsa-ica.pem" "$DIR/rsa-ca.pem" "$DIR/rsa-ca.key" "$NOW" 21261101000000Z "$DIR/rsa-ica.pem"
	fi
fi
rm -rf "${CA:?}"
rm -f "${DIR:?}"/*.srl
echo "vtls-certs: $DIR, узлов $#"
