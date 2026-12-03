#!/usr/bin/env python3
"""RSS по этапам Crypto_devTlsMem: серверы, клиенты, рукопожатия, клиенты отпущены. Запуск: tools/tls-mem.sh [N]."""
import subprocess, sys, os, time
n = sys.argv[1] if len(sys.argv) > 1 else "300"
bb = os.environ["BB"]; d = bb + "/.work/tlsweb"
env = dict(os.environ, TLS_N=n, TLS_CERT=d + "/ec.pem", TLS_KEY=d + "/ec.key", BB_KERNEL="active")
p = subprocess.Popen([bb + "/tools/run64.sh"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env, cwd=bb)
def pid():
    out = subprocess.run(["pgrep", "-f", "active/blackbox-console$"], capture_output=True, text=True).stdout.split()
    return int(out[0])
def rss(pi):
    for l in open("/proc/%d/status" % pi):
        if l.startswith("VmRSS"): return int(l.split()[1])
def step(cmd, tag):
    p.stdin.write("Crypto_devTlsMem.%s\n" % cmd); p.stdin.flush()
    while True:
        l = p.stdout.readline()
        if not l: raise SystemExit("конец вывода")
        if l.startswith("OK " + tag): break
    time.sleep(0.5)
    return rss(pid())
time.sleep(3)
pi = pid(); base = rss(pi)
s0 = step("Setup", "setup"); s1 = step("Servers", "servers"); s2 = step("Clients", "clients"); s3 = step("Handshakes", "handshakes"); s4 = step("DropClients", "dropped")
N = int(n)
print("N=%d базa %d КБ; серверы до рукопожатия %.2f КБ/соед; клиенты %.2f; после рукопожатий (оба) %.2f; клиенты отпущены (только серверы) %.2f КБ/соед" %
      (N, s0, (s1 - s0) / N, (s2 - s1) / N, (s3 - s2) / N, (s4 - s0) / N))
p.stdin.close(); p.kill()
