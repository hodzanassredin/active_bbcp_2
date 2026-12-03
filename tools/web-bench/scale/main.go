// Клиент замера «простаивающие соединения»: открывает N соединений к серверу
// (по 127.0.0.x, чтобы пройти 64k портов на адрес), на каждом делает один
// запрос и оставляет открытым; затем снимает память и CPU сервера по pid,
// задержку эха при всех открытых соединениях и пачку одновременных запросов.
//
//	scale -addr 127.0.0.1:18080 -n 100000 -pid 1234 [-srcips 24] [-samples 3000]
package main

import (
	"bufio"
	"flag"
	"fmt"
	"math/rand"
	"net"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

var req = []byte("GET /x HTTP/1.1\r\nHost: t\r\n\r\n")

func readResp(r *bufio.Reader) error {
	n := 0
	for {
		line, err := r.ReadString('\n')
		if err != nil {
			return err
		}
		if line == "\r\n" {
			break
		}
		if strings.HasPrefix(strings.ToLower(line), "content-length:") {
			n, _ = strconv.Atoi(strings.TrimSpace(line[15:]))
		}
	}
	_, err := r.Discard(n)
	return err
}

func status(pid int, key string) int64 {
	b, err := os.ReadFile(fmt.Sprintf("/proc/%d/status", pid))
	if err != nil {
		return -1
	}
	for _, l := range strings.Split(string(b), "\n") {
		if strings.HasPrefix(l, key+":") {
			f := strings.Fields(l)
			v, _ := strconv.ParseInt(f[1], 10, 64)
			return v
		}
	}
	return -1
}

func memAvail() int64 { // КиБ
	return meminfo("MemAvailable:")
}

// Память ядра, не возвращаемая системе: сокеты обоих концов (хост нагружен —
// число грубое, на 100k и больше сигнал заметно выше шума).
func sunreclaim() int64 { return meminfo("SUnreclaim:") }

func meminfo(key string) int64 {
	b, _ := os.ReadFile("/proc/meminfo")
	for _, l := range strings.Split(string(b), "\n") {
		if strings.HasPrefix(l, key) {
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

func pct(v []time.Duration, p float64) time.Duration {
	return v[int(float64(len(v)-1)*p)]
}

func main() {
	addr := flag.String("addr", "127.0.0.1:18080", "адрес сервера")
	n := flag.Int("n", 10000, "соединений")
	pid := flag.Int("pid", 0, "pid сервера")
	srcips := flag.Int("srcips", 24, "адресов 127.0.0.x источника")
	par := flag.Int("par", 256, "одновременных открытий")
	samples := flag.Int("samples", 3000, "замеров задержки")
	burst := flag.Int("burst", 1000, "пачка одновременных запросов")
	label := flag.String("label", "", "метка строки результата")
	flag.Parse()

	avail0 := memAvail()
	su0 := sunreclaim()
	rss0 := status(*pid, "VmRSS")
	conns := make([]net.Conn, *n)
	var okc, fail int64
	var firstErr atomic.Value
	t0 := time.Now()
	var wg sync.WaitGroup
	next := int64(-1)
	for w := 0; w < *par; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				i := int(atomic.AddInt64(&next, 1))
				if i >= *n {
					return
				}
				ip := net.IPv4(127, 0, 0, byte(2+i%*srcips))
				d := net.Dialer{LocalAddr: &net.TCPAddr{IP: ip}, Timeout: 30 * time.Second}
				c, err := d.Dial("tcp", *addr)
				if err == nil {
					c.SetDeadline(time.Now().Add(60 * time.Second))
					_, err = c.Write(req)
					if err == nil {
						err = readResp(bufio.NewReaderSize(c, 256))
					}
					c.SetDeadline(time.Time{})
				}
				if err != nil {
					atomic.AddInt64(&fail, 1)
					firstErr.CompareAndSwap(nil, err.Error())
					if c != nil {
						c.Close()
					}
					continue
				}
				conns[i] = c
				atomic.AddInt64(&okc, 1)
			}
		}()
	}
	wg.Wait()
	openT := time.Since(t0)
	time.Sleep(2 * time.Second)
	rss1 := status(*pid, "VmRSS")
	avail1 := memAvail()
	su1 := sunreclaim()
	vm1 := status(*pid, "VmSize")
	thr := status(*pid, "Threads")
	live := make([]net.Conn, 0, okc)
	for _, c := range conns {
		if c != nil {
			live = append(live, c)
		}
	}
	// покой: CPU сервера за 5 с
	c0 := cpuTicks(*pid)
	time.Sleep(5 * time.Second)
	idleCPU := float64(cpuTicks(*pid)-c0) / 100 / 5 * 100 // % одного ядра

	// задержка эха, последовательно
	var lat []time.Duration
	rd := bufio.NewReaderSize(nil, 256)
	for s := 0; s < *samples && len(live) > 0; s++ {
		c := live[rand.Intn(len(live))]
		rd.Reset(c)
		c.SetDeadline(time.Now().Add(20 * time.Second))
		t := time.Now()
		if _, err := c.Write(req); err != nil {
			continue
		}
		if err := readResp(rd); err != nil {
			continue
		}
		lat = append(lat, time.Since(t))
	}
	sort.Slice(lat, func(a, b int) bool { return lat[a] < lat[b] })

	// пачка: burst одновременных запросов на разных соединениях
	var burstT time.Duration
	var bok int64
	if len(live) > 0 {
		b := *burst
		if b > len(live) {
			b = len(live)
		}
		perm := rand.Perm(len(live))[:b]
		var bw sync.WaitGroup
		tb := time.Now()
		for _, ix := range perm {
			bw.Add(1)
			go func(c net.Conn) {
				defer bw.Done()
				c.SetDeadline(time.Now().Add(30 * time.Second))
				if _, err := c.Write(req); err != nil {
					return
				}
				if readResp(bufio.NewReaderSize(c, 256)) == nil {
					atomic.AddInt64(&bok, 1)
				}
			}(live[ix])
		}
		bw.Wait()
		burstT = time.Since(tb)
	}
	rss2 := status(*pid, "VmRSS")
	hwm := status(*pid, "VmHWM")

	perConn := float64(0)
	sysPerConn := float64(0)
	kernPerConn := float64(0)
	if okc > 0 {
		perConn = float64(rss1-rss0) * 1024 / float64(okc)
		sysPerConn = float64(avail0-avail1) * 1024 / float64(okc)
		kernPerConn = float64(su1-su0) * 1024 / float64(okc)
	}
	var p50, p99, mx time.Duration
	if len(lat) > 0 {
		p50, p99, mx = pct(lat, 0.5), pct(lat, 0.99), lat[len(lat)-1]
	}
	fe, _ := firstErr.Load().(string)
	fmt.Printf("RESULT label=%s n=%d ok=%d fail=%d open_s=%.2f open_rate=%.0f/s rss0_kb=%d rss_kb=%d rss_per_conn_B=%.0f hwm_kb=%d vm_kb=%d threads=%d sys_avail_drop_per_conn_B=%.0f kernel_sunreclaim_per_conn_B=%.0f idle_cpu_pct=%.2f lat_p50_us=%d lat_p99_us=%d lat_max_us=%d burst=%d burst_ok=%d burst_ms=%d rss_after_burst_kb=%d firsterr=%q\n",
		*label, *n, okc, fail, openT.Seconds(), float64(okc)/openT.Seconds(), rss0, rss1, perConn, hwm, vm1, thr,
		sysPerConn, kernPerConn, idleCPU, p50.Microseconds(), p99.Microseconds(), mx.Microseconds(), *burst, bok, burstT.Milliseconds(), rss2, fe)
	for _, c := range live {
		c.Close()
	}
}
