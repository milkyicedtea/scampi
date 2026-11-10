//! XPipe secret decryption.
//!
//! Mirrors `io.xpipe.app.secret` (Apache-2.0): every encrypted blob is
//! base64url(`iv[12] || AES-GCM ciphertext+tag`).

use std::path::Path;

use aes_gcm::aead::Aead;
use aes_gcm::{Aes128Gcm, Aes256Gcm, KeyInit};
use argon2::{Algorithm, Argon2, Params, Version};
use base64::Engine;
use base64::alphabet::URL_SAFE;
use base64::engine::general_purpose::STANDARD;
use base64::engine::{DecodePaddingMode, GeneralPurpose, GeneralPurposeConfig};

use crate::XpipeError;

const NONCE_LEN: usize = 12;

const BASE64_URL: GeneralPurpose = GeneralPurpose::new(
    &URL_SAFE,
    GeneralPurposeConfig::new().with_decode_padding_mode(DecodePaddingMode::Indifferent),
);

/// Fixed key of XPipe's `InPlaceSecretValue` ("internal" secrets):
/// PBKDF2-HMAC-SHA256 over `"XP\u{8a}"`, salt `java.util.Random(128).nextBytes(16)`
/// (`d32a10be3d813365dd50f289ee06f510`), 2048 rounds, 128 bit.
const INTERNAL_KEY: [u8; 16] = [
    0xac, 0x89, 0x0c, 0x8e, 0xaa, 0x4b, 0x79, 0x63, 0x19, 0xe6, 0x65, 0xde, 0x88, 0x3b, 0x4b, 0xa7,
];

/// Vault-wide key from `storage/vaultkey` (`DataStorageVaultKey`).
pub struct VaultKey(Aes256Gcm);

impl VaultKey {
    /// File format: line 1 vault id (the Argon2 password), line 2 base64 salt.
    pub fn load(path: &Path) -> Result<Self, XpipeError> {
        let text = std::fs::read_to_string(path).map_err(|source| XpipeError::Io {
            path: path.to_path_buf(),
            source,
        })?;
        let mut lines = text.lines();
        let (Some(id), Some(salt)) = (lines.next(), lines.next()) else {
            return Err(XpipeError::VaultKey("formato inatteso".to_owned()));
        };
        let salt = STANDARD
            .decode(salt.trim())
            .map_err(|error| XpipeError::VaultKey(error.to_string()))?;
        let params = Params::new(12_288, 3, 1, Some(32))
            .map_err(|error| XpipeError::VaultKey(error.to_string()))?;
        let mut key = [0u8; 32];
        Argon2::new(Algorithm::Argon2id, Version::V0x13, params)
            .hash_password_into(id.trim().as_bytes(), &salt, &mut key)
            .map_err(|error| XpipeError::VaultKey(error.to_string()))?;
        let cipher = Aes256Gcm::new_from_slice(&key)
            .map_err(|error| XpipeError::VaultKey(error.to_string()))?;
        Ok(Self(cipher))
    }

    /// Decrypt a `secrets[].secret` entry; `None` when it belongs to another principal.
    pub fn decrypt(&self, encoded: &str) -> Option<String> {
        open(&self.0, encoded)
    }
}

/// Decrypt an `{"type": "internal", "encryptedValue": …}` secret.
pub fn decrypt_internal(encoded: &str) -> Option<String> {
    let cipher = Aes128Gcm::new_from_slice(&INTERNAL_KEY).ok()?;
    open(&cipher, encoded)
}

fn open<C: Aead>(cipher: &C, encoded: &str) -> Option<String> {
    let raw = BASE64_URL.decode(encoded).ok()?;
    let (nonce, body) = raw.split_at_checked(NONCE_LEN)?;
    let nonce = nonce.try_into().ok()?;
    let plain = cipher.decrypt(nonce, body).ok()?;
    String::from_utf8(plain).ok()
}
