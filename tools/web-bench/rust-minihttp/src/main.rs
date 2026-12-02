// TechEmpower plaintext и json на may-minihttp (Rust; сопрограммы, как в TFB).
use may_minihttp::{HttpServer, HttpService, Request, Response};
use std::io;

#[derive(Clone)]
struct Bench;

impl HttpService for Bench {
    fn call(&mut self, req: Request, rsp: &mut Response) -> io::Result<()> {
        match req.path() {
            "/plaintext" => {
                rsp.header("Content-Type: text/plain").body("Hello, World!");
            }
            "/json" => {
                rsp.header("Content-Type: application/json")
                    .body("{\"message\":\"Hello, World!\"}");
            }
            _ => {
                rsp.status_code(404, "Not Found");
            }
        }
        Ok(())
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let addr = args.get(1).cloned().unwrap_or("127.0.0.1:18083".to_string());
    let workers: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(1);
    may::config().set_workers(workers);
    let server = HttpServer(Bench).start(addr).unwrap();
    eprintln!("ready");
    server.join().unwrap();
}
