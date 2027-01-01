use crate::{app::App, asset};
use anyhow::{Context, Result};
use serde_json::{json, Value};
use std::io::Read;
use std::sync::Arc;
use tiny_http::{Header, Method, Request, Response, Server};

const MAX_JSON: usize = 96 << 20;
const CSP: &str = "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; connect-src 'self'; worker-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'";

pub fn start() -> Result<String> {
    let server = Arc::new(Server::http("127.0.0.1:0").map_err(|error| anyhow::anyhow!("{error}"))?);
    let host = server.server_addr().to_string();
    let token = format!(
        "{:032x}{:032x}",
        rand::random::<u128>(),
        rand::random::<u128>()
    );
    let url = format!("http://{host}/#{token}");
    let app = App::new();
    for _ in 0..8 {
        let (server, host, token, app) = (server.clone(), host.clone(), token.clone(), app.clone());
        std::thread::spawn(move || {
            while let Ok(mut request) = server.recv() {
                let (status, mime, body) = match reply(&app, &mut request, &host, &token) {
                    Ok(reply) => reply,
                    Err(error) => error_reply(400, &format!("{error:#}")),
                };
                let response = Response::from_data(body)
                    .with_status_code(status)
                    .with_header(header("Content-Type", mime))
                    .with_header(header("Cache-Control", "no-store"))
                    .with_header(header("Content-Security-Policy", CSP))
                    .with_header(header("Referrer-Policy", "no-referrer"))
                    .with_header(header("X-Content-Type-Options", "nosniff"))
                    .with_header(header("Cross-Origin-Resource-Policy", "same-origin"));
                let _ = request.respond(response);
            }
        });
    }
    Ok(url)
}

fn header(name: &str, value: &str) -> Header {
    Header::from_bytes(name.as_bytes(), value.as_bytes()).unwrap()
}

type Reply = (u16, &'static str, Vec<u8>);

fn error_reply(status: u16, error: &str) -> Reply {
    (
        status,
        "application/json",
        json!({"error":error}).to_string().into_bytes(),
    )
}

fn reply(app: &App, request: &mut Request, host: &str, token: &str) -> Result<Reply> {
    let headers = request.headers();
    let field = |name| {
        headers
            .iter()
            .find(|header| header.field.equiv(name))
            .map(|h| h.value.as_str())
    };
    let origin = format!("http://{host}");
    if field("Host") != Some(host)
        || field("Origin").is_some_and(|s| s != origin)
        || field("Sec-Fetch-Site").is_some_and(|site| !matches!(site, "same-origin" | "none"))
    {
        return Ok(error_reply(403, "Invalid companion origin"));
    }
    let (page, query) = request.url().split_once('?').unwrap_or((request.url(), ""));
    let name = page.trim_start_matches('/');
    match request.method() {
        Method::Post => {
            if field("X-Token") != Some(token) {
                return Ok(error_reply(403, "Invalid companion session"));
            }
            let name = name.to_owned();
            let limit = MAX_JSON as u64;
            if request.body_length().is_some_and(|len| len > MAX_JSON) {
                return Ok(error_reply(413, "Request is too large"));
            }
            let mut body = Vec::new();
            request.as_reader().take(limit + 1).read_to_end(&mut body)?;
            if body.len() > MAX_JSON {
                return Ok(error_reply(413, "Request is too large"));
            }
            let args = serde_json::from_slice(&body).context("Invalid request")?;
            Ok((
                200,
                "application/json",
                serde_json::to_vec(&app.call(&name, args)?)?,
            ))
        }
        Method::Get => {
            let resource = if name.is_empty() { "page.html" } else { name };
            let mime = if resource == "page.html" {
                Some("text/html; charset=utf-8")
            } else if resource == "freepsxboot-LICENSE.txt" {
                Some("text/plain; charset=utf-8")
            } else if resource == "sd2psxtd-logo.png" {
                Some("image/png")
            } else if resource.ends_with(".css") {
                Some("text/css; charset=utf-8")
            } else if resource.ends_with(".js") {
                Some("text/javascript; charset=utf-8")
            } else {
                None
            };
            if let Some((mime, data)) = mime.zip(asset(resource)) {
                return Ok((200, mime, data.to_vec()));
            }
            let args: serde_json::Map<String, Value> =
                url::form_urlencoded::parse(query.as_bytes())
                    .map(|(key, value)| (key.into_owned(), Value::String(value.into_owned())))
                    .collect();
            if args.get("token").and_then(Value::as_str) != Some(token) {
                return Ok(error_reply(403, "Invalid companion session"));
            }
            let (mime, data) = app.download(name, Value::Object(args))?;
            Ok((200, mime, data))
        }
        _ => Ok(error_reply(405, "Unsupported method")),
    }
}
