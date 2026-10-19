// afv_rslib: Anki's rslib (26.09.3) behind the small C ABI in include/afv_rslib.h: the rslib
// engine prototype of Anki for Vita (bee-san/Anki_for_vita #1; first measured as option A of
// bee-san/Rubi_for_vita #220). AGPL-3.0-or-later, as rslib.
//
// Why direct Collection calls and not AMGI's Backend::run_service_method: the C side then needs no
// protobuf code, and the link keeps only what these calls reach (the backend's dispatch table
// references every service: scheduler, import/export, card rendering, statistics, ...). The calls
// are the ones Anki's own backend makes for sync (rslib/src/backend/sync.rs), in the same order:
// login, normal_sync, full_upload / full_download with the collection closed and reopened,
// MediaManager::sync_media.
#![allow(clippy::missing_safety_doc)]

use std::ffi::c_char;
use std::ffi::c_int;
use std::ffi::c_void;
use std::ffi::CStr;
use std::future::Future;
use std::path::Path;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::Mutex;
use std::time::Duration;

use anki::collection::Collection;
use anki::collection::CollectionBuilder;
use anki::config::BoolKey;
use anki::decks::DeckId;
use anki::error::AnkiError;
use anki::error::NetworkErrorKind;
use anki::error::SyncErrorKind;
use anki::notes::Note;
use anki::progress::Progress;
use anki::progress::ProgressState;
use anki::sync::collection::normal::SyncActionRequired;
use anki::sync::collection::status::online_sync_status_check;
use anki::sync::http_client::HttpSyncClient;
use anki::sync::login::sync_login;
use anki::sync::login::SyncAuth;
use anki_proto::notes::note_fields_check_response::State as NoteFieldsState;
use futures::future::AbortHandle;
use futures::future::Abortable;
use reqwest::Client;
use reqwest::Url;
use sha1::Digest;
use sha1::Sha1;
use tokio::runtime::Runtime;
use unicode_normalization::UnicodeNormalization;

// ---- codes (include/afv_rslib.h) ----
const RSL_OK: c_int = 0;
const RSL_E_ARG: c_int = -1;
const RSL_E_STATE: c_int = -2;
const RSL_E_AUTH: c_int = -3;
const RSL_E_NETWORK: c_int = -4;
const RSL_E_TLS: c_int = -5;
const RSL_E_SERVER: c_int = -6;
const RSL_E_CONFLICT: c_int = -7;
const RSL_E_CLIENT_TOO_OLD: c_int = -8;
const RSL_E_CLOCK: c_int = -9;
const RSL_E_SANITY: c_int = -10;
const RSL_E_TOO_LARGE: c_int = -11;
const RSL_E_CANCELLED: c_int = -12;
const RSL_E_DB: c_int = -13;
const RSL_E_IO: c_int = -14;
const RSL_E_NOT_FOUND: c_int = -15;
const RSL_E_INTERNAL: c_int = -99;

const RSL_TLS_NO_BUILTIN_ROOTS: u32 = 0x1;
const RSL_SYNC_MEDIA: u32 = 0x1;
const RSL_ADD_SKIP_FIRST_FIELD_DUPLICATE: u32 = 0x1;
const RSL_DUP_NONE: i32 = 0;
const RSL_DUP_GUID: i32 = 1;
const RSL_DUP_FIRST_FIELD: i32 = 2;

const VERSION: &CStr = c"afv_rslib 0.1.0 (rslib 26.09.3 29bb700b)";

#[repr(C)]
pub struct RslConfig {
    size: u32,
    flags: u32,
    extra_ca_pem: *const c_char,
    io_timeout_secs: u32,
    sqlite_cache_kib: u32,
    sqlite_soft_heap_kib: u32,
}

#[repr(C)]
pub struct RslAuth {
    endpoint: *const c_char,
    hkey: *const c_char,
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct RslProgress {
    kind: i32,
    stage: i32,
    transferred: u64,
    total: u64,
    local_update: u32,
    local_remove: u32,
    remote_update: u32,
    remote_remove: u32,
    media_checked: u32,
    media_downloaded: u32,
    media_uploaded: u32,
    media_removed: u32,
}

pub type RslProgressFn = Option<unsafe extern "C" fn(*mut c_void, *const RslProgress) -> c_int>;

#[repr(C)]
pub struct RslSyncOut {
    required: i32,
    upload_ok: i32,
    download_ok: i32,
    host_number: u32,
    new_endpoint: [c_char; 256],
    server_message: [c_char; 256],
}

#[repr(C)]
pub struct RslNote {
    notetype: *const c_char,
    deck: *const c_char,
    fields: *const *const c_char,
    field_count: u32,
    guid: *const c_char,
    tags: *const c_char,
}

#[repr(C)]
pub struct RslCounts {
    notes: i64,
    cards: i64,
    revlog: i64,
    graves: i64,
    decks: i64,
    notetypes: i64,
}

pub struct RslCtx {
    rt: Runtime,
    client: Client,
    col: Option<Collection>,
    progress: Arc<Mutex<ProgressState>>,
    io_timeout_secs: u32,
    /// rsl_config.sqlite_cache_kib (0: rslib's own 40 MiB)
    cache_kib: u32,
    last_error: String,
}

/// An error code and a message without secrets.
struct Fail(c_int, String);

type R<T> = std::result::Result<T, Fail>;

impl From<AnkiError> for Fail {
    fn from(e: AnkiError) -> Self {
        let tr = anki::prelude::I18n::template_only();
        let code = match &e {
            AnkiError::SyncError { source } => match source.kind {
                SyncErrorKind::AuthFailed => RSL_E_AUTH,
                SyncErrorKind::Conflict => RSL_E_CONFLICT,
                SyncErrorKind::ClientTooOld => RSL_E_CLIENT_TOO_OLD,
                SyncErrorKind::ClockIncorrect => RSL_E_CLOCK,
                SyncErrorKind::UploadTooLarge => RSL_E_TOO_LARGE,
                SyncErrorKind::ResyncRequired
                | SyncErrorKind::DatabaseCheckRequired
                | SyncErrorKind::SanityCheckFailed { .. } => RSL_E_SANITY,
                _ => RSL_E_SERVER,
            },
            AnkiError::NetworkError { source } => {
                let info = source.info.to_ascii_lowercase();
                if info.contains("certificate") || info.contains("tls") || info.contains("handshake") {
                    RSL_E_TLS
                } else {
                    match source.kind {
                        NetworkErrorKind::Offline | NetworkErrorKind::Timeout => RSL_E_NETWORK,
                        _ => RSL_E_NETWORK,
                    }
                }
            }
            AnkiError::Interrupted => RSL_E_CANCELLED,
            AnkiError::DbError { .. } => RSL_E_DB,
            AnkiError::FileIoError { .. } => RSL_E_IO,
            AnkiError::NotFound { .. } => RSL_E_NOT_FOUND,
            AnkiError::InvalidInput { .. } | AnkiError::CardTypeError { .. } | AnkiError::TemplateError { .. } => RSL_E_ARG,
            AnkiError::CollectionNotOpen | AnkiError::CollectionAlreadyOpen => RSL_E_STATE,
            AnkiError::DatabaseCheckRequired => RSL_E_SANITY,
            _ => RSL_E_INTERNAL,
        };
        let mut msg = e.message(&tr);
        if let AnkiError::NetworkError { source } = &e {
            if !source.info.is_empty() && !msg.contains(&source.info) {
                msg = format!("{msg} ({})", source.info);
            }
        }
        Fail(code, msg)
    }
}

fn fail<T>(code: c_int, msg: impl Into<String>) -> R<T> {
    Err(Fail(code, msg.into()))
}

/// Removes every secret from a message (belt and braces: rslib's messages do not carry them).
fn scrub(mut msg: String, secrets: &[&str]) -> String {
    for s in secrets {
        if s.len() >= 4 {
            msg = msg.replace(s, "[redacted]");
        }
    }
    msg
}

unsafe fn cstr<'a>(p: *const c_char, what: &str) -> R<&'a str> {
    if p.is_null() {
        return fail(RSL_E_ARG, format!("{what}: NULL"));
    }
    CStr::from_ptr(p)
        .to_str()
        .or_else(|_| fail(RSL_E_ARG, format!("{what}: not UTF-8")))
}

unsafe fn opt_cstr<'a>(p: *const c_char, what: &str) -> R<Option<&'a str>> {
    if p.is_null() {
        Ok(None)
    } else {
        cstr(p, what).map(Some)
    }
}

fn copy_out(dst: &mut [c_char], s: &str) {
    if dst.is_empty() {
        return;
    }
    let n = s.len().min(dst.len() - 1);
    for (d, b) in dst.iter_mut().zip(s.as_bytes()[..n].iter()) {
        *d = *b as c_char;
    }
    dst[n] = 0;
}

unsafe fn copy_out_raw(dst: *mut c_char, len: usize, s: &str) -> bool {
    if dst.is_null() || len == 0 {
        return false;
    }
    let buf = std::slice::from_raw_parts_mut(dst, len);
    copy_out(buf, s);
    s.len() < len
}

fn endpoint_url(endpoint: &str) -> R<Url> {
    let url = Url::parse(endpoint)
        .and_then(|u| u.join("./"))
        .or_else(|_| fail(RSL_E_ARG, "endpoint: not a URL"))?;
    if url.scheme() != "https" && !(cfg!(feature = "insecure-http") && url.scheme() == "http") {
        return fail(RSL_E_ARG, "endpoint: only https:// is allowed");
    }
    Ok(url)
}

unsafe fn auth_from(auth: *const RslAuth, timeout: u32) -> R<(SyncAuth, String)> {
    if auth.is_null() {
        return fail(RSL_E_ARG, "auth: NULL");
    }
    let a = &*auth;
    let endpoint = endpoint_url(cstr(a.endpoint, "endpoint")?)?;
    let hkey = cstr(a.hkey, "hkey")?.to_string();
    if hkey.is_empty() {
        return fail(RSL_E_AUTH, "not signed in");
    }
    Ok((
        SyncAuth {
            hkey: hkey.clone(),
            endpoint: Some(endpoint),
            io_timeout_secs: Some(timeout),
        },
        hkey,
    ))
}

fn progress_to_c(p: Option<Progress>) -> RslProgress {
    let mut out = RslProgress::default();
    match p {
        Some(Progress::NormalSync(n)) => {
            out.kind = 1;
            out.stage = n.stage as i32;
            out.local_update = n.local_update as u32;
            out.local_remove = n.local_remove as u32;
            out.remote_update = n.remote_update as u32;
            out.remote_remove = n.remote_remove as u32;
        }
        Some(Progress::FullSync(f)) => {
            out.kind = 2;
            out.transferred = f.transferred_bytes as u64;
            out.total = f.total_bytes as u64;
        }
        Some(Progress::MediaSync(m)) => {
            out.kind = 3;
            out.media_checked = m.checked as u32;
            out.media_downloaded = m.downloaded_files as u32;
            out.media_uploaded = m.uploaded_files as u32;
            out.media_removed = (m.downloaded_deletions + m.uploaded_deletions) as u32;
        }
        _ => {}
    }
    out
}

/// How a cancel stops a call.
#[derive(Clone, Copy, PartialEq)]
enum Cancel {
    /// Drop the call's future at once (login, full sync, media: nothing to roll back here).
    Now,
    /// Ask rslib first (its own progress check rolls a normal sync back and tells the server),
    /// then drop the future after 3 s.
    Graceful,
}

/// Runs a call on the context's runtime, giving the C callback the progress every 100 ms.
/// Returns the call's result and whether the future was dropped by a cancel.
fn drive<T, F>(
    rt: &Runtime,
    progress: &Arc<Mutex<ProgressState>>,
    cb: RslProgressFn,
    user: *mut c_void,
    cancel: Cancel,
    fut: F,
) -> (anki::error::Result<T>, bool)
where
    F: Future<Output = anki::error::Result<T>>,
{
    let (handle, reg) = AbortHandle::new_pair();
    let abortable = Abortable::new(fut, reg);
    rt.block_on(async move {
        tokio::pin!(abortable);
        let mut tick = tokio::time::interval(Duration::from_millis(100));
        let mut cancel_at: Option<tokio::time::Instant> = None;
        loop {
            tokio::select! {
                r = &mut abortable => {
                    return match r {
                        Ok(v) => (v, false),
                        Err(_) => (Err(AnkiError::Interrupted), true),
                    };
                }
                _ = tick.tick() => {
                    if let Some(at) = cancel_at {
                        if tokio::time::Instant::now() >= at {
                            handle.abort();
                        }
                        continue;
                    }
                    if let Some(f) = cb {
                        let p = progress_to_c(progress.lock().unwrap().last_progress);
                        if unsafe { f(user, &p) } != 0 {
                            progress.lock().unwrap().want_abort = true;
                            if cancel == Cancel::Now {
                                handle.abort();
                            } else {
                                cancel_at = Some(tokio::time::Instant::now() + Duration::from_secs(3));
                            }
                        }
                    }
                }
            }
        }
    })
}

impl RslCtx {
    fn new(cfg: Option<&RslConfig>) -> R<RslCtx> {
        let (flags, extra, timeout, cache_kib, soft_kib) = match cfg {
            Some(c) => {
                if (c.size as usize) < std::mem::size_of::<RslConfig>() {
                    return fail(RSL_E_ARG, "config: size");
                }
                (
                    c.flags,
                    unsafe { opt_cstr(c.extra_ca_pem, "extra_ca_pem")? },
                    c.io_timeout_secs,
                    c.sqlite_cache_kib,
                    c.sqlite_soft_heap_kib,
                )
            }
            None => (0, None, 0, 0, 0),
        };
        sqlite_preinit()?;
        if soft_kib > 0 {
            unsafe { rusqlite::ffi::sqlite3_soft_heap_limit64(soft_kib as i64 * 1024) };
        }
        let rt = tokio::runtime::Builder::new_current_thread()
            .enable_io()
            .enable_time()
            .max_blocking_threads(1)
            .thread_stack_size(256 * 1024)
            .thread_keep_alive(Duration::from_secs(10))
            .build()
            .or_else(|e| fail(RSL_E_INTERNAL, format!("runtime: {e}")))?;
        let _guard = rt.enter();
        // As Anki's own client (backend/mod.rs web_client): HTTP/1 only. No proxy from the
        // environment; https only unless the insecure-http feature is on (host tests).
        let mut b = Client::builder()
            .http1_only()
            .use_rustls_tls()
            .no_proxy()
            .https_only(!cfg!(feature = "insecure-http"));
        if flags & RSL_TLS_NO_BUILTIN_ROOTS != 0 {
            b = b.tls_built_in_root_certs(false);
        }
        if let Some(path) = extra {
            let pem = std::fs::read(path).or_else(|_| fail(RSL_E_IO, "extra_ca_pem: cannot read"))?;
            let certs = reqwest::Certificate::from_pem_bundle(&pem)
                .or_else(|_| fail(RSL_E_ARG, "extra_ca_pem: not a PEM certificate bundle"))?;
            if certs.is_empty() {
                return fail(RSL_E_ARG, "extra_ca_pem: no certificate");
            }
            for c in certs {
                b = b.add_root_certificate(c);
            }
        } else if flags & RSL_TLS_NO_BUILTIN_ROOTS != 0 {
            return fail(RSL_E_ARG, "RSL_TLS_NO_BUILTIN_ROOTS needs extra_ca_pem");
        }
        let client = b
            .build()
            .or_else(|e| fail(RSL_E_TLS, format!("TLS client: {e}")))?;
        drop(_guard);
        Ok(RslCtx {
            rt,
            client,
            col: None,
            progress: Arc::new(Mutex::new(ProgressState::default())),
            io_timeout_secs: if timeout == 0 { 30 } else { timeout },
            cache_kib,
            last_error: String::new(),
        })
    }

    fn col(&mut self) -> R<&mut Collection> {
        match self.col.as_mut() {
            Some(c) => Ok(c),
            None => fail(RSL_E_STATE, "no collection open"),
        }
    }

    fn open(&mut self, col_path: &str, media_folder: &str, media_db: &str) -> R<()> {
        if self.col.is_some() {
            return fail(RSL_E_STATE, "a collection is open already");
        }
        let dir = Path::new(col_path).parent().map(PathBuf::from).unwrap_or_default();
        set_temp_dir(&dir);
        std::fs::create_dir_all(media_folder).or_else(|_| fail(RSL_E_IO, "cannot make the media folder"))?;
        let col = CollectionBuilder::new(col_path)
            .set_media_paths(media_folder, media_db)
            .set_shared_progress_state(self.progress.clone())
            .build()?;
        apply_cache(&col, self.cache_kib)?;
        self.col = Some(col);
        Ok(())
    }

    fn close(&mut self) -> R<()> {
        match self.col.take() {
            Some(c) => Ok(c.close(None)?),
            None => fail(RSL_E_STATE, "no collection open"),
        }
    }

    fn login(&mut self, endpoint: &str, user: &str, pass: &str, cb: RslProgressFn, ud: *mut c_void) -> R<String> {
        let url = endpoint_url(endpoint)?;
        let fut = sync_login(user, pass, Some(url.to_string()), self.client.clone());
        let (r, _) = drive(&self.rt, &self.progress, cb, ud, Cancel::Now, fut);
        Ok(r?.hkey)
    }

    fn media_sync(&mut self, auth: SyncAuth, cb: RslProgressFn, ud: *mut c_void) -> R<()> {
        let client = self.client.clone();
        let col = match self.col.as_mut() {
            Some(c) => c,
            None => return fail(RSL_E_STATE, "no collection open"),
        };
        let mgr = col.media()?;
        let progress = col.new_progress_handler();
        let fut = mgr.sync_media(progress, auth, client, None);
        let (r, _) = drive(&self.rt, &self.progress, cb, ud, Cancel::Now, fut);
        Ok(r?)
    }

    fn sync(&mut self, auth: SyncAuth, flags: u32, out: &mut RslSyncOut, cb: RslProgressFn, ud: *mut c_void) -> R<()> {
        let client = self.client.clone();
        let rt = &self.rt;
        let progress = &self.progress;
        let col = match self.col.as_mut() {
            Some(c) => c,
            None => return fail(RSL_E_STATE, "no collection open"),
        };
        let fut = col.normal_sync(auth.clone(), client.clone());
        let (r, dropped) = drive(rt, progress, cb, ud, Cancel::Graceful, fut);
        if dropped {
            // As the backend does when its abort handle fires: roll back and tell the server.
            let db = col.storage.db();
            if !db.is_autocommit() {
                let _ = db.execute_batch("rollback");
            }
            let a2 = auth.clone();
            let _ = rt.block_on(async move {
                tokio::time::timeout(
                    Duration::from_secs(5),
                    anki::sync::collection::progress::sync_abort(a2, client),
                )
                .await
            });
        }
        let o = r?;
        let (required, up, down) = match o.required {
            SyncActionRequired::NoChanges => (0, 0, 0),
            SyncActionRequired::NormalSyncRequired => (1, 0, 0),
            SyncActionRequired::FullSyncRequired { upload_ok, download_ok } => {
                (2, upload_ok as i32, download_ok as i32)
            }
        };
        // normal_sync returns NoChanges after it has synced; it never returns NormalSyncRequired.
        out.required = required;
        out.upload_ok = up;
        out.download_ok = down;
        out.host_number = o.host_number;
        copy_out(&mut out.new_endpoint, o.new_endpoint.as_deref().unwrap_or(""));
        copy_out(&mut out.server_message, &o.server_message);
        if flags & RSL_SYNC_MEDIA != 0 && required != 2 {
            let mut a = auth;
            if let Some(ep) = &o.new_endpoint {
                a.endpoint = Some(endpoint_url(ep)?);
            }
            self.media_sync(a, cb, ud)?;
        }
        Ok(())
    }

    fn full_sync(&mut self, auth: SyncAuth, upload: bool, flags: u32, cb: RslProgressFn, ud: *mut c_void) -> R<()> {
        // Asks the server first, with rslib's own check (sync/collection/meta.rs): a full sync only
        // when one is required, and only in a direction it allows. So an empty collection is never
        // uploaded over a server that has one (upload_ok = !local.empty || remote.empty), and a
        // server's empty one never replaces a local collection, whatever the caller asks.
        let client = self.client.clone();
        let local = self.col()?.sync_meta()?;
        let mut server = HttpSyncClient::new(auth.clone(), client.clone());
        let (st, _) = drive(&self.rt, &self.progress, cb, ud, Cancel::Now, online_sync_status_check(local, &mut server));
        match st?.required {
            SyncActionRequired::FullSyncRequired { upload_ok, .. } if upload && !upload_ok => {
                return fail(RSL_E_ARG, "a full upload is not allowed: this collection is empty and the server's is not")
            }
            SyncActionRequired::FullSyncRequired { download_ok, .. } if !upload && !download_ok => {
                return fail(RSL_E_ARG, "a full download is not allowed: the server's collection is empty")
            }
            SyncActionRequired::FullSyncRequired { .. } => {}
            _ => return fail(RSL_E_STATE, "the server needs no full sync: use rsl_sync"),
        }
        let col = match self.col.take() {
            Some(c) => c,
            None => return fail(RSL_E_STATE, "no collection open"),
        };
        let mut builder = col.as_builder();
        let (r, _) = if upload {
            drive(&self.rt, &self.progress, cb, ud, Cancel::Now, col.full_upload(auth.clone(), client))
        } else {
            drive(&self.rt, &self.progress, cb, ud, Cancel::Now, col.full_download(auth.clone(), client))
        };
        // Reopened whatever the outcome, as the backend does.
        let col = builder.build()?;
        apply_cache(&col, self.cache_kib)?;
        self.col = Some(col);
        r?;
        if flags & RSL_SYNC_MEDIA != 0 {
            self.media_sync(auth, cb, ud)?;
        }
        Ok(())
    }

    fn add_note(&mut self, n: &RslNote, flags: u32) -> R<(i64, i32)> {
        let notetype = unsafe { cstr(n.notetype, "notetype")? };
        let deck = unsafe { cstr(n.deck, "deck")? };
        let guid = unsafe { opt_cstr(n.guid, "guid")? };
        let tags = unsafe { opt_cstr(n.tags, "tags")? };
        let mut fields = Vec::with_capacity(n.field_count as usize);
        for i in 0..n.field_count as usize {
            if n.fields.is_null() {
                return fail(RSL_E_ARG, "fields: NULL");
            }
            fields.push(unsafe { cstr(*n.fields.add(i), "field")? }.to_string());
        }
        let col = self.col()?;
        let nt = match col.get_notetype_by_name(notetype)? {
            Some(nt) => nt,
            None => return fail(RSL_E_NOT_FOUND, "no such note type"),
        };
        if fields.len() > nt.fields.len() {
            return fail(RSL_E_ARG, "more fields than the note type has");
        }
        if let Some(g) = guid {
            if g.is_empty() {
                return fail(RSL_E_ARG, "guid: empty");
            }
            let found: Option<i64> = col
                .storage
                .db()
                .query_row("select id from notes where guid = ?", [g], |r| r.get(0))
                .ok();
            if let Some(id) = found {
                return Ok((id, RSL_DUP_GUID));
            }
        }
        let mut note = Note::new(&nt);
        if let Some(g) = guid {
            note.guid = g.to_string();
        }
        for (i, f) in fields.into_iter().enumerate() {
            note.set_field(i, f)?;
        }
        if let Some(t) = tags {
            note.tags = t.split_whitespace().map(str::to_string).collect();
        }
        if flags & RSL_ADD_SKIP_FIRST_FIELD_DUPLICATE != 0 && col.note_fields_check(&note)? == NoteFieldsState::Duplicate {
            if let Some(id) = first_field_duplicate(col, &note)? {
                return Ok((id, RSL_DUP_FIRST_FIELD));
            }
        }
        let did: DeckId = col.get_or_create_normal_deck(deck)?.id;
        col.add_note(&mut note, did)?;
        Ok((note.id.0, RSL_DUP_NONE))
    }
}

/// The collection's page cache (rslib sets 40 MiB on every connection it opens).
fn apply_cache(col: &Collection, kib: u32) -> R<()> {
    if kib > 0 {
        col.storage
            .db()
            .pragma_update(None, "cache_size", -(kib as i64))
            .map_err(|e| Fail(RSL_E_DB, e.to_string()))?;
    }
    Ok(())
}

/// The note with the same first field, as rslib's duplicate check finds it (notes/mod.rs
/// is_duplicate: the note type, the checksum of the first field without HTML, then the text).
fn first_field_duplicate(col: &mut Collection, note: &Note) -> R<Option<i64>> {
    let first = note.fields().first().map(String::as_str).unwrap_or("");
    let first: String = if col.get_config_bool(BoolKey::NormalizeNoteText) {
        first.nfc().collect()
    } else {
        first.to_string()
    };
    let stripped = anki::text::strip_html_preserving_media_filenames(&first).into_owned();
    let digest = Sha1::digest(stripped.as_bytes());
    let csum = u32::from_be_bytes([digest[0], digest[1], digest[2], digest[3]]) as i64;
    let db = col.storage.db();
    let mut stmt = db
        .prepare("select id, flds from notes where mid = ? and csum = ?")
        .map_err(|e| Fail(RSL_E_DB, e.to_string()))?;
    let rows = stmt
        .query_map([note.notetype_id.0, csum], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?)))
        .map_err(|e| Fail(RSL_E_DB, e.to_string()))?;
    for row in rows {
        let (id, flds) = row.map_err(|e| Fail(RSL_E_DB, e.to_string()))?;
        let f0 = flds.split('\x1f').next().unwrap_or("");
        if anki::text::strip_html_preserving_media_filenames(f0) == stripped {
            return Ok(Some(id));
        }
    }
    Ok(None)
}

/// SQLite with the Vita VFS (SQLITE_OS_OTHER): real mutexes, then sqlite3_initialize, once,
/// before rusqlite's first open (csrc/sqlite_vfs.c afv_sqlite_preinit).
#[cfg(any(target_os = "vita", feature = "vfs"))]
fn sqlite_preinit() -> R<()> {
    extern "C" {
        fn afv_sqlite_preinit() -> c_int;
    }
    static ONCE: std::sync::OnceLock<c_int> = std::sync::OnceLock::new();
    let rc = *ONCE.get_or_init(|| unsafe { afv_sqlite_preinit() });
    if rc == 0 {
        Ok(())
    } else {
        fail(RSL_E_DB, format!("SQLite start: {rc}"))
    }
}

#[cfg(not(any(target_os = "vita", feature = "vfs")))]
fn sqlite_preinit() -> R<()> {
    Ok(())
}

#[cfg(any(target_os = "vita", feature = "vfs"))]
fn set_temp_dir(dir: &Path) {
    extern "C" {
        fn afv_sqlite_vfs_set_temp_dir(dir: *const c_char) -> c_int;
    }
    if let Some(s) = dir.to_str() {
        if let Ok(c) = std::ffi::CString::new(s) {
            unsafe {
                afv_sqlite_vfs_set_temp_dir(c.as_ptr());
            }
        }
    }
}

#[cfg(not(any(target_os = "vita", feature = "vfs")))]
fn set_temp_dir(_dir: &Path) {}

// ---- the C ABI ----

unsafe fn finish(ctx: *mut RslCtx, r: R<()>, secrets: &[&str]) -> c_int {
    let ctx = &mut *ctx;
    match r {
        Ok(()) => {
            ctx.last_error.clear();
            RSL_OK
        }
        Err(Fail(code, msg)) => {
            ctx.last_error = scrub(msg, secrets);
            code
        }
    }
}

#[no_mangle]
pub extern "C" fn rsl_version() -> *const c_char {
    VERSION.as_ptr()
}

#[no_mangle]
pub extern "C" fn rsl_abi_version() -> c_int {
    1
}

#[no_mangle]
pub unsafe extern "C" fn rsl_new(cfg: *const RslConfig, err: *mut c_char, err_len: usize) -> *mut RslCtx {
    let cfg = if cfg.is_null() { None } else { Some(&*cfg) };
    match RslCtx::new(cfg) {
        Ok(c) => {
            copy_out_raw(err, err_len, "");
            Box::into_raw(Box::new(c))
        }
        Err(Fail(_, msg)) => {
            copy_out_raw(err, err_len, &msg);
            std::ptr::null_mut()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn rsl_free(ctx: *mut RslCtx) {
    if !ctx.is_null() {
        let mut c = Box::from_raw(ctx);
        if let Some(col) = c.col.take() {
            let _ = col.close(None);
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn rsl_last_error(ctx: *const RslCtx, buf: *mut c_char, len: usize) -> usize {
    if ctx.is_null() {
        return 0;
    }
    let msg = &(*ctx).last_error;
    copy_out_raw(buf, len, msg);
    msg.len()
}

#[no_mangle]
pub unsafe extern "C" fn rsl_open(ctx: *mut RslCtx, col_path: *const c_char, media_folder: *const c_char, media_db: *const c_char) -> c_int {
    if ctx.is_null() {
        return RSL_E_ARG;
    }
    let r = (|| {
        let c = cstr(col_path, "collection_path")?;
        let m = cstr(media_folder, "media_folder")?;
        let d = cstr(media_db, "media_db")?;
        (*ctx).open(c, m, d)
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_close(ctx: *mut RslCtx) -> c_int {
    if ctx.is_null() {
        return RSL_E_ARG;
    }
    let r = (*ctx).close();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_login(
    ctx: *mut RslCtx,
    endpoint: *const c_char,
    user: *const c_char,
    password: *const c_char,
    hkey: *mut c_char,
    hkey_len: usize,
    cb: RslProgressFn,
    ud: *mut c_void,
) -> c_int {
    if ctx.is_null() {
        return RSL_E_ARG;
    }
    let pass = opt_cstr(password, "password").ok().flatten().unwrap_or("");
    let user_s = opt_cstr(user, "user").ok().flatten().unwrap_or("");
    let mut key = String::new();
    let r = (|| {
        let e = cstr(endpoint, "endpoint")?;
        let u = cstr(user, "user")?;
        let p = cstr(password, "password")?;
        key = (*ctx).login(e, u, p, cb, ud)?;
        if !copy_out_raw(hkey, hkey_len, &key) {
            copy_out_raw(hkey, hkey_len, "");
            return fail(RSL_E_ARG, "hkey buffer too small");
        }
        Ok(())
    })();
    finish(ctx, r, &[pass, user_s, &key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_sync(ctx: *mut RslCtx, auth: *const RslAuth, flags: u32, out: *mut RslSyncOut, cb: RslProgressFn, ud: *mut c_void) -> c_int {
    if ctx.is_null() || out.is_null() {
        return RSL_E_ARG;
    }
    let mut key = String::new();
    let r = (|| {
        let (a, k) = auth_from(auth, (*ctx).io_timeout_secs)?;
        key = k;
        (*ctx).sync(a, flags, &mut *out, cb, ud)
    })();
    finish(ctx, r, &[&key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_full_sync(ctx: *mut RslCtx, auth: *const RslAuth, upload: c_int, flags: u32, cb: RslProgressFn, ud: *mut c_void) -> c_int {
    if ctx.is_null() {
        return RSL_E_ARG;
    }
    let mut key = String::new();
    let r = (|| {
        let (a, k) = auth_from(auth, (*ctx).io_timeout_secs)?;
        key = k;
        (*ctx).full_sync(a, upload != 0, flags, cb, ud)
    })();
    finish(ctx, r, &[&key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_media_sync(ctx: *mut RslCtx, auth: *const RslAuth, cb: RslProgressFn, ud: *mut c_void) -> c_int {
    if ctx.is_null() {
        return RSL_E_ARG;
    }
    let mut key = String::new();
    let r = (|| {
        let (a, k) = auth_from(auth, (*ctx).io_timeout_secs)?;
        key = k;
        (*ctx).media_sync(a, cb, ud)
    })();
    finish(ctx, r, &[&key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_add_note(ctx: *mut RslCtx, note: *const RslNote, flags: u32, note_id: *mut i64, dup: *mut i32) -> c_int {
    if ctx.is_null() || note.is_null() {
        return RSL_E_ARG;
    }
    let r = (*ctx).add_note(&*note, flags).map(|(id, d)| {
        if !note_id.is_null() {
            *note_id = id;
        }
        if !dup.is_null() {
            *dup = d;
        }
    });
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_add_media(ctx: *mut RslCtx, name: *const c_char, data: *const c_void, len: usize, final_name: *mut c_char, final_len: usize) -> c_int {
    if ctx.is_null() || (data.is_null() && len > 0) {
        return RSL_E_ARG;
    }
    let r = (|| {
        let n = cstr(name, "name")?;
        let bytes = if len == 0 { &[][..] } else { std::slice::from_raw_parts(data as *const u8, len) };
        let col = (*ctx).col()?;
        let mgr = col.media()?;
        let got = mgr.add_file(n, bytes)?;
        if !final_name.is_null() && !copy_out_raw(final_name, final_len, &got) {
            return fail(RSL_E_ARG, "final_name buffer too small");
        }
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_get_counts(ctx: *mut RslCtx, out: *mut RslCounts) -> c_int {
    if ctx.is_null() || out.is_null() {
        return RSL_E_ARG;
    }
    let r = (|| {
        let col = (*ctx).col()?;
        let db = col.storage.db();
        let q = |sql: &str| -> R<i64> {
            db.query_row(sql, [], |r| r.get(0)).map_err(|e| Fail(RSL_E_DB, e.to_string()))
        };
        let o = &mut *out;
        o.notes = q("select count() from notes")?;
        o.cards = q("select count() from cards")?;
        o.revlog = q("select count() from revlog")?;
        o.graves = q("select count() from graves")?;
        o.decks = q("select count() from decks")?;
        o.notetypes = q("select count() from notetypes")?;
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_sqlite_mem(current: *mut i64, highwater: *mut i64, reset: c_int) -> c_int {
    let mut cur: i64 = 0;
    let mut hi: i64 = 0;
    let rc = rusqlite::ffi::sqlite3_status64(rusqlite::ffi::SQLITE_STATUS_MEMORY_USED, &mut cur, &mut hi, reset);
    if !current.is_null() {
        *current = cur;
    }
    if !highwater.is_null() {
        *highwater = hi;
    }
    rc
}

#[no_mangle]
pub extern "C" fn rsl_sqlite_soft_heap_limit(bytes: i64) -> i64 {
    unsafe { rusqlite::ffi::sqlite3_soft_heap_limit64(bytes) }
}

// ---- measurement builds: a counting global allocator ----

#[cfg(feature = "heap-stats")]
mod heap {
    use std::alloc::GlobalAlloc;
    use std::alloc::Layout;
    use std::alloc::System;
    use std::sync::atomic::AtomicUsize;
    use std::sync::atomic::Ordering;

    pub static CUR: AtomicUsize = AtomicUsize::new(0);
    pub static PEAK: AtomicUsize = AtomicUsize::new(0);

    fn add(n: usize) {
        let c = CUR.fetch_add(n, Ordering::Relaxed) + n;
        PEAK.fetch_max(c, Ordering::Relaxed);
    }

    fn sub(n: usize) {
        CUR.fetch_sub(n, Ordering::Relaxed);
    }

    pub struct Counting;

    unsafe impl GlobalAlloc for Counting {
        unsafe fn alloc(&self, l: Layout) -> *mut u8 {
            let p = System.alloc(l);
            if !p.is_null() {
                add(l.size());
            }
            p
        }
        unsafe fn alloc_zeroed(&self, l: Layout) -> *mut u8 {
            let p = System.alloc_zeroed(l);
            if !p.is_null() {
                add(l.size());
            }
            p
        }
        unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
            System.dealloc(p, l);
            sub(l.size());
        }
        unsafe fn realloc(&self, p: *mut u8, l: Layout, new: usize) -> *mut u8 {
            let q = System.realloc(p, l, new);
            if !q.is_null() {
                sub(l.size());
                add(new);
            }
            q
        }
    }
}

#[cfg(feature = "heap-stats")]
#[global_allocator]
static GLOBAL: heap::Counting = heap::Counting;

#[no_mangle]
pub unsafe extern "C" fn rsl_heap_stats(current: *mut u64, peak: *mut u64) -> c_int {
    #[cfg(feature = "heap-stats")]
    {
        use std::sync::atomic::Ordering;
        if !current.is_null() {
            *current = heap::CUR.load(Ordering::Relaxed) as u64;
        }
        if !peak.is_null() {
            *peak = heap::PEAK.load(Ordering::Relaxed) as u64;
        }
        RSL_OK
    }
    #[cfg(not(feature = "heap-stats"))]
    {
        let _ = (current, peak);
        RSL_E_STATE
    }
}

#[no_mangle]
pub extern "C" fn rsl_heap_reset_peak() {
    #[cfg(feature = "heap-stats")]
    {
        use std::sync::atomic::Ordering;
        heap::PEAK.store(heap::CUR.load(Ordering::Relaxed), Ordering::Relaxed);
    }
}

// ---- size comparison only (feature backend-abi): AMGI's / AnkiDroid's entry point ----
// Backend::run_service_method takes a service and method index and protobuf bytes; every service
// rslib has is behind it (scheduler, import/export, card rendering, statistics, FSRS, ...), so the
// link keeps them all. engine/rslib measures what that costs against the direct calls above.
#[cfg(feature = "backend-abi")]
mod backend_abi {
    use std::ffi::c_int;

    use anki::backend::init_backend;
    use anki::backend::Backend;

    #[no_mangle]
    pub unsafe extern "C" fn rsl_backend_new(init: *const u8, len: usize) -> *mut Backend {
        let bytes = if init.is_null() || len == 0 { &[][..] } else { std::slice::from_raw_parts(init, len) };
        match init_backend(bytes) {
            Ok(b) => Box::into_raw(Box::new(b)),
            Err(_) => std::ptr::null_mut(),
        }
    }

    /// 0 with the output message in *out, 1 with a BackendError message; free with rsl_backend_free_buf.
    #[no_mangle]
    pub unsafe extern "C" fn rsl_backend_run(
        b: *mut Backend,
        service: u32,
        method: u32,
        input: *const u8,
        len: usize,
        out: *mut *mut u8,
        out_len: *mut usize,
    ) -> c_int {
        if b.is_null() || out.is_null() || out_len.is_null() {
            return -1;
        }
        let bytes = if input.is_null() || len == 0 { &[][..] } else { std::slice::from_raw_parts(input, len) };
        let (rc, v) = match (*b).run_service_method(service, method, bytes) {
            Ok(v) => (0, v),
            Err(v) => (1, v),
        };
        let v = v.into_boxed_slice();
        *out_len = v.len();
        *out = Box::into_raw(v) as *mut u8;
        rc
    }

    #[no_mangle]
    pub unsafe extern "C" fn rsl_backend_free_buf(p: *mut u8, len: usize) {
        if !p.is_null() {
            drop(Box::from_raw(std::ptr::slice_from_raw_parts_mut(p, len)));
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn rsl_backend_free(b: *mut Backend) {
        if !b.is_null() {
            drop(Box::from_raw(b));
        }
    }
}
