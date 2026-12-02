// TechEmpower plaintext и json на fasthttp.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"

	"github.com/valyala/fasthttp"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:18082", "")
	flag.Parse()
	h := func(ctx *fasthttp.RequestCtx) {
		switch string(ctx.Path()) {
		case "/plaintext":
			ctx.SetContentType("text/plain")
			ctx.SetBodyString("Hello, World!")
		case "/json":
			ctx.SetContentType("application/json")
			b, _ := json.Marshal(struct {
				Message string `json:"message"`
			}{"Hello, World!"})
			ctx.SetBody(b)
		default:
			ctx.Error("not found", 404)
		}
	}
	s := &fasthttp.Server{Handler: h, Name: "fasthttp"}
	fmt.Fprintln(os.Stderr, "ready")
	if err := s.ListenAndServe(*addr); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
