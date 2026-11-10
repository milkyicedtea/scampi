//! Managed SSH key files: generation, import, export, inspection, deletion.

use std::fs;
use std::path::{Path, PathBuf};

use russh::keys::ssh_key::LineEnding;
use russh::keys::{Algorithm, EcdsaCurve, HashAlg, PrivateKey};
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ManagedKeyInfo {
    pub path: String,
    pub name: String,
    pub algorithm: String,
    pub fingerprint_sha256: String,
    pub fingerprint_md5: String,
    pub public_key: String,
    pub encrypted: bool,
}

/// Generate a new key pair at `path` and write the matching `.pub` file.
///
/// `algorithm` accepts `ed25519`, `rsa`, or `ecdsa` (NIST P-256).
pub fn generate_key(
    path: &Path,
    algorithm: &str,
    passphrase: Option<&str>,
) -> Result<ManagedKeyInfo, String> {
    if path.exists() {
        return Err(format!("{} esiste già", path.display()));
    }
    let algorithm = match algorithm.to_ascii_lowercase().as_str() {
        "ed25519" => Algorithm::Ed25519,
        "rsa" => Algorithm::Rsa { hash: None },
        "ecdsa" | "ecdsa-p256" => Algorithm::Ecdsa {
            curve: EcdsaCurve::NistP256,
        },
        other => return Err(format!("algoritmo non supportato: {other}")),
    };

    let mut rng = rand::rng();
    let mut key = PrivateKey::random(&mut rng, algorithm).map_err(|error| error.to_string())?;
    key.set_comment(
        path.file_name()
            .and_then(|name| name.to_str())
            .unwrap_or("scampi"),
    );
    if let Some(passphrase) = passphrase.filter(|value| !value.is_empty()) {
        key = key
            .encrypt(&mut rng, passphrase)
            .map_err(|error| error.to_string())?;
    }

    write_private_key(path, &key)?;
    write_public_key(path, &key)?;
    inspect_key(path)
}

/// Copy and validate an existing private key. Encrypted keys require the
/// matching passphrase so the UI can store it in the keyring.
pub fn import_key(
    source: &Path,
    destination: &Path,
    passphrase: Option<&str>,
) -> Result<ManagedKeyInfo, String> {
    let text = fs::read(source).map_err(|error| format!("{}: {error}", source.display()))?;
    let key =
        PrivateKey::from_openssh(&text).map_err(|error| format!("chiave non valida: {error}"))?;
    if key.is_encrypted() {
        let passphrase = passphrase
            .filter(|value| !value.is_empty())
            .ok_or_else(|| "la chiave è cifrata: inserisci la passphrase".to_owned())?;
        key.decrypt(passphrase)
            .map_err(|_| "passphrase non valida".to_owned())?;
    }
    if destination.exists() {
        return Err(format!("{} esiste già", destination.display()));
    }
    if let Some(parent) = destination.parent() {
        fs::create_dir_all(parent).map_err(|error| format!("{}: {error}", parent.display()))?;
        set_mode(parent, 0o700)?;
    }
    fs::write(destination, &text).map_err(|error| format!("{}: {error}", destination.display()))?;
    set_mode(destination, 0o600)?;
    write_public_key(destination, &key)?;
    inspect_key(destination)
}

pub fn inspect_key(path: &Path) -> Result<ManagedKeyInfo, String> {
    let text = fs::read(path).map_err(|error| format!("{}: {error}", path.display()))?;
    let key =
        PrivateKey::from_openssh(&text).map_err(|error| format!("chiave non valida: {error}"))?;
    let public = key.public_key();
    let blob = public.to_bytes().map_err(|error| error.to_string())?;
    let md5 = md5::compute(blob);
    let md5 = md5
        .0
        .iter()
        .map(|byte| format!("{byte:02x}"))
        .collect::<Vec<_>>()
        .join(":");
    Ok(ManagedKeyInfo {
        path: path.display().to_string(),
        name: path
            .file_name()
            .and_then(|name| name.to_str())
            .unwrap_or_default()
            .to_owned(),
        algorithm: public.algorithm().to_string(),
        fingerprint_sha256: public.fingerprint(HashAlg::Sha256).to_string(),
        fingerprint_md5: format!("MD5:{md5}"),
        public_key: public.to_openssh().map_err(|error| error.to_string())?,
        encrypted: key.is_encrypted(),
    })
}

/// Read the public key that belongs to a managed private key.
pub fn export_public_key(path: &Path) -> Result<String, String> {
    inspect_key(path).map(|info| info.public_key)
}

/// Remove a managed private key and its `.pub` companion.
pub fn delete_key(path: &Path) -> Result<(), String> {
    fs::remove_file(path).map_err(|error| format!("{}: {error}", path.display()))?;
    let mut public = PathBuf::from(path);
    public.set_extension("pub");
    if public.exists() {
        fs::remove_file(&public).map_err(|error| format!("{}: {error}", public.display()))?;
    }
    Ok(())
}

fn write_public_key(path: &Path, key: &PrivateKey) -> Result<(), String> {
    let mut public = PathBuf::from(path);
    public.set_extension("pub");
    let text = key
        .public_key()
        .to_openssh()
        .map_err(|error| error.to_string())?;
    fs::write(&public, text + "\n").map_err(|error| format!("{}: {error}", public.display()))?;
    set_mode(&public, 0o644)
}

fn write_private_key(path: &Path, key: &PrivateKey) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|error| format!("{}: {error}", parent.display()))?;
        set_mode(parent, 0o700)?;
    }
    let text = key
        .to_openssh(LineEnding::LF)
        .map_err(|error| error.to_string())?;
    fs::write(path, text.as_bytes()).map_err(|error| format!("{}: {error}", path.display()))?;
    set_mode(path, 0o600)
}

#[cfg(unix)]
fn set_mode(path: &Path, mode: u32) -> Result<(), String> {
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(path, fs::Permissions::from_mode(mode))
        .map_err(|error| format!("{}: {error}", path.display()))
}

#[cfg(not(unix))]
fn set_mode(_path: &Path, _mode: u32) -> Result<(), String> {
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn generates_inspects_exports_and_deletes_a_key() {
        let directory = tempfile::tempdir().expect("temp dir");
        let path = directory.path().join("scampi_test");
        let info = generate_key(&path, "ed25519", None).expect("generated key");
        assert!(info.fingerprint_sha256.starts_with("SHA256:"));
        assert!(info.fingerprint_md5.starts_with("MD5:"));
        assert!(!info.encrypted);
        assert!(path.exists());
        assert!(path.with_extension("pub").exists());

        let exported = export_public_key(&path).expect("public key");
        assert!(exported.starts_with("ssh-ed25519 "));

        delete_key(&path).expect("delete");
        assert!(!path.exists());
        assert!(!path.with_extension("pub").exists());
    }

    #[test]
    fn encrypted_import_requires_the_passphrase() {
        let directory = tempfile::tempdir().expect("temp dir");
        let source = directory.path().join("encrypted");
        let info = generate_key(&source, "ed25519", Some("secret")).expect("generated key");
        assert!(info.encrypted);

        let destination = directory.path().join("imported");
        assert!(import_key(&source, &destination, None).is_err());
        assert!(import_key(&source, &destination, Some("wrong")).is_err());
        let imported = import_key(&source, &destination, Some("secret")).expect("imported key");
        assert!(imported.encrypted);
        assert!(destination.exists());
    }
}
