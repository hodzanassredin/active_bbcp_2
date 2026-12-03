// Нагрузочный клиент в духе wrk для замера по методике TechEmpower:
// -c соединений, на каждом пачка из -pipe запросов GET (конвейер HTTP/1.1),
// -d секунд после прогрева -warm. Ответы разбираются по Content-Length.
// Печатает req/s, среднюю и p99 задержку пачки, число ошибок, RSS сервера (-pid).
//
//	load -addr 127.0.0.1:18080 -path /plaintext -c 256 -pipe 16 -d 10 -warm 3 -pid 1234
package main

import (
	"crypto/tls"
	"flag"
	"math"
	"fmt"
	"net"
	"os"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

type conn struct {
	c    net.Conn
	buf  []byte
	r, w int
}

// readResponses читает n ответов; возвращает число прочитанных до ошибки.
func (cn *conn) readResponses(n int) (int, error) {
	got := 0
	for got < n {
		// заголовок
		for {
			i := indexCRLF2(cn.buf[cn.r:cn.w])
			if i >= 0 {
				hdr := cn.buf[cn.r : cn.r+i]
				cl := contentLength(hdr)
				need := i + 4 + cl
				for cn.w-cn.r < need {
					if err := cn.fill(); err != nil {
						return got, err
					}
				}
				cn.r += need
				got++
				break
			}
			if err := cn.fill(); err != nil {
				return got, err
			}
		}
	}
	if cn.r == cn.w {
		cn.r, cn.w = 0, 0
	}
	return got, nil
}

func (cn *conn) fill() error {
	if cn.r > 0 && cn.w == len(cn.buf) {
		copy(cn.buf, cn.buf[cn.r:cn.w])
		cn.w -= cn.r
		cn.r = 0
	}
	if cn.w == len(cn.buf) {
		nb := make([]byte, len(cn.buf)*2)
		copy(nb, cn.buf[:cn.w])
		cn.buf = nb
	}
	n, err := cn.c.Read(cn.buf[cn.w:])
	cn.w += n
	if n > 0 {
		return nil
	}
	return err
}

func indexCRLF2(b []byte) int {
	for i := 0; i+3 < len(b); i++ {
		if b[i] == '\r' && b[i+1] == '\n' && b[i+2] == '\r' && b[i+3] == '\n' {
			return i
		}
	}
	return -1
}

func contentLength(h []byte) int {
	s := string(h)
	l := strings.ToLower(s)
	i := strings.Index(l, "content-length:")
	if i < 0 {
		return 0
	}
	j := i + 15
	k := j
	for k < len(s) && s[k] != '\r' {
		k++
	}
	v, _ := strconv.Atoi(strings.TrimSpace(s[j:k]))
	return v
}

func countErr(errs *int64, stop chan struct{}) {
	select {
	case <-stop:
	default:
		atomic.AddInt64(errs, 1)
	}
}

func status(pid int, key string) int64 {
	b, err := os.ReadFile(fmt.Sprintf("/proc/%d/status", pid))
	if err != nil {
		return -1
	}
	for _, l := range strings.Split(string(b), "\n") {
		if strings.HasPrefix(l, key+":") {
			v, _ := strconv.ParseInt(strings.Fields(l)[1], 10, 64)
			return v
		}
	}
	return -1
}

func cpuTicks(pid int) int64 {
	b, err := os.ReadFile(fmt.Sprintf("/proc/%d/stat", pid))
	if err != nil {
		return -1
	}
	s := string(b)
	s = s[strings.LastIndex(s, ")")+2:]
	f := strings.Fields(s)
	u, _ := strconv.ParseInt(f[11], 10, 64)
	k, _ := strconv.ParseInt(f[12], 10, 64)
	return u + k
}

func main() {
	addr := flag.String("addr", "127.0.0.1:18080", "")
	path := flag.String("path", "/plaintext", "")
	nc := flag.Int("c", 256, "соединений")
	pipe := flag.Int("pipe", 1, "запросов в пачке (конвейер)")
	dur := flag.Float64("d", 10, "секунд замера")
	warm := flag.Float64("warm", 3, "секунд прогрева")
	pid := flag.Int("pid", 0, "pid сервера для RSS и CPU")
	procs := flag.Int("procs", 8, "GOMAXPROCS клиента")
	label := flag.String("label", "", "")
	srcips := flag.Int("srcips", 4, "адресов 127.0.0.x источника")
	useTLS := flag.Bool("tls", false, "HTTPS (сертификат не проверяется)")
	tlsVer := flag.Int("tlsver", 0, "0 — любая, 12 или 13 — только эта версия TLS")
	flag.Parse()
	runtime.GOMAXPROCS(*procs)

	req := []byte("GET " + *path + " HTTP/1.1\r\nHost: localhost\r\nAccept: */*\r\n\r\n")
	batch := make([]byte, 0, len(req)**pipe)
	for i := 0; i < *pipe; i++ {
		batch = append(batch, req...)
	}

	var total, errs int64
	var measuring int32
	// гистограмма задержек пачки: логарифмические корзины по 1 мкс .. ~17 с
	const nb = 160
	var hist [nb]int64
	bucket := func(d time.Duration) int {
		b := int(math.Log2(float64(d.Microseconds())+1) * 4)
		if b >= nb {
			b = nb - 1
		}
		return b
	}
	var sumNs, nBatches int64
	stop := make(chan struct{})
	var wg sync.WaitGroup
	conns := make([]*conn, *nc)
	for i := 0; i < *nc; i++ {
		ip := net.IPv4(127, 0, 0, byte(1+i%*srcips))
		d := net.Dialer{LocalAddr: &net.TCPAddr{IP: ip}, Timeout: 10 * time.Second}
		c, err := d.Dial("tcp", *addr)
		if err != nil {
			fmt.Fprintln(os.Stderr, "dial:", err)
			os.Exit(1)
		}
		if tc, ok := c.(*net.TCPConn); ok {
			tc.SetNoDelay(true)
		}
		if *useTLS {
			tc := tls.Client(c, tlsConf(*tlsVer))
			if err := tc.Handshake(); err != nil {
				fmt.Fprintln(os.Stderr, "tls:", err)
				os.Exit(1)
			}
			c = tc
		}
		conns[i] = &conn{c: c, buf: make([]byte, 64*1024)}
	}
	for _, cn := range conns {
		wg.Add(1)
		go func(cn *conn) {
			defer wg.Done()
			for {
				select {
				case <-stop:
					return
				default:
				}
				t := time.Now()
				if _, err := cn.c.Write(batch); err != nil {
					countErr(&errs, stop)
					return
				}
				n, err := cn.readResponses(*pipe)
				if err != nil {
					countErr(&errs, stop)
					return
				}
				if atomic.LoadInt32(&measuring) == 1 {
					el := time.Since(t)
					atomic.AddInt64(&total, int64(n))
					atomic.AddInt64(&sumNs, el.Nanoseconds())
					atomic.AddInt64(&nBatches, 1)
					atomic.AddInt64(&hist[bucket(el)], 1)
				}
			}
		}(cn)
	}
	time.Sleep(time.Duration(*warm * float64(time.Second)))
	c0 := cpuTicks(*pid)
	atomic.StoreInt32(&measuring, 1)
	t0 := time.Now()
	time.Sleep(time.Duration(*dur * float64(time.Second)))
	atomic.StoreInt32(&measuring, 0)
	el := time.Since(t0)
	c1 := cpuTicks(*pid)
	close(stop)
	for _, cn := range conns {
		cn.c.Close()
	}
	wg.Wait()
	nbt := atomic.LoadInt64(&nBatches)
	avg := time.Duration(0)
	if nbt > 0 {
		avg = time.Duration(sumNs / nbt)
	}
	// p99
	var cum int64
	p99 := time.Duration(0)
	idx := []int{}
	for i := range hist {
		idx = append(idx, i)
	}
	sort.Ints(idx)
	for _, b := range idx {
		cum += hist[b]
		if float64(cum) >= 0.99*float64(nbt) {
			p99 = time.Duration(math.Pow(2, float64(b)/4) * float64(time.Microsecond))
			break
		}
	}
	rps := float64(total) / el.Seconds()
	cpu := float64(c1-c0) / 100 / el.Seconds() * 100
	fmt.Printf("LOAD label=%s path=%s c=%d pipe=%d rps=%.0f avg_batch_us=%d p99_batch_us=%d errors=%d server_rss_kb=%d server_cpu_pct=%.0f\n",
		*label, *path, *nc, *pipe, rps, avg.Microseconds(), p99.Microseconds(), errs, status(*pid, "VmHWM"), cpu)
}

func tlsConf(ver int) *tls.Config {
	cf := &tls.Config{InsecureSkipVerify: true, ServerName: "localhost"}
	switch ver {
	case 12:
		cf.MinVersion, cf.MaxVersion = tls.VersionTLS12, tls.VersionTLS12
	case 13:
		cf.MinVersion, cf.MaxVersion = tls.VersionTLS13, tls.VersionTLS13
	}
	return cf
}
