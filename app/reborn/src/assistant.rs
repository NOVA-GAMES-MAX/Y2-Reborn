use reborn_core::AssistantRequest;
use reborn_platform::gemini;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, Receiver, Sender};

const MAX_TURNS: usize = 20; // ~10 exchanges

#[derive(Debug)]
enum Reply {
    Asked(Result<String, String>),
}

pub struct Assistant {
    client: gemini::Client,
    turns: Vec<gemini::Turn>,
    busy: bool,
    last_error: Option<String>,
    replies: (Sender<Reply>, Receiver<Reply>),
}

impl Assistant {
    pub fn load(root: &Path) -> Self {
        let key_path = gemini_key_path(root);
        let client = gemini::Client::new(key_path);
        Self {
            client,
            turns: Vec::new(),
            busy: false,
            last_error: None,
            replies: channel(),
        }
    }

    pub fn has_key(&self) -> bool {
        self.client.has_key()
    }

    pub fn has_stored_key(&self) -> bool {
        self.client.has_stored_key()
    }

    pub fn busy(&self) -> bool {
        self.busy
    }

    pub fn error(&self) -> Option<&str> {
        self.last_error.as_deref()
    }

    pub fn messages(&self) -> Vec<(String, String)> {
        self.turns
            .iter()
            .map(|t| {
                let role = if t.role == "model" {
                    "Assistant"
                } else {
                    "You"
                };
                (role.to_owned(), t.text.clone())
            })
            .collect()
    }

    pub fn request(&mut self, request: AssistantRequest) -> Result<(), String> {
        match request {
            AssistantRequest::SetKey(key) => {
                self.client.save_key(&key).map_err(|e| e.to_string())?;
                self.last_error = None;
                Ok(())
            }
            AssistantRequest::ClearKey => {
                self.client.clear_key().map_err(|e| e.to_string())?;
                self.turns.clear();
                self.busy = false;
                self.last_error = None;
                Ok(())
            }
            AssistantRequest::ClearChat => {
                self.turns.clear();
                self.last_error = None;
                self.busy = false;
                Ok(())
            }
            AssistantRequest::Ask(prompt) => {
                if self.busy {
                    return Err("Assistant is already working".into());
                }
                if !self.client.has_key() {
                    return Err("No Gemini API key set".into());
                }
                let prompt = prompt.trim().to_owned();
                if prompt.is_empty() {
                    return Err("Empty prompt".into());
                }
                self.last_error = None;
                self.turns.push(gemini::Turn {
                    role: "user".into(),
                    text: prompt,
                });
                while self.turns.len() > MAX_TURNS {
                    let drop = self.turns.len() - MAX_TURNS;
                    self.turns.drain(0..drop);
                }
                let turns = self.turns.clone();
                let client = self.client.clone();
                let tx = self.replies.0.clone();
                self.busy = true;
                std::thread::Builder::new()
                    .name("assistant-ask".into())
                    .spawn(move || {
                        let result = client.ask(&turns).map_err(|e| e.to_string());
                        let _ = tx.send(Reply::Asked(result));
                    })
                    .map_err(|e| e.to_string())?;
                Ok(())
            }
        }
    }

    /// Drain finished replies. Returns true if UI should refresh.
    pub fn poll(&mut self) -> bool {
        let mut changed = false;
        while let Ok(reply) = self.replies.1.try_recv() {
            match reply {
                Reply::Asked(result) => {
                    self.busy = false;
                    match result {
                        Ok(text) => {
                            self.last_error = None;
                            // Cap stored replies so a maximum-length answer
                            // cannot make the chat page wrap work unbounded.
                            let text: String = text.chars().take(20_000).collect();
                            self.turns.push(gemini::Turn {
                                role: "model".into(),
                                text,
                            });
                            while self.turns.len() > MAX_TURNS {
                                let drop = self.turns.len() - MAX_TURNS;
                                self.turns.drain(0..drop);
                            }
                        }
                        Err(e) => {
                            self.last_error = Some(e);
                        }
                    }
                    changed = true;
                }
            }
        }
        changed
    }
}

pub fn gemini_key_path(root: &Path) -> PathBuf {
    root.join("state/gemini.json")
}

impl super::Runtime {
    pub(crate) fn assistant_request(
        &mut self,
        request: reborn_core::AssistantRequest,
    ) -> Result<(), String> {
        self.assistant.request(request)?;
        self.assistant_view();
        Ok(())
    }

    pub(crate) fn assistant_tick(&mut self) {
        if self.assistant.poll() {
            self.assistant_view();
            self.dirty.mark_render();
        }
    }

    pub(crate) fn assistant_view(&mut self) {
        self.ui.assistant.has_key = self.assistant.has_key();
        self.ui.assistant.key_on_device = self.assistant.has_stored_key();
        self.ui.assistant.busy = self.assistant.busy();
        self.ui.assistant.error = self.assistant.error().map(|s| s.to_owned());
        self.ui.assistant.messages = self.assistant.messages();
        // Wrap once here, when the conversation changes, instead of on
        // every frame the chat page is drawn.
        let wrapped = self
            .ui
            .assistant
            .messages
            .iter()
            .map(|(_, text)| reborn_ui::pages::chat_lines(text))
            .collect();
        self.ui.assistant.wrapped = wrapped;
    }
}
