"""Страница для tools/wt-chrome.sh: отдаёт wt-chrome.html и печатает строки, присланные страницей (POST /log?текст).
   wt-chrome-page.py <порт страницы>"""
import http.server,sys,urllib.parse
class H(http.server.SimpleHTTPRequestHandler):
    def do_POST(s):
        print("PAGE:",urllib.parse.unquote(s.path[5:]),flush=True); s.send_response(200); s.end_headers()
    def log_message(s,*a): pass
http.server.HTTPServer(("127.0.0.1",int(sys.argv[1])),H).serve_forever()
