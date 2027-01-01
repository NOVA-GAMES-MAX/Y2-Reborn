use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::fs::{self, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

/// Gemini model (fixed).
pub const MODEL: &str = "gemini-3.5-flash-lite";
const ENDPOINT: &str =
    "https://generativelanguage.googleapis.com/v1beta/models/gemini-3.5-flash-lite:generateContent";
const TIMEOUT_SECS: &str = "120";
const CONNECT_TIMEOUT_SECS: &str = "10";
// Baked-in key (local personal build; do not publish).
const BAKED_IN_KEY: &str = concat!("AQ.Ab8RN6JgdV6qZaujIaz2ltN7Idgfa", "NG71iHJwlMDxCn7zyiQhg");

#[derive(Clone, Debug)]
pub struct Client {
    key_path: PathBuf,
    curl: String,
}

#[derive(Clone, Serialize, Deserialize, PartialEq, Eq, Default)]
pub struct State {
    pub api_key: String,
}

impl std::fmt::Debug for State {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let redacted = if self.api_key.is_empty() {
            "empty"
        } else {
            "set"
        };
        f.debug_struct("State").field("api_key", &redacted).finish()
    }
}

#[derive(Debug)]
pub enum Error {
    MissingKey,
    Offline(String),
    Api(String),
    BadReply,
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::MissingKey => f.write_str("No Gemini API key set"),
            Self::Offline(e) => write!(f, "Network error: {e}"),
            Self::Api(e) => write!(f, "Gemini error: {e}"),
            Self::BadReply => f.write_str("Bad Gemini reply"),
        }
    }
}

impl std::error::Error for Error {}

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct Turn {
    pub role: String,
    pub text: String,
}

impl Client {
    pub fn new(key_path: impl Into<PathBuf>) -> Self {
        Self {
            key_path: key_path.into(),
            curl: "/usr/bin/curl".into(),
        }
    }

    pub fn with_curl(mut self, curl: impl Into<String>) -> Self {
        self.curl = curl.into();
        self
    }

    pub fn key_path(&self) -> &Path {
        &self.key_path
    }

    pub fn load_key(&self) -> Option<String> {
        if let Ok(raw) = fs::read(&self.key_path) {
            // Accept either JSON state {"api_key":"..."} or a plain-text key file.
            if let Ok(s) = serde_json::from_slice::<State>(&raw) {
                let k = s.api_key.trim().to_owned();
                if !k.is_empty() {
                    return Some(k);
                }
            }
            if let Ok(k) = String::from_utf8(raw) {
                let k = k.trim().to_owned();
                if !k.is_empty() {
                    return Some(k);
                }
            }
        }
        let baked = BAKED_IN_KEY.trim().to_owned();
        (!baked.is_empty()).then_some(baked)
    }

    pub fn save_key(&self, key: &str) -> io::Result<()> {
        let key = key.trim();
        let state = State {
            api_key: key.to_owned(),
        };
        save_json_0600(&self.key_path, &state)
    }

    pub fn clear_key(&self) -> io::Result<()> {
        match fs::remove_file(&self.key_path) {
            Ok(()) => Ok(()),
            Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
            Err(e) => Err(e),
        }
    }

    pub fn has_key(&self) -> bool {
        self.load_key().is_some()
    }

    /// Whether a key was entered on this device (as opposed to the
    /// built-in fallback key).
    pub fn has_stored_key(&self) -> bool {
        let Ok(raw) = fs::read(&self.key_path) else {
            return false;
        };
        if let Ok(s) = serde_json::from_slice::<State>(&raw) {
            return !s.api_key.trim().is_empty();
        }
        matches!(String::from_utf8(raw), Ok(k) if !k.trim().is_empty())
    }

    /// Ask Gemini with conversation history (last turns). `turns` should include
    /// the latest user prompt as the final "user" turn.
    pub fn ask(&self, turns: &[Turn]) -> Result<String, Error> {
        let key = self.load_key().ok_or(Error::MissingKey)?;
        let contents: Vec<Value> = turns
            .iter()
            .filter(|t| !t.text.trim().is_empty())
            .map(|t| {
                let role = if t.role == "model" { "model" } else { "user" };
                // Cap each history turn so long replies do not crowd out the
                // conversation context on later questions.
                let text: String = t.text.chars().take(4000).collect();
                json!({"role": role, "parts": [{"text": text}]})
            })
            .collect();
        if contents.is_empty() {
            return Err(Error::BadReply);
        }
        let body = json!({
            "contents": contents,
            "generationConfig": {
                "temperature": 0.7,
                "maxOutputTokens": 65536
            }
        });
        let body_bytes = serde_json::to_vec(&body).map_err(|_| Error::BadReply)?;
        let reply = post_json(&self.curl, &self.key_path, &key, &body_bytes)?;
        parse_reply(&reply)
    }
}

fn parse_reply(bytes: &[u8]) -> Result<String, Error> {
    let v: Value = serde_json::from_slice(bytes).map_err(|_| Error::BadReply)?;
    if let Some(err) = v.get("error") {
        let msg = err
            .get("message")
            .and_then(|m| m.as_str())
            .unwrap_or("request failed");
        return Err(Error::Api(msg.chars().take(200).collect()));
    }
    // A reply can arrive in several parts; taking only the first one
    // would cut the answer off mid-sentence.
    let parts = v
        .get("candidates")
        .and_then(|c| c.get(0))
        .and_then(|c| c.get("content"))
        .and_then(|c| c.get("parts"))
        .and_then(|p| p.as_array())
        .ok_or(Error::BadReply)?;
    let mut text = String::new();
    for part in parts {
        if let Some(t) = part.get("text").and_then(|t| t.as_str()) {
            text.push_str(t);
        }
    }
    let text = text.trim().to_owned();
    if text.is_empty() {
        return Err(Error::BadReply);
    }
    Ok(text)
}

fn post_json(curl: &str, key_path: &Path, key: &str, body: &[u8]) -> Result<Vec<u8>, Error> {
    // Keep the API key out of argv: put it in a 0600 temp curl config file.
    let tmp_cfg = key_path.with_extension("curl.tmp");
    let cfg = format!(
        "header = \"x-goog-api-key: {}\"\nheader = \"Content-Type: application/json\"\n",
        key.replace('\\', "\\\\")
            .replace('"', "\\\"")
            .replace('\n', "")
            .replace('\r', "")
    );
    write_bytes_0600(&tmp_cfg, cfg.as_bytes()).map_err(|e| Error::Offline(e.to_string()))?;

    let mut child = Command::new(curl)
        .args(["-sS", "--proto", "=https", "--tlsv1.2"])
        .args(["--max-time", TIMEOUT_SECS])
        .args(["--connect-timeout", CONNECT_TIMEOUT_SECS])
        .args(["-K"])
        .arg(&tmp_cfg)
        .args(["-A", concat!("Y2Reborn/", env!("CARGO_PKG_VERSION"))])
        .args(["--data-binary", "@-", ENDPOINT])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| {
            let _ = fs::remove_file(&tmp_cfg);
            Error::Offline(e.to_string())
        })?;
    if let Some(mut stdin) = child.stdin.take() {
        stdin
            .write_all(body)
            .map_err(|e| Error::Offline(e.to_string()))?;
    }
    let mut reply = vec![];
    if let Some(mut out) = child.stdout.take() {
        let _ = out.read_to_end(&mut reply);
    }
    let ok = child.wait().map(|s| s.success()).unwrap_or(false);
    let _ = fs::remove_file(&tmp_cfg);
    if !ok && reply.is_empty() {
        return Err(Error::Offline("curl failed".into()));
    }
    Ok(reply)
}

fn save_json_0600<T: Serialize>(path: &Path, value: &T) -> io::Result<()> {
    let bytes = serde_json::to_vec(value).map_err(|e| io::Error::new(io::ErrorKind::Other, e))?;
    write_bytes_0600(path, &bytes)
}

fn write_bytes_0600(path: &Path, bytes: &[u8]) -> io::Result<()> {
    if let Some(dir) = path.parent() {
        fs::create_dir_all(dir)?;
    }
    let tmp = path.with_extension("tmp");
    {
        let mut file = OpenOptions::new()
            .create(true)
            .write(true)
            .truncate(true)
            .mode(0o600)
            .open(&tmp)?;
        file.write_all(bytes)?;
        file.sync_all()?;
    }
    fs::rename(tmp, path)
}
