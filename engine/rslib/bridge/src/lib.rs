// afv_rslib: Anki's rslib (26.09.3) behind the small C ABI in include/afv_rslib.h (ABI 2): the
// rslib engine of Anki for Vita (bee-san/Anki_for_vita #1, docs/engine-rslib.md; first measured as
// option A of bee-san/Rubi_for_vita #220). AGPL-3.0-or-later, as rslib.
//
// Why direct Collection calls and not AMGI's Backend::run_service_method: the C side then needs no
// protobuf code, and the link keeps only what these calls reach (the backend's dispatch table
// references every service: scheduler, import/export, card rendering, statistics, ...). The calls
// are the ones Anki's own backend makes for sync (rslib/src/backend/sync.rs), in the same order:
// login, normal_sync, full_upload / full_download with the collection closed and reopened,
// MediaManager::sync_media.
#![allow(clippy::missing_safety_doc)]

// AGENTS.md: http:// exists only in a host test build; a Vita build never has it. CI's rslib-vita
// job checks the library for the marker below too.
#[cfg(all(target_os = "vita", feature = "insecure-http"))]
compile_error!("the insecure-http feature (http:// endpoints) is for host test builds only: a Vita build never has it");

use std::cell::UnsafeCell;
use std::ffi::c_char;
use std::ffi::c_int;
use std::ffi::c_void;
use std::ffi::CStr;
use std::ffi::CString;
use std::future::Future;
use std::io::Read;
use std::path::Path;
use std::path::PathBuf;
use std::pin::pin;
use std::sync::atomic::AtomicBool;
use std::sync::atomic::Ordering;
use std::sync::Arc;
use std::sync::Mutex;
use std::task::Poll;
use std::time::Duration;

use anki::collection::Collection;
use anki::collection::CollectionBuilder;
use anki::config::BoolKey;
use anki::dbcheck::DatabaseCheckProgress;
use anki::decks::DeckId;
use anki::error::AnkiError;
use anki::error::NetworkErrorKind;
use anki::error::SyncErrorKind;
use anki::media::files::normalize_filename;
use anki::notes::Note;
use anki::notetype::Notetype;
use anki::notetype::NotetypeId;
use anki::notetype::NotetypeKind;
use anki::notetype::NotetypeSchema11;
use anki::progress::Progress;
use anki::progress::ProgressState;
use anki::sync::collection::normal::SyncActionRequired;
use anki::sync::collection::status::online_sync_status_check;
use anki::sync::http_client::HttpSyncClient;
use anki::sync::login::sync_login;
use anki::sync::login::SyncAuth;
use anki::timestamp::TimestampSecs;
use anki::types::Usn;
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

const RSL_ABI_VERSION: c_int = 2;
const RSL_TLS_NO_BUILTIN_ROOTS: u32 = 0x1;
const RSL_SYNC_MEDIA: u32 = 0x1;
const RSL_ADD_SKIP_FIRST_FIELD_DUPLICATE: u32 = 0x1;
const RSL_DUP_NONE: i32 = 0;
const RSL_DUP_GUID: i32 = 1;
const RSL_DUP_FIRST_FIELD: i32 = 2;
const RSL_PROGRESS_NORMAL: i32 = 1;
const RSL_PROGRESS_FULL: i32 = 2;
const RSL_PROGRESS_MEDIA: i32 = 3;
const RSL_PROGRESS_STEP: i32 = 4;
const RSL_STEP_INTEGRITY: i32 = 1;
const RSL_STEP_OPTIMIZE: i32 = 2;
const RSL_NOTETYPE_STANDARD: i32 = 0;
const RSL_NOTETYPE_CLOZE: i32 = 1;
const RSL_MEDIA_ABSENT: i32 = 0;
const RSL_MEDIA_SAME: i32 = 1;
const RSL_MEDIA_DIFFERENT: i32 = 2;
/// RSL_NOTETYPE_JSON_MAX: the file interface's limit for a note type definition (docs/interface.md)
const NOTETYPE_JSON_MAX: usize = 256 * 1024;
/// A GUID's length limit (Anki's own are 10 characters; the file interface allows 32)
const GUID_MAX: usize = 64;
/// How often the progress callback runs while a call waits
const TICK: Duration = Duration::from_millis(100);

#[cfg(not(feature = "insecure-http"))]
const VERSION: &CStr = c"afv_rslib 0.2.2 (rslib 26.09.3 29bb700b)";
#[cfg(feature = "insecure-http")]
const VERSION: &CStr = c"afv_rslib 0.2.2 (rslib 26.09.3 29bb700b) +insecure-http";

/// A marker that only an insecure-http build has: CI's Vita check looks for its text.
#[cfg(feature = "insecure-http")]
#[used]
#[no_mangle]
pub static AFV_RSLIB_INSECURE_HTTP_BUILD: [u8; 40] = *b"afv_rslib: insecure-http build (tests)\0\0";

#[repr(C)]
pub struct RslConfig {
    size: u32,
    flags: u32,
    extra_ca_pem: *const c_char,
    io_timeout_secs: u32,
    sqlite_cache_kib: u32,
    sqlite_soft_heap_kib: u32,
    // since 0.2.1: a caller built with the 0.2.0 header passes a smaller size, and has none
    extra_ca_host: *const c_char,
    // since 0.2.2
    extra_ca_pem_data: *const c_void,
    extra_ca_pem_len: usize,
}

/// sizeof(rsl_config) in afv_rslib 0.2.0, before extra_ca_host
const CONFIG_SIZE_0_2_0: usize = std::mem::offset_of!(RslConfig, extra_ca_host);
/// sizeof(rsl_config) in afv_rslib 0.2.1, before extra_ca_pem_data
const CONFIG_SIZE_0_2_1: usize = std::mem::offset_of!(RslConfig, extra_ca_pem_data);
/// The largest extra-roots PEM the bridge takes (a few certificates are a few KiB)
const EXTRA_CA_PEM_MAX: usize = 1024 * 1024;

/// rsl_config's fields, read only as far as the caller's `size` says it has them.
#[derive(Default)]
struct Cfg<'a> {
    flags: u32,
    extra_ca_pem: Option<&'a str>,
    io_timeout_secs: u32,
    sqlite_cache_kib: u32,
    sqlite_soft_heap_kib: u32,
    extra_ca_host: Option<&'a str>,
    extra_ca_pem_data: Option<&'a [u8]>,
}

unsafe fn read_config<'a>(p: *const RslConfig) -> R<Cfg<'a>> {
    use std::ptr::addr_of;
    if p.is_null() {
        return Ok(Cfg::default());
    }
    let size = addr_of!((*p).size).read_unaligned() as usize;
    if size < CONFIG_SIZE_0_2_0 {
        return fail(RSL_E_ARG, "config: size");
    }
    let host = if size >= CONFIG_SIZE_0_2_1 {
        opt_cstr(addr_of!((*p).extra_ca_host).read_unaligned(), "extra_ca_host")?
    } else {
        None
    };
    let data = if size >= std::mem::size_of::<RslConfig>() {
        let d = addr_of!((*p).extra_ca_pem_data).read_unaligned();
        let n = addr_of!((*p).extra_ca_pem_len).read_unaligned();
        if d.is_null() {
            None
        } else if n == 0 || n > EXTRA_CA_PEM_MAX {
            return fail(RSL_E_ARG, "extra_ca_pem_len: 0 or over 1 MiB");
        } else {
            Some(std::slice::from_raw_parts(d as *const u8, n))
        }
    } else {
        None
    };
    Ok(Cfg {
        flags: addr_of!((*p).flags).read_unaligned(),
        extra_ca_pem: opt_cstr(addr_of!((*p).extra_ca_pem).read_unaligned(), "extra_ca_pem")?,
        io_timeout_secs: addr_of!((*p).io_timeout_secs).read_unaligned(),
        sqlite_cache_kib: addr_of!((*p).sqlite_cache_kib).read_unaligned(),
        sqlite_soft_heap_kib: addr_of!((*p).sqlite_soft_heap_kib).read_unaligned(),
        extra_ca_host: host.filter(|h| !h.is_empty()),
        extra_ca_pem_data: data,
    })
}

/// Which servers the extra roots (rsl_config.extra_ca_pem) may vouch for. AGENTS.md: a self-hosted
/// server's CA is used for that server's host name only, never for ankiweb.net or any host under
/// it, and it does not carry over to a host the server redirects to. The bridge checks it on every
/// connection (HostScopedVerifier), so a redirect followed inside one call (rslib follows a 308 at
/// /sync/meta itself) never reaches another host with the extra roots.
#[derive(Debug, Clone, PartialEq)]
enum CaScope {
    /// one DNS name: lower case, without a trailing dot
    Host(String),
    /// one IP address
    Ip(std::net::IpAddr),
    /// no extra_ca_host (a caller of the 0.2.0 struct, or a test): every host but AnkiWeb's
    Any,
}

fn dns_norm(name: &str) -> String {
    name.trim_end_matches('.').to_ascii_lowercase()
}

fn is_ankiweb(dns: &str) -> bool {
    dns == "ankiweb.net" || dns.ends_with(".ankiweb.net")
}

/// rsl_config.extra_ca_host as a scope: an IP address (IPv6 with or without brackets), else a DNS
/// name of letters, digits, '-' and '.'. RSL_E_ARG for anything else and for an AnkiWeb name.
fn extra_ca_scope(host: &str) -> R<CaScope> {
    let bare = host.strip_prefix('[').and_then(|h| h.strip_suffix(']')).unwrap_or(host);
    if let Ok(ip) = bare.parse::<std::net::IpAddr>() {
        return Ok(CaScope::Ip(ip));
    }
    let h = dns_norm(host);
    if h.is_empty() || h.len() > 253 || !h.bytes().all(|b| b.is_ascii_alphanumeric() || b"-.".contains(&b)) {
        return fail(RSL_E_ARG, "extra_ca_host: not a host name");
    }
    if is_ankiweb(&h) {
        return fail(RSL_E_ARG, "extra_ca_host: extra roots are never used for AnkiWeb");
    }
    Ok(CaScope::Host(h))
}

/// Whether the extra roots may vouch for this server: never for an AnkiWeb name, else as the scope
/// says.
fn extra_roots_cover(scope: &CaScope, server: &rustls::pki_types::ServerName<'_>) -> bool {
    use rustls::pki_types::ServerName;
    match server {
        ServerName::DnsName(d) => {
            let name = dns_norm(d.as_ref());
            !is_ankiweb(&name)
                && match scope {
                    CaScope::Any => true,
                    CaScope::Host(h) => *h == name,
                    // a client may hand an address over as a name
                    CaScope::Ip(want) => name.parse::<std::net::IpAddr>().is_ok_and(|ip| ip == *want),
                }
        }
        ServerName::IpAddress(ip) => match scope {
            CaScope::Any => true,
            CaScope::Ip(want) => std::net::IpAddr::from(*ip) == *want,
            CaScope::Host(_) => false,
        },
        _ => false,
    }
}

/// The certificate verifier of a context with extra roots: the extra roots (with the built-in ones)
/// for the servers its scope covers, and only the built-in roots for any other server, such as
/// the host a server's redirect names, or AnkiWeb. Both are rustls's own WebPKI verifier: whole
/// chain, host name, dates.
#[derive(Debug)]
struct HostScopedVerifier {
    scope: CaScope,
    for_host: Arc<rustls::client::WebPkiServerVerifier>,
    others: Option<Arc<rustls::client::WebPkiServerVerifier>>,
}

impl rustls::client::danger::ServerCertVerifier for HostScopedVerifier {
    fn verify_server_cert(
        &self,
        end_entity: &rustls::pki_types::CertificateDer<'_>,
        intermediates: &[rustls::pki_types::CertificateDer<'_>],
        server_name: &rustls::pki_types::ServerName<'_>,
        ocsp_response: &[u8],
        now: rustls::pki_types::UnixTime,
    ) -> Result<rustls::client::danger::ServerCertVerified, rustls::Error> {
        let v = if extra_roots_cover(&self.scope, server_name) {
            Some(&self.for_host)
        } else {
            self.others.as_ref()
        };
        match v {
            Some(v) => v.verify_server_cert(end_entity, intermediates, server_name, ocsp_response, now),
            // RSL_TLS_NO_BUILTIN_ROOTS: no root for any other host
            None => Err(rustls::Error::InvalidCertificate(rustls::CertificateError::UnknownIssuer)),
        }
    }

    fn verify_tls12_signature(
        &self,
        message: &[u8],
        cert: &rustls::pki_types::CertificateDer<'_>,
        dss: &rustls::DigitallySignedStruct,
    ) -> Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        self.for_host.verify_tls12_signature(message, cert, dss)
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        cert: &rustls::pki_types::CertificateDer<'_>,
        dss: &rustls::DigitallySignedStruct,
    ) -> Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        self.for_host.verify_tls13_signature(message, cert, dss)
    }

    fn supported_verify_schemes(&self) -> Vec<rustls::SignatureScheme> {
        self.for_host.supported_verify_schemes()
    }
}

/// The TLS configuration of a context with extra roots (rustls with ring, TLS 1.2 and 1.3, as
/// reqwest's own).
fn host_scoped_tls(builtin: bool, extra: Vec<rustls::pki_types::CertificateDer<'static>>, scope: CaScope) -> R<rustls::ClientConfig> {
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let mut base = rustls::RootCertStore::empty();
    #[cfg(feature = "roots-builtin")]
    if builtin {
        base.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    }
    #[cfg(not(feature = "roots-builtin"))]
    let _ = builtin;
    let mut with_extra = base.clone();
    for c in extra {
        with_extra
            .add(c)
            .or_else(|_| fail(RSL_E_ARG, "extra_ca_pem: a certificate is not a usable root"))?;
    }
    let verifier = |roots: rustls::RootCertStore| {
        rustls::client::WebPkiServerVerifier::builder_with_provider(Arc::new(roots), provider.clone())
            .build()
            .or_else(|e| fail(RSL_E_TLS, format!("TLS verifier: {e}")))
    };
    let for_host = verifier(with_extra)?;
    let others = if base.is_empty() { None } else { Some(verifier(base)?) };
    Ok(rustls::ClientConfig::builder_with_provider(provider.clone())
        .with_safe_default_protocol_versions()
        .or_else(|e| fail(RSL_E_TLS, format!("TLS: {e}")))?
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(HostScopedVerifier { scope, for_host, others }))
        .with_no_client_auth())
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
pub type RslNotetypeFn =
    Option<unsafe extern "C" fn(*mut c_void, i64, *const c_char, *const c_char) -> c_int>;
pub type RslNoteFn =
    Option<unsafe extern "C" fn(*mut c_void, i64, *const c_char, *const c_char, usize) -> c_int>;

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
    // ABI 2
    notetype_id: i64,
    created: i64,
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

#[repr(C)]
pub struct RslNotetypeInfo {
    id: i64,
    kind: i32,
    field_count: u32,
    template_count: u32,
    sort_field: u32,
    mtime_secs: i64,
    usn: i32,
}

pub struct RslCtx {
    rt: Runtime,
    client: Client,
    col: Option<Collection>,
    media_folder: Option<PathBuf>,
    progress: Arc<Mutex<ProgressState>>,
    io_timeout_secs: u32,
    /// rsl_config.sqlite_cache_kib (0: rslib's own 40 MiB)
    cache_kib: u32,
    last_error: String,
}

/// What a C `rsl_ctx *` points to: the context, and whether a call on it is running (a callback
/// calling back in, or a second thread, gets RSL_E_STATE instead of a second `&mut RslCtx`).
pub struct RslHandle {
    busy: AtomicBool,
    ctx: UnsafeCell<RslCtx>,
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
                // rslib reports a connection lost in the middle of a transfer's body as a sync error
                // ("HttpError { code: 303, context: \"reading stream\" ... ConnectionAborted ...}"):
                // to the app that is the network, not the server
                SyncErrorKind::Other
                    if source.info.contains("ConnectionAborted")
                        || source.info.contains("ConnectionReset")
                        || source.info.contains("stream failure") =>
                {
                    RSL_E_NETWORK
                }
                _ => RSL_E_SERVER,
            },
            AnkiError::NetworkError { source } => {
                // a refused certificate or a failed handshake (rustls's causes, kept by the patch);
                // not a connection that just closed (rustls names "TLS close_notify" then)
                let info = source.info.to_ascii_lowercase();
                if info.contains("certificate")
                    || info.contains("handshake")
                    || info.contains("fatal alert")
                    || info.contains("peer is incompatible")
                {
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
            AnkiError::NotFound { .. } | AnkiError::Deleted => RSL_E_NOT_FOUND,
            AnkiError::InvalidInput { .. }
            | AnkiError::CardTypeError { .. }
            | AnkiError::TemplateError { .. }
            | AnkiError::FilteredDeckError { .. }
            | AnkiError::JsonError { .. }
            | AnkiError::ParseNumError
            | AnkiError::InvalidId
            | AnkiError::Existing => RSL_E_ARG,
            AnkiError::CollectionNotOpen | AnkiError::CollectionAlreadyOpen => RSL_E_STATE,
            AnkiError::DatabaseCheckRequired => RSL_E_SANITY,
            _ => RSL_E_INTERNAL,
        };
        let mut msg = match &e {
            // AGENTS.md: messages name no media file. rslib's file errors carry the path, and some
            // of its input errors put a media file's name after a colon ("bad media checksum:
            // NAME"): a file error says only what failed, an input error only its first part.
            AnkiError::FileIoError { source } => {
                // FileOp is anki_io's (not re-exported): its variant's name, without CopyFrom's path
                let op = format!("{:?}", source.op);
                let what = match op.split('(').next().unwrap_or("") {
                    "Open" => "open",
                    "Read" => "read",
                    "Create" => "create",
                    "Write" => "write",
                    "Remove" => "remove",
                    "CopyFrom" => "copy",
                    "Persist" | "Sync" => "save",
                    "Metadata" => "read the size of",
                    "SetFileTimes" => "set the time of",
                    _ => "use",
                };
                format!("file system: could not {what} a file ({})", source.source.kind())
            }
            AnkiError::InvalidInput { .. } => {
                let m = e.message(&tr);
                match m.split_once(':') {
                    Some((head, _)) if !head.trim().is_empty() => head.trim().to_string(),
                    _ => m,
                }
            }
            _ => e.message(&tr),
        };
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

fn db_fail(e: rusqlite::Error) -> Fail {
    Fail(RSL_E_DB, format!("database: {e}"))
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

/// Copies s into a C buffer, NUL-terminated, cut at a character boundary when it does not fit.
fn copy_out(dst: &mut [c_char], s: &str) {
    if dst.is_empty() {
        return;
    }
    let mut n = s.len().min(dst.len() - 1);
    while !s.is_char_boundary(n) {
        n -= 1;
    }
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

/// A C string for a callback: the text up to any NUL it holds (a damaged collection's).
fn c_string(s: &str) -> CString {
    let end = s.find('\0').unwrap_or(s.len());
    CString::new(&s[..end]).unwrap_or_default()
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
            out.kind = RSL_PROGRESS_NORMAL;
            out.stage = n.stage as i32;
            out.local_update = n.local_update as u32;
            out.local_remove = n.local_remove as u32;
            out.remote_update = n.remote_update as u32;
            out.remote_remove = n.remote_remove as u32;
        }
        Some(Progress::FullSync(f)) => {
            out.kind = RSL_PROGRESS_FULL;
            out.transferred = f.transferred_bytes as u64;
            out.total = f.total_bytes as u64;
        }
        Some(Progress::MediaSync(m)) => {
            out.kind = RSL_PROGRESS_MEDIA;
            out.media_checked = m.checked as u32;
            out.media_downloaded = m.downloaded_files as u32;
            out.media_uploaded = m.uploaded_files as u32;
            out.media_removed = (m.downloaded_deletions + m.uploaded_deletions) as u32;
        }
        // set by engine/rslib's patch just before a full sync's long synchronous step
        Some(Progress::DatabaseCheck(d)) => {
            out.kind = RSL_PROGRESS_STEP;
            out.stage = match d {
                DatabaseCheckProgress::Integrity => RSL_STEP_INTEGRITY,
                DatabaseCheckProgress::Optimize => RSL_STEP_OPTIMIZE,
                _ => 0,
            };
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

/// Runs a call on the context's runtime. Each time the call waits (on the network, a file, or the
/// patch's yield before a long step), the C callback gets the progress: every 100 ms, and at once
/// when a step starts. Returns the call's result and whether the future was dropped by a cancel.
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
    // a previous call's last progress is not this call's
    progress.lock().unwrap().reset();
    let (handle, reg) = AbortHandle::new_pair();
    rt.block_on(async move {
        let mut call = pin!(Abortable::new(fut, reg));
        let mut timer = pin!(tokio::time::sleep(TICK));
        let mut last_cb: Option<tokio::time::Instant> = None;
        let mut last_step = 0;
        let mut cancel_at: Option<tokio::time::Instant> = None;
        std::future::poll_fn(move |cx| loop {
            match call.as_mut().poll(cx) {
                Poll::Ready(Ok(v)) => return Poll::Ready((v, false)),
                Poll::Ready(Err(_aborted)) => return Poll::Ready((Err(AnkiError::Interrupted), true)),
                Poll::Pending => {}
            }
            let now = tokio::time::Instant::now();
            if let Some(at) = cancel_at {
                if now >= at {
                    handle.abort();
                    continue;
                }
            } else if let Some(f) = cb {
                let p = progress_to_c(progress.lock().unwrap().last_progress);
                let step = if p.kind == RSL_PROGRESS_STEP { p.stage } else { 0 };
                let new_step = step != 0 && step != last_step;
                last_step = step;
                if new_step || last_cb.map_or(true, |t| now.duration_since(t) >= TICK) {
                    last_cb = Some(now);
                    if unsafe { f(user, &p) } != 0 {
                        progress.lock().unwrap().want_abort = true;
                        if cancel == Cancel::Now {
                            handle.abort();
                            continue;
                        }
                        cancel_at = Some(now + Duration::from_secs(3));
                    }
                }
            }
            // polled again within TICK, even when nothing the call waits on is ready
            if timer.is_elapsed() {
                timer.as_mut().reset(now + TICK);
            }
            let _ = timer.as_mut().poll(cx);
            return Poll::Pending;
        })
        .await
    })
}

fn field_names(nt: &Notetype) -> R<String> {
    let mut s = String::new();
    for (i, f) in nt.fields.iter().enumerate() {
        if f.name.contains(&['\x1f', '\0'][..]) {
            return fail(RSL_E_DB, "a field name of the note type holds 0x1F or NUL");
        }
        if i > 0 {
            s.push('\x1f');
        }
        s.push_str(&f.name);
    }
    Ok(s)
}

fn sha1_of_file(path: &Path) -> R<[u8; 20]> {
    let mut f = std::fs::File::open(path).or_else(|_| fail(RSL_E_IO, "media: a file cannot be read"))?;
    let mut h = Sha1::new();
    let mut buf = vec![0u8; 64 * 1024];
    loop {
        let n = f.read(&mut buf).or_else(|_| fail(RSL_E_IO, "media: a file cannot be read"))?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    let mut out = [0u8; 20];
    out.copy_from_slice(&h.finalize());
    Ok(out)
}

impl RslCtx {
    fn new(cfg: Cfg<'_>) -> R<RslCtx> {
        let (flags, extra, timeout, cache_kib, soft_kib) =
            (cfg.flags, cfg.extra_ca_pem, cfg.io_timeout_secs, cfg.sqlite_cache_kib, cfg.sqlite_soft_heap_kib);
        if extra.is_some() && cfg.extra_ca_pem_data.is_some() {
            return fail(RSL_E_ARG, "extra_ca_pem and extra_ca_pem_data: give one");
        }
        let have_extra = extra.is_some() || cfg.extra_ca_pem_data.is_some();
        let scope = match cfg.extra_ca_host {
            Some(_) if !have_extra => return fail(RSL_E_ARG, "extra_ca_host needs extra_ca_pem"),
            Some(h) => extra_ca_scope(h)?,
            None => CaScope::Any,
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
        if have_extra {
            // the extra roots only where their scope allows, on every connection: rustls with the
            // bridge's verifier. The bytes the caller checked (extra_ca_pem_data), else the file.
            let pem: std::borrow::Cow<'_, [u8]> = match (cfg.extra_ca_pem_data, extra) {
                (Some(d), _) => d.into(),
                (None, Some(path)) => std::fs::read(path)
                    .or_else(|_| fail(RSL_E_IO, "extra_ca_pem: cannot read"))?
                    .into(),
                (None, None) => unreachable!(),
            };
            if pem.len() > EXTRA_CA_PEM_MAX {
                return fail(RSL_E_ARG, "extra_ca_pem: over 1 MiB");
            }
            let certs: Vec<_> = rustls_pemfile::certs(&mut &pem[..])
                .collect::<Result<_, _>>()
                .or_else(|_| fail(RSL_E_ARG, "extra_ca_pem: not a PEM certificate bundle"))?;
            if certs.is_empty() {
                return fail(RSL_E_ARG, "extra_ca_pem: no certificate");
            }
            let tls = host_scoped_tls(flags & RSL_TLS_NO_BUILTIN_ROOTS == 0, certs, scope)?;
            b = b.use_preconfigured_tls(tls);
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
            media_folder: None,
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
        self.media_folder = Some(PathBuf::from(media_folder));
        Ok(())
    }

    fn close(&mut self) -> R<()> {
        self.media_folder = None;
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
        // a new endpoint is reported whole or not at all: a cut one would be stored and used (the
        // old endpoint keeps redirecting, so an unreported one costs a redirect each sync)
        let ep = o.new_endpoint.as_deref().unwrap_or("");
        let room = out.new_endpoint.len();
        copy_out(&mut out.new_endpoint, if ep.len() < room { ep } else { "" });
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
        let name = unsafe { opt_cstr(n.notetype, "notetype")? };
        let deck = unsafe { cstr(n.deck, "deck")? };
        let guid = unsafe { opt_cstr(n.guid, "guid")? };
        let tags = unsafe { opt_cstr(n.tags, "tags")? };
        if n.created < 0 {
            return fail(RSL_E_ARG, "created: before 1970");
        }
        if let Some(g) = guid {
            if g.is_empty() || g.len() > GUID_MAX || g.bytes().any(|b| b.is_ascii_control()) {
                return fail(RSL_E_ARG, "guid: empty, too long or with a control character");
            }
        }
        let col = self.col()?;
        let nt = if n.notetype_id != 0 {
            match col.get_notetype(NotetypeId(n.notetype_id))? {
                Some(nt) => nt,
                None => return fail(RSL_E_NOT_FOUND, "no note type with that id"),
            }
        } else {
            let name = match name {
                Some(s) => s,
                None => return fail(RSL_E_ARG, "notetype: NULL, and no notetype_id"),
            };
            match col.get_notetype_by_name(name)? {
                Some(nt) => nt,
                None => return fail(RSL_E_NOT_FOUND, "no such note type"),
            }
        };
        if n.field_count as usize > nt.fields.len() {
            return fail(RSL_E_ARG, "more fields than the note type has");
        }
        if n.field_count > 0 && n.fields.is_null() {
            return fail(RSL_E_ARG, "fields: NULL");
        }
        let mut fields = Vec::with_capacity(n.field_count as usize);
        for i in 0..n.field_count as usize {
            fields.push(unsafe { cstr(*n.fields.add(i), "field")? }.to_string());
        }
        if let Some(g) = guid {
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
        // One transaction for the deck it may make, the note with its cards, and its creation time
        // (AGENTS.md: a sync that stops at any point leaves a consistent collection; a stop between
        // rslib's add and the new id would leave the note with the add's time). rslib's own
        // transactions are savepoints that nest inside this one, and only its release commits.
        col.storage.db().execute_batch("savepoint afv_add").map_err(db_fail)?;
        let added = (|| -> R<i64> {
            let did: DeckId = col.get_or_create_normal_deck(deck)?.id;
            col.add_note(&mut note, did)?;
            let mut id = note.id.0;
            if n.created > 0 {
                let now = TimestampSecs::now().0;
                id = retime_note(col, id, n.created.min(now))?;
            }
            Ok(id)
        })();
        let committed = added.and_then(|id| {
            col.storage.db().execute_batch("release afv_add").map_err(db_fail)?;
            Ok(id)
        });
        match committed {
            Ok(id) => Ok((id, RSL_DUP_NONE)),
            Err(e) => {
                // nothing of the call stays (when SQLite has rolled back already, this fails: fine)
                let _ = col.storage.db().execute_batch("rollback to afv_add; release afv_add");
                Err(e)
            }
        }
    }

    fn find_notetype(&mut self, id: i64, name: Option<&str>) -> R<Arc<Notetype>> {
        let col = self.col()?;
        if id != 0 {
            if let Some(nt) = col.get_notetype(NotetypeId(id))? {
                return Ok(nt);
            }
        }
        if let Some(n) = name.filter(|n| !n.is_empty()) {
            if let Some(nt) = col.get_notetype_by_name(n)? {
                return Ok(nt);
            }
        }
        fail(RSL_E_NOT_FOUND, "no such note type")
    }

    fn notetypes_foreach(&mut self, f: unsafe extern "C" fn(*mut c_void, i64, *const c_char, *const c_char) -> c_int, u: *mut c_void) -> R<()> {
        let mut all = self.col()?.get_all_notetypes()?;
        all.sort_by_key(|nt| nt.id);
        for nt in all {
            let name = c_string(&nt.name);
            let fields = c_string(&field_names(&nt)?);
            if unsafe { f(u, nt.id.0, name.as_ptr(), fields.as_ptr()) } != 0 {
                return fail(RSL_E_CANCELLED, "stopped by the callback");
            }
        }
        Ok(())
    }

    fn add_notetype_schema11(&mut self, json: &[u8]) -> R<i64> {
        if json.len() > NOTETYPE_JSON_MAX {
            return fail(RSL_E_ARG, "note type definition: over 256 KiB");
        }
        // the error names the place, never the text (a definition may hold anything)
        let s11: NotetypeSchema11 = serde_json::from_slice(json).map_err(|e| {
            Fail(RSL_E_ARG, format!("note type definition: not Anki's schema-11 JSON ({:?} error at line {}, column {})", e.classify(), e.line(), e.column()))
        })?;
        let mut nt: Notetype = s11.into();
        let col = self.col()?;
        if nt.id.0 > 0 && col.get_notetype(nt.id)?.is_none() {
            // rslib's importer path keeps the id; it does not mark the note type for the next sync
            // (add_notetype does), so it is marked here: changed now, not yet on the server
            nt.mtime_secs = TimestampSecs::now();
            nt.usn = Usn(-1);
            col.add_or_update_notetype_with_existing_id(&mut nt, false)?;
        } else {
            nt.id = NotetypeId(0);
            col.add_notetype(&mut nt, false)?;
        }
        Ok(nt.id.0)
    }

    fn notes_foreach(&mut self, ntid: i64, f: unsafe extern "C" fn(*mut c_void, i64, *const c_char, *const c_char, usize) -> c_int, u: *mut c_void) -> R<()> {
        let col = self.col()?;
        let db = col.storage.db();
        // the table in rowid (note id) order: no sort, one row in memory at a time
        let mut stmt = if ntid != 0 {
            db.prepare("select id, guid, flds from notes where mid = ?1 order by id")
        } else {
            db.prepare("select id, guid, flds from notes where ?1 = 0 order by id")
        }
        .map_err(db_fail)?;
        let mut rows = stmt.query([ntid]).map_err(db_fail)?;
        let mut guid: Vec<u8> = Vec::new();
        let mut flds: Vec<u8> = Vec::new();
        while let Some(row) = rows.next().map_err(db_fail)? {
            let id: i64 = row.get(0).map_err(db_fail)?;
            let g = row.get_ref(1).map_err(db_fail)?.as_bytes().or_else(|_| fail(RSL_E_DB, "database: a note's GUID is not text"))?;
            guid.clear();
            guid.extend_from_slice(&g[..g.iter().position(|&b| b == 0).unwrap_or(g.len())]);
            guid.push(0);
            let fl = row.get_ref(2).map_err(db_fail)?.as_bytes().or_else(|_| fail(RSL_E_DB, "database: a note's fields are not text"))?;
            flds.clear();
            flds.extend_from_slice(fl);
            flds.push(0);
            let rc = unsafe { f(u, id, guid.as_ptr() as *const c_char, flds.as_ptr() as *const c_char, fl.len()) };
            if rc != 0 {
                return fail(RSL_E_CANCELLED, "stopped by the callback");
            }
        }
        Ok(())
    }

    /// The file the media folder has under a name, looked up as rslib's add_file looks it up
    /// (media/files.rs add_data_to_folder_uniquely): the name in Anki's normal form, then its
    /// lower-case form.
    fn media_lookup(&mut self, name: &str) -> R<Option<PathBuf>> {
        self.col()?;
        let folder = match &self.media_folder {
            Some(f) => f.clone(),
            None => return fail(RSL_E_STATE, "no collection open"),
        };
        let norm = normalize_filename(name);
        if norm.is_empty() {
            return fail(RSL_E_ARG, "media name: empty in Anki's normal form");
        }
        let exact = folder.join(norm.as_ref());
        if exact.is_file() {
            return Ok(Some(exact));
        }
        let lower = norm.to_lowercase();
        if lower != norm.as_ref() {
            let p = folder.join(&lower);
            if p.is_file() {
                return Ok(Some(p));
            }
        }
        Ok(None)
    }

    fn collection_info(&mut self) -> R<(i64, i64)> {
        let col = self.col()?;
        col.storage
            .db()
            .query_row("select mod, usn from col", [], |r| Ok((r.get(0)?, r.get(1)?)))
            .map_err(db_fail)
    }
}

/// Gives a note just added the id and modification time of `created` (seconds UTC): the first
/// free id from created * 1000 on. Runs inside rsl_add_note's transaction.
fn retime_note(col: &Collection, old: i64, created: i64) -> R<i64> {
    let db = col.storage.db();
    let base = created.saturating_mul(1000);
    let mut new: i64 = db
        .query_row(
            "select coalesce(max(id) + 1, ?1) from notes where id >= ?1 and id < ?1 + 1000 and id != ?2",
            [base, old],
            |r| r.get(0),
        )
        .map_err(db_fail)?;
    loop {
        let taken: i64 = db
            .query_row("select count() from notes where id = ?1 and id != ?2", [new, old], |r| r.get(0))
            .map_err(db_fail)?;
        if taken == 0 {
            break;
        }
        new += 1;
    }
    db.execute_batch("savepoint afv_retime").map_err(db_fail)?;
    let r = db
        .execute("update notes set id = ?1, mod = ?2 where id = ?3", [new, created, old])
        .and_then(|_| db.execute("update cards set nid = ?1 where nid = ?2", [new, old]));
    match r {
        Ok(_) => {
            db.execute_batch("release afv_retime").map_err(db_fail)?;
            Ok(new)
        }
        Err(e) => {
            let _ = db.execute_batch("rollback to afv_retime; release afv_retime");
            Err(db_fail(e))
        }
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
        .map_err(db_fail)?;
    let rows = stmt
        .query_map([note.notetype_id.0, csum], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?)))
        .map_err(db_fail)?;
    for row in rows {
        let (id, flds) = row.map_err(db_fail)?;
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

/// Clears the handle's busy flag when a call ends.
struct Entered<'a>(&'a AtomicBool);

impl Drop for Entered<'_> {
    fn drop(&mut self) {
        self.0.store(false, Ordering::Release);
    }
}

/// The context of a call: RSL_E_ARG for NULL, RSL_E_STATE while another call on it runs.
unsafe fn enter<'a>(h: *const RslHandle) -> Result<(Entered<'a>, &'a mut RslCtx), c_int> {
    if h.is_null() {
        return Err(RSL_E_ARG);
    }
    let h: &'a RslHandle = &*h;
    if h.busy.swap(true, Ordering::Acquire) {
        return Err(RSL_E_STATE);
    }
    Ok((Entered(&h.busy), &mut *h.ctx.get()))
}

macro_rules! enter_or_return {
    ($h:expr) => {
        match enter($h) {
            Ok(v) => v,
            Err(code) => return code,
        }
    };
}

fn finish(ctx: &mut RslCtx, r: R<()>, secrets: &[&str]) -> c_int {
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
    RSL_ABI_VERSION
}

#[no_mangle]
pub unsafe extern "C" fn rsl_new(cfg: *const RslConfig, err: *mut c_char, err_len: usize) -> *mut RslHandle {
    match read_config(cfg).and_then(RslCtx::new) {
        Ok(c) => {
            copy_out_raw(err, err_len, "");
            Box::into_raw(Box::new(RslHandle {
                busy: AtomicBool::new(false),
                ctx: UnsafeCell::new(c),
            }))
        }
        Err(Fail(_, msg)) => {
            copy_out_raw(err, err_len, &msg);
            std::ptr::null_mut()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn rsl_free(h: *mut RslHandle) {
    if h.is_null() || (*h).busy.swap(true, Ordering::Acquire) {
        return; // freeing a context while a call on it runs would pull it from under that call
    }
    let handle = *Box::from_raw(h);
    let c = handle.ctx.into_inner();
    if let Some(col) = c.col {
        let _ = col.close(None);
    }
}

#[no_mangle]
pub unsafe extern "C" fn rsl_last_error(h: *const RslHandle, buf: *mut c_char, len: usize) -> usize {
    let (_e, ctx) = match enter(h) {
        Ok(v) => v,
        Err(_) => {
            copy_out_raw(buf, len, "");
            return 0;
        }
    };
    copy_out_raw(buf, len, &ctx.last_error);
    ctx.last_error.len()
}

#[no_mangle]
pub unsafe extern "C" fn rsl_open(h: *mut RslHandle, col_path: *const c_char, media_folder: *const c_char, media_db: *const c_char) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        let c = cstr(col_path, "collection_path")?;
        let m = cstr(media_folder, "media_folder")?;
        let d = cstr(media_db, "media_db")?;
        ctx.open(c, m, d)
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_close(h: *mut RslHandle) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = ctx.close();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_login(
    h: *mut RslHandle,
    endpoint: *const c_char,
    user: *const c_char,
    password: *const c_char,
    hkey: *mut c_char,
    hkey_len: usize,
    cb: RslProgressFn,
    ud: *mut c_void,
) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let pass = opt_cstr(password, "password").ok().flatten().unwrap_or("");
    let user_s = opt_cstr(user, "user").ok().flatten().unwrap_or("");
    let mut key = String::new();
    let r = (|| {
        let e = cstr(endpoint, "endpoint")?;
        let u = cstr(user, "user")?;
        let p = cstr(password, "password")?;
        key = ctx.login(e, u, p, cb, ud)?;
        if !copy_out_raw(hkey, hkey_len, &key) {
            copy_out_raw(hkey, hkey_len, "");
            return fail(RSL_E_ARG, "hkey buffer too small");
        }
        Ok(())
    })();
    finish(ctx, r, &[pass, user_s, &key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_sync(h: *mut RslHandle, auth: *const RslAuth, flags: u32, out: *mut RslSyncOut, cb: RslProgressFn, ud: *mut c_void) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    if out.is_null() {
        return finish(ctx, fail(RSL_E_ARG, "out: NULL"), &[]);
    }
    let mut key = String::new();
    let r = (|| {
        let (a, k) = auth_from(auth, ctx.io_timeout_secs)?;
        key = k;
        ctx.sync(a, flags, &mut *out, cb, ud)
    })();
    finish(ctx, r, &[&key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_full_sync(h: *mut RslHandle, auth: *const RslAuth, upload: c_int, flags: u32, cb: RslProgressFn, ud: *mut c_void) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let mut key = String::new();
    let r = (|| {
        let (a, k) = auth_from(auth, ctx.io_timeout_secs)?;
        key = k;
        ctx.full_sync(a, upload != 0, flags, cb, ud)
    })();
    finish(ctx, r, &[&key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_media_sync(h: *mut RslHandle, auth: *const RslAuth, cb: RslProgressFn, ud: *mut c_void) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let mut key = String::new();
    let r = (|| {
        let (a, k) = auth_from(auth, ctx.io_timeout_secs)?;
        key = k;
        ctx.media_sync(a, cb, ud)
    })();
    finish(ctx, r, &[&key])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_add_note(h: *mut RslHandle, note: *const RslNote, flags: u32, note_id: *mut i64, dup: *mut i32) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    if note.is_null() {
        return finish(ctx, fail(RSL_E_ARG, "note: NULL"), &[]);
    }
    let r = ctx.add_note(&*note, flags).map(|(id, d)| {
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
pub unsafe extern "C" fn rsl_add_media(h: *mut RslHandle, name: *const c_char, data: *const c_void, len: usize, final_name: *mut c_char, final_len: usize) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        if data.is_null() && len > 0 {
            return fail(RSL_E_ARG, "data: NULL");
        }
        let n = cstr(name, "name")?;
        if normalize_filename(n).is_empty() {
            return fail(RSL_E_ARG, "media name: empty in Anki's normal form");
        }
        let bytes = if len == 0 { &[][..] } else { std::slice::from_raw_parts(data as *const u8, len) };
        let col = ctx.col()?;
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
pub unsafe extern "C" fn rsl_get_counts(h: *mut RslHandle, out: *mut RslCounts) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        if out.is_null() {
            return fail(RSL_E_ARG, "out: NULL");
        }
        let col = ctx.col()?;
        let db = col.storage.db();
        let q = |sql: &str| -> R<i64> { db.query_row(sql, [], |r| r.get(0)).map_err(db_fail) };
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

// ---- ABI 2 ----

#[no_mangle]
pub unsafe extern "C" fn rsl_notetype_find(
    h: *mut RslHandle,
    id: i64,
    name: *const c_char,
    out_id: *mut i64,
    field_names_out: *mut c_char,
    len: usize,
    field_count: *mut u32,
) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        let name = opt_cstr(name, "name")?;
        let nt = ctx.find_notetype(id, name)?;
        let names = field_names(&nt)?;
        if !field_names_out.is_null() && !copy_out_raw(field_names_out, len, &names) {
            return fail(RSL_E_ARG, "field_names buffer too small");
        }
        if !out_id.is_null() {
            *out_id = nt.id.0;
        }
        if !field_count.is_null() {
            *field_count = nt.fields.len() as u32;
        }
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_notetype_get(h: *mut RslHandle, id: i64, out: *mut RslNotetypeInfo) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        if out.is_null() {
            return fail(RSL_E_ARG, "out: NULL");
        }
        let nt = match ctx.col()?.get_notetype(NotetypeId(id))? {
            Some(nt) => nt,
            None => return fail(RSL_E_NOT_FOUND, "no note type with that id"),
        };
        let o = &mut *out;
        o.id = nt.id.0;
        o.kind = if nt.config.kind == NotetypeKind::Cloze as i32 { RSL_NOTETYPE_CLOZE } else { RSL_NOTETYPE_STANDARD };
        o.field_count = nt.fields.len() as u32;
        o.template_count = nt.templates.len() as u32;
        o.sort_field = nt.config.sort_field_idx;
        o.mtime_secs = nt.mtime_secs.0;
        o.usn = nt.usn.0;
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_notetypes_foreach(h: *mut RslHandle, f: RslNotetypeFn, u: *mut c_void) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = match f {
        Some(f) => ctx.notetypes_foreach(f, u),
        None => fail(RSL_E_ARG, "fn: NULL"),
    };
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_notetype_add_schema11(h: *mut RslHandle, json: *const c_char, len: usize, out_id: *mut i64) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        if json.is_null() {
            return fail(RSL_E_ARG, "json: NULL");
        }
        let bytes = std::slice::from_raw_parts(json as *const u8, len);
        let id = ctx.add_notetype_schema11(bytes)?;
        if !out_id.is_null() {
            *out_id = id;
        }
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_notes_foreach(h: *mut RslHandle, notetype_id: i64, f: RslNoteFn, u: *mut c_void) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = match f {
        Some(f) => ctx.notes_foreach(notetype_id, f, u),
        None => fail(RSL_E_ARG, "fn: NULL"),
    };
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_media_status(h: *mut RslHandle, name: *const c_char, data: *const c_void, len: usize, state: *mut i32) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        if state.is_null() || (data.is_null() && len > 0) {
            return fail(RSL_E_ARG, "state or data: NULL");
        }
        let n = cstr(name, "name")?;
        let bytes = if len == 0 { &[][..] } else { std::slice::from_raw_parts(data as *const u8, len) };
        *state = match ctx.media_lookup(n)? {
            None => RSL_MEDIA_ABSENT,
            Some(p) => {
                let mut want = [0u8; 20];
                want.copy_from_slice(&Sha1::digest(bytes));
                if sha1_of_file(&p)? == want {
                    RSL_MEDIA_SAME
                } else {
                    RSL_MEDIA_DIFFERENT
                }
            }
        };
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_media_sha1(h: *mut RslHandle, name: *const c_char, sha1: *mut u8, present: *mut i32) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = (|| {
        if sha1.is_null() || present.is_null() {
            return fail(RSL_E_ARG, "sha1 or present: NULL");
        }
        let n = cstr(name, "name")?;
        match ctx.media_lookup(n)? {
            None => *present = 0,
            Some(p) => {
                let d = sha1_of_file(&p)?;
                std::ptr::copy_nonoverlapping(d.as_ptr(), sha1, 20);
                *present = 1;
            }
        }
        Ok(())
    })();
    finish(ctx, r, &[])
}

#[no_mangle]
pub unsafe extern "C" fn rsl_collection_info(h: *mut RslHandle, mod_ms: *mut i64, usn: *mut i64) -> c_int {
    let (_e, ctx) = enter_or_return!(h);
    let r = ctx.collection_info().map(|(m, u)| {
        if !mod_ms.is_null() {
            *mod_ms = m;
        }
        if !usn.is_null() {
            *usn = u;
        }
    });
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

#[cfg(test)]
mod tests {
    use rustls::pki_types::ServerName;

    use super::*;

    fn name(s: &str) -> ServerName<'static> {
        ServerName::try_from(s.to_string()).unwrap()
    }

    #[test]
    fn scope_parsing() {
        assert_eq!(extra_ca_scope("Sync.Example.ORG.").ok(), Some(CaScope::Host("sync.example.org".into())));
        assert_eq!(extra_ca_scope("127.0.0.1").ok(), Some(CaScope::Ip("127.0.0.1".parse().unwrap())));
        assert_eq!(extra_ca_scope("[::1]").ok(), Some(CaScope::Ip("::1".parse().unwrap())));
        assert_eq!(extra_ca_scope("0:0:0:0:0:0:0:1").ok(), Some(CaScope::Ip("::1".parse().unwrap())));
        for bad in ["", ".", "a b", "host/path", "user@host", "host:443", "ankiweb.net", "SYNC.AnkiWeb.net.", "x.ankiweb.net"] {
            assert!(extra_ca_scope(bad).is_err(), "{bad:?} accepted");
        }
        // not AnkiWeb: only the exact name and the names under it are
        assert!(extra_ca_scope("notankiweb.net").is_ok());
        assert!(extra_ca_scope("ankiweb.net.example.org").is_ok());
    }

    #[test]
    fn cover_one_host() {
        let s = CaScope::Host("sync.example.org".into());
        assert!(extra_roots_cover(&s, &name("sync.example.org")));
        assert!(extra_roots_cover(&s, &name("SYNC.example.org")));
        assert!(extra_roots_cover(&s, &name("sync.example.org.")));
        // a redirect's other host, a sibling, a parent, an IP: not covered
        for other in ["sync2.example.org", "example.org", "evil.sync.example.org", "127.0.0.1", "sync.ankiweb.net"] {
            assert!(!extra_roots_cover(&s, &name(other)), "{other} covered");
        }
        let ip = CaScope::Ip("::1".parse().unwrap());
        assert!(extra_roots_cover(&ip, &name("::1")));
        let ip4 = CaScope::Ip("127.0.0.1".parse().unwrap());
        assert!(extra_roots_cover(&ip4, &name("127.0.0.1")));
        assert!(!extra_roots_cover(&ip4, &name("127.0.0.2")));
        assert!(!extra_roots_cover(&ip4, &name("localhost")));
        assert!(!extra_roots_cover(&ip, &name("127.0.0.1")));
        assert!(!extra_roots_cover(&ip, &name("localhost")));
    }

    #[test]
    fn never_ankiweb() {
        for host in ["ankiweb.net", "sync.ankiweb.net", "SYNC13.AnkiWeb.Net.", "a.b.ankiweb.net"] {
            assert!(!extra_roots_cover(&CaScope::Any, &name(host)), "{host} covered with no scope");
        }
        assert!(extra_roots_cover(&CaScope::Any, &name("localhost")));
        assert!(extra_roots_cover(&CaScope::Any, &name("notankiweb.net")));
        assert!(extra_roots_cover(&CaScope::Any, &name("10.0.0.2")));
    }
}
